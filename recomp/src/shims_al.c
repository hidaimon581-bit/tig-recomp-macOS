/* OpenAL shims. OpenAL's ids/enums/floats are 32-bit on both sides, so the real path (-DTIG_HAVE_OPENAL,
   macOS: the system OpenAL framework) forwards directly, converting only pointers and device/context
   handles. Headless mode keeps a minimal fake (buffers/sources/queues) so the game's audio code runs. */
#define _GNU_SOURCE
#include "rt.h"
#include <stdlib.h>
#ifdef TIG_HAVE_OPENAL
#ifdef __APPLE__
#include <OpenAL/al.h>
#include <OpenAL/alc.h>
#else
#include <AL/al.h>
#include <AL/alc.h>
#endif
#endif

#define S(name) void shim##name(CPU *c)
#define A(n) ARG32(c,n)
#define AL_SOURCE_STATE 0x1010
#define AL_BUFFERS_QUEUED 0x1015
#define AL_BUFFERS_PROCESSED 0x1016
#define AL_STOPPED 0x1014
#define AL_PLAYING 0x1012

static uint32_t gstr(const char *s){ static char *keys[32]; static uint32_t vals[32]; static int n;
    for(int i=0;i<n;i++) if(!strcmp(keys[i],s)) return vals[i]; if(n>=32) return 0; keys[n]=strdup(s); return vals[n++]=gstrdup_host(s); }

#ifdef TIG_HAVE_OPENAL
S(_alcOpenDevice){ RET32(c, rt_htok(alcOpenDevice(A(0)?GPTR(A(0)):0))); }
S(_alcCloseDevice){ RET32(c, alcCloseDevice(rt_hptr(A(0)))); }
S(_alcCreateContext){ RET32(c, rt_htok(alcCreateContext(rt_hptr(A(0)), A(1)?(const ALCint*)GPTR(A(1)):0))); }
S(_alcDestroyContext){ alcDestroyContext(rt_hptr(A(0))); }
S(_alcMakeContextCurrent){ RET32(c, alcMakeContextCurrent(rt_hptr(A(0)))); }
S(_alcGetCurrentContext){ RET32(c, rt_htok(alcGetCurrentContext())); }
S(_alcGetContextsDevice){ RET32(c, rt_htok(alcGetContextsDevice(rt_hptr(A(0))))); }
S(_alcGetError){ RET32(c, alcGetError(rt_hptr(A(0)))); }
S(_alcIsExtensionPresent){ RET32(c, alcIsExtensionPresent(rt_hptr(A(0)), GPTR(A(1)))); }
S(_alcGetString){ const char *s=alcGetString(rt_hptr(A(0)),A(1)); RET32(c, s?gstr(s):0); }
S(_alcGetProcAddress){ RET32(c, 0); }
S(_alGetError){ RET32(c, alGetError()); }
S(_alIsExtensionPresent){ RET32(c, alIsExtensionPresent(GPTR(A(0)))); }
S(_alGetEnumValue){ RET32(c, alGetEnumValue(GPTR(A(0)))); }
S(_alGenBuffers){ alGenBuffers((ALsizei)A(0),(ALuint*)GPTR(A(1))); }
S(_alDeleteBuffers){ alDeleteBuffers((ALsizei)A(0),(const ALuint*)GPTR(A(1))); }
S(_alIsBuffer){ RET32(c, alIsBuffer(A(0))); }
S(_alBufferData){ alBufferData(A(0),A(1),GPTR(A(2)),(ALsizei)A(3),(ALsizei)A(4)); }
S(_alGetBufferi){ alGetBufferi(A(0),A(1),(ALint*)GPTR(A(2))); }
S(_alGenSources){ alGenSources((ALsizei)A(0),(ALuint*)GPTR(A(1))); }
S(_alDeleteSources){ alDeleteSources((ALsizei)A(0),(const ALuint*)GPTR(A(1))); }
S(_alIsSource){ RET32(c, alIsSource(A(0))); }
S(_alSourcei){ alSourcei(A(0),A(1),(ALint)A(2)); }
S(_alSourcef){ alSourcef(A(0),A(1),ARGF(c,2)); }
S(_alSource3f){ alSource3f(A(0),A(1),ARGF(c,2),ARGF(c,3),ARGF(c,4)); }
S(_alListener3f){ alListener3f(A(0),ARGF(c,1),ARGF(c,2),ARGF(c,3)); }
S(_alGetSourcei){ alGetSourcei(A(0),A(1),(ALint*)GPTR(A(2))); }
S(_alSourcePlay){ alSourcePlay(A(0)); }
S(_alSourcePause){ alSourcePause(A(0)); }
S(_alSourceStop){ alSourceStop(A(0)); }
S(_alSourceRewind){ alSourceRewind(A(0)); }
S(_alSourceQueueBuffers){ alSourceQueueBuffers(A(0),(ALsizei)A(1),(const ALuint*)GPTR(A(2))); }
S(_alSourceUnqueueBuffers){ alSourceUnqueueBuffers(A(0),(ALsizei)A(1),(ALuint*)GPTR(A(2))); }
#else
/* ---- headless fake ---- */
static uint32_t next_id = 1; static int queued[1024], err;
S(_alcOpenDevice){ RET32(c, 0xA1C0001); }
S(_alcCloseDevice){ RET32(c, 1); }
S(_alcCreateContext){ RET32(c, 0xA1C0002); }
S(_alcDestroyContext){ }
S(_alcMakeContextCurrent){ RET32(c, 1); }
S(_alcGetCurrentContext){ RET32(c, 0xA1C0002); }
S(_alcGetContextsDevice){ RET32(c, 0xA1C0001); }
S(_alcGetError){ RET32(c, 0); }
S(_alcIsExtensionPresent){ RET32(c, 0); }
S(_alcGetString){ RET32(c, gstr("Headless")); }
S(_alcGetProcAddress){ RET32(c, 0); }
S(_alGetError){ RET32(c, 0); }
S(_alIsExtensionPresent){ RET32(c, 0); }
S(_alGetEnumValue){ RET32(c, 0); }
S(_alGenBuffers){ for(uint32_t i=0;i<A(0);i++) st32(A(1)+4*i,next_id++); }
S(_alDeleteBuffers){ }
S(_alIsBuffer){ RET32(c, 1); }
S(_alBufferData){ }
S(_alGetBufferi){ if (A(1)==0x2004) st32(A(2),0); else st32(A(2),0); }
S(_alGenSources){ for(uint32_t i=0;i<A(0);i++) st32(A(1)+4*i,next_id++); }
S(_alDeleteSources){ }
S(_alIsSource){ RET32(c, 1); }
S(_alSourcei){ }
S(_alSourcef){ }
S(_alSource3f){ }
S(_alListener3f){ }
S(_alGetSourcei){ uint32_t src=A(0)&1023; int v = A(1)==AL_SOURCE_STATE ? AL_STOPPED : (A(1)==AL_BUFFERS_QUEUED||A(1)==AL_BUFFERS_PROCESSED) ? queued[src] : 0; st32(A(2),(uint32_t)v); }
S(_alSourcePlay){ }
S(_alSourcePause){ }
S(_alSourceStop){ }
S(_alSourceRewind){ }
S(_alSourceQueueBuffers){ queued[A(0)&1023]+=(int)A(1); }
S(_alSourceUnqueueBuffers){ int *q=&queued[A(0)&1023]; *q-= (int)A(1); if(*q<0)*q=0; }
#endif
