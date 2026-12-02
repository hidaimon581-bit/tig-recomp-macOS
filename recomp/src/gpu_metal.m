// Metal backend for the GL1 emulation (gl1.c). UNTESTED on real hardware: written against the exact semantics of the
// software rasterizer in gpu_null.c (which was validated by rendering the real game's frames):
//   * vertices arrive already transformed to NDC; z is ignored (no depth buffer);
//   * viewport rectangles are GL-style (origin bottom-left) in drawable pixels -> converted to Metal's top-left origin;
//   * fragment = vertex color * texel (or vertex color alone when untextured), then GL blend factors;
//   * texture row 0 is the first row uploaded (GL t=0 == Metal v=0), so no flip is needed.
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <AppKit/AppKit.h>
#import <objc/message.h>
#include <SDL.h>
#include <unistd.h>
#include <SDL_syswm.h>
#include "gpu.h"

static NSString *const kShader = @
"#include <metal_stdlib>\n"
"using namespace metal;\n"
"struct V { packed_float3 p; packed_float2 uv; packed_uchar4 c; };\n"                      // matches GVert (24 bytes)
"struct O { float4 pos [[position]]; float2 uv; float4 col; };\n"
"vertex O vmain(const device V *v [[buffer(0)]], uint id [[vertex_id]]) {\n"
"  O o; o.pos = float4(v[id].p.x, v[id].p.y, 0.5, 1.0); o.uv = v[id].uv; o.col = float4(v[id].c) / 255.0; return o; }\n"
"fragment float4 fmain(O in [[stage_in]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]]) {\n"
"  return in.col * t.sample(s, in.uv); }\n";

static id<MTLDevice> dev;
static id<MTLCommandQueue> queue;
static CAMetalLayer *layer;
static id<MTLLibrary> lib;
static NSMutableDictionary<NSNumber *, id<MTLRenderPipelineState>> *pipes;
static id<MTLTexture> texs[4096];
static id<MTLTexture> white;
static id<MTLSamplerState> samplers[4];                        // [linear*2 + clamp]
static unsigned nframes;

static MTLBlendFactor bf(int f) {
    switch (f) {
        case 0: return MTLBlendFactorZero;               case 1: return MTLBlendFactorOne;
        case 0x300: return MTLBlendFactorSourceColor;    case 0x301: return MTLBlendFactorOneMinusSourceColor;
        case 0x302: return MTLBlendFactorSourceAlpha;    case 0x303: return MTLBlendFactorOneMinusSourceAlpha;
        case 0x304: return MTLBlendFactorDestinationAlpha; case 0x305: return MTLBlendFactorOneMinusDestinationAlpha;
        case 0x306: return MTLBlendFactorDestinationColor; case 0x307: return MTLBlendFactorOneMinusDestinationColor;
        default: return MTLBlendFactorOne;
    }
}

int gpu_init(void *native_layer, int w, int h) {
    (void)w; (void)h;
    dev = MTLCreateSystemDefaultDevice();
    if (!dev) { NSLog(@"tig: no Metal device"); return -1; }
    queue = [dev newCommandQueue];
    layer = (__bridge CAMetalLayer *)native_layer;
    layer.device = dev;
    layer.pixelFormat = MTLPixelFormatBGRA8Unorm;          // plain (non-sRGB) like a GL default framebuffer
    layer.framebufferOnly = YES;
    NSError *err = nil;
    lib = [dev newLibraryWithSource:kShader options:nil error:&err];
    if (!lib) { NSLog(@"tig: shader compile failed: %@", err); return -1; }
    pipes = [NSMutableDictionary new];
    for (int i = 0; i < 4; i++) {
        MTLSamplerDescriptor *sd = [MTLSamplerDescriptor new];
        sd.minFilter = sd.magFilter = (i & 2) ? MTLSamplerMinMagFilterLinear : MTLSamplerMinMagFilterNearest;
        sd.sAddressMode = sd.tAddressMode = (i & 1) ? MTLSamplerAddressModeClampToEdge : MTLSamplerAddressModeRepeat;
        samplers[i] = [dev newSamplerStateWithDescriptor:sd];
    }
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:1 height:1 mipmapped:NO];
    white = [dev newTextureWithDescriptor:td];
    uint8_t px[4] = { 255, 255, 255, 255 };
    [white replaceRegion:MTLRegionMake2D(0, 0, 1, 1) mipmapLevel:0 withBytes:px bytesPerRow:4];
    return 0;
}

void gpu_texture(uint32_t tid, int w, int h, const uint8_t *rgba) {
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:w height:h mipmapped:NO];
    id<MTLTexture> t = [dev newTextureWithDescriptor:td];
    [t replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:rgba bytesPerRow:(NSUInteger)w * 4];
    texs[tid & 4095] = t;
}
void gpu_texture_delete(uint32_t tid) { texs[tid & 4095] = nil; }

static id<MTLRenderPipelineState> pipeline(int blend, int src, int dst) {
    NSNumber *key = @((blend ? 1 : 0) | (src << 4) | (dst << 16));
    id<MTLRenderPipelineState> p = pipes[key];
    if (p) return p;
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [lib newFunctionWithName:@"vmain"];
    d.fragmentFunction = [lib newFunctionWithName:@"fmain"];
    MTLRenderPipelineColorAttachmentDescriptor *ca = d.colorAttachments[0];
    ca.pixelFormat = layer.pixelFormat;
    if (blend) {
        ca.blendingEnabled = YES;
        ca.sourceRGBBlendFactor = ca.sourceAlphaBlendFactor = bf(src);
        ca.destinationRGBBlendFactor = ca.destinationAlphaBlendFactor = bf(dst);
    }
    NSError *err = nil;
    p = [dev newRenderPipelineStateWithDescriptor:d error:&err];
    if (!p) NSLog(@"tig: pipeline failed: %@", err);
    pipes[key] = p;
    return p;
}

void gpu_present(const GFrame *f) {
    @autoreleasepool {
        nframes++;
        {   // A hidden/minimized/occluded window never releases drawables, so nextDrawable would stall ~1s per frame.
            id owner = layer.delegate; NSWindow *w = [owner respondsToSelector:@selector(window)] ? [owner window] : nil;
            if (w && (w.isMiniaturized || !(w.occlusionState & NSWindowOcclusionStateVisible))) { usleep(16000); return; }
        }
        id<CAMetalDrawable> drawable = [layer nextDrawable];
        if (!drawable) return;
        NSUInteger fbH = drawable.texture.height;
        id<MTLBuffer> vb = f->nverts ? [dev newBufferWithBytes:f->verts length:(NSUInteger)f->nverts * sizeof(GVert)
                                                       options:MTLResourceStorageModeShared] : nil;
        id<MTLCommandBuffer> cb = [queue commandBuffer];
        id<MTLRenderCommandEncoder> enc = nil;
        float clear[4] = { 0, 0, 0, 1 };
        BOOL cleared = NO;                                        // has the drawable been cleared in this frame yet?
        for (uint32_t i = 0; i < f->ncmds; i++) {
            const GCmd *c = &f->cmds[i];
            if (c->kind == 1) {                                   // glClear: start a new pass with that clear color
                if (enc) { [enc endEncoding]; enc = nil; }
                memcpy(clear, c->clear, sizeof clear); cleared = NO;
                continue;
            }
            if (!enc) {
                MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
                rp.colorAttachments[0].texture = drawable.texture;
                rp.colorAttachments[0].storeAction = MTLStoreActionStore;
                rp.colorAttachments[0].loadAction = cleared ? MTLLoadActionLoad : MTLLoadActionClear;
                rp.colorAttachments[0].clearColor = MTLClearColorMake(clear[0], clear[1], clear[2], 1);
                cleared = YES;
                enc = [cb renderCommandEncoderWithDescriptor:rp];
            }
            MTLViewport vp = { (double)c->vp[0], (double)(fbH - (NSUInteger)(c->vp[1] + c->vp[3])), (double)c->vp[2], (double)c->vp[3], 0, 1 };
            [enc setViewport:vp];
            [enc setRenderPipelineState:pipeline(c->blend, c->src, c->dst)];
            [enc setVertexBuffer:vb offset:0 atIndex:0];
            id<MTLTexture> t = c->tex ? texs[c->tex & 4095] : nil;
            [enc setFragmentTexture:(t ? t : white) atIndex:0];
            [enc setFragmentSamplerState:samplers[(c->linear ? 2 : 0) | (c->clamp ? 1 : 0)] atIndex:0];
            [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:c->first vertexCount:c->count];
        }
        if (!enc) {                                               // frame had only clears (or nothing): still clear the screen
            MTLRenderPassDescriptor *rp = [MTLRenderPassDescriptor renderPassDescriptor];
            rp.colorAttachments[0].texture = drawable.texture;
            rp.colorAttachments[0].loadAction = cleared ? MTLLoadActionLoad : MTLLoadActionClear;
            rp.colorAttachments[0].clearColor = MTLClearColorMake(clear[0], clear[1], clear[2], 1);
            rp.colorAttachments[0].storeAction = MTLStoreActionStore;
            enc = [cb renderCommandEncoderWithDescriptor:rp];
        }
        [enc endEncoding];
        [cb presentDrawable:drawable];
        [cb commit];
    }
}

void gpu_stats(unsigned *a, unsigned *b, unsigned *c, unsigned *d) { *a = nframes; *b = *c = *d = 0; }

// The game sends one zero-argument Objective-C message to its NSWindow (the selector name is a C string in its image).
// Only messages the window actually responds to are delivered.
int gpu_native_window_msg(void *sdl_window, const char *selector) {
    if (!sdl_window || !selector) return 0;
    for (const char *p = selector; *p; p++) if (*p < 0x20 || *p > 0x7e) return 0;       // not a plausible selector name
    SDL_SysWMinfo info; SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo((SDL_Window *)sdl_window, &info) || info.subsystem != SDL_SYSWM_COCOA) return 0;
    NSWindow *win = info.info.cocoa.window;
    SEL sel = sel_registerName(selector);
    if (![win respondsToSelector:sel]) return 0;
    ((void (*)(id, SEL))objc_msgSend)(win, sel);
    return 0;
}

// Native folder picker for the game's Carbon "choose folder" dialog (custom levels). Returns 1 and a UTF-8 path on OK.
int gpu_choose_folder(char *out, int n) {
    __block int ok = 0;
    void (^run)(void) = ^{
        NSArray<NSWindow *> *wins = [NSApp.windows copy];
        SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");    // SDL would minimize the fullscreen game window when the panel takes focus
        NSOpenPanel *p = [NSOpenPanel openPanel];
        p.canChooseFiles = NO; p.canChooseDirectories = YES; p.canCreateDirectories = YES; p.allowsMultipleSelection = NO;
        p.message = @"Choose a folder";
        [NSApp activateIgnoringOtherApps:YES];
        if ([p runModal] == NSModalResponseOK && p.URL) { snprintf(out, n, "%s", p.URL.path.fileSystemRepresentation); ok = 1; }
        [NSApp activateIgnoringOtherApps:YES];
        for (NSWindow *w in wins) { if (w.isMiniaturized) [w deminiaturize:nil]; if (w.isVisible || w.isMiniaturized) [w makeKeyAndOrderFront:nil]; }
    };
    if ([NSThread isMainThread]) run(); else dispatch_sync(dispatch_get_main_queue(), run);
    return ok;
}
