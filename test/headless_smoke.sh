#!/bin/sh
# End-to-end test of the recompiled game, headless (no window/audio): boots the lifted game, plays through the logos
# to the main menu, presses Start, and checks the frames the software rasterizer produced.
# Usage: test/headless_smoke.sh /path/to/TheImpossibleGame.app      (needs build/tig_headless: HEADLESS_TEST=1 ./build.sh ...)
set -e
APP="$1"; [ -d "$APP/Contents/MacOS" ] || { echo "usage: $0 /path/to/TheImpossibleGame.app"; exit 2; }
W=$(mktemp -d); mkdir -p "$W/Contents/MacOS"; cp -r "$APP/Contents/Resources" "$W/Contents/"      # run on a copy: the game writes files
cp "$APP/Contents/MacOS/TheImpossibleGame" "$W/Contents/MacOS/"
rm -f "$W/Contents/Resources/settings.ini" "$W/Contents/Resources/save.bin" "$W/Contents/Resources/debug.log" /tmp/tig_frame_*.ppm
set +e
TIG_HEADLESS_KEYS="560:return,640:return,700:up:40,760:up:40" TIG_DUMP_FRAMES=40,500,760 TIG_HEADLESS_FRAMES=900 \
  timeout 300 build/tig_headless "$W/Contents/MacOS/TheImpossibleGame" > "$W/out.txt" 2> "$W/err.txt"; RC=$?
set -e
python3 - "$W" $RC <<'PY'
import sys
w,rc=sys.argv[1],int(sys.argv[2]); fails=0
def check(c,m):
    global fails; print(('PASS  ' if c else 'FAIL  ')+m); fails+= (not c)
def ppm(p):
    d=open(p,'rb').read(); parts=d.split(b'\n',3); wd,ht=map(int,parts[1].split()); return wd,ht,parts[3]
log=open(w+'/Contents/Resources/debug.log').read(); err=open(w+'/err.txt').read()
check(rc==0,'exit code 0 (clean shutdown)')
check('Application closing' in log,'game logged "Application closing"')
check('Starting main loop' in log,'game reached its main loop')
check('Loading section: 2' in log and 'game_1.png' in log,'gameplay atlas (game_1.png) loaded')
check('FileNotFoundException' not in err and 'fault' not in err,'no runtime fault / uncaught exception')
import re
m=re.search(r'headless GPU: (\d+) frames presented, (\d+) vertices, (\d+) draw batches, (\d+) live textures',err)
check(bool(m) and int(m.group(1))>800 and int(m.group(2))>20000,'rendered >800 frames / >20k vertices')
check(bool(m) and int(m.group(4))==0,'all GL textures released at exit')
def count(px,wd,ht,pred,box):
    x0,y0,x1,y1=box; n=0
    for y in range(y0,y1,2):
        row=px[(y*wd+x0)*3:(y*wd+x1)*3]
        for x in range(0,len(row)-2,6):
            if pred(row[x],row[x+1],row[x+2]): n+=1
    return n
wd,ht,px=ppm('/tmp/tig_frame_40.ppm')
check((wd,ht)==(1710,1068),'framebuffer size 1710x1068 (from settings.ini)')
check(count(px,wd,ht,lambda r,g,b:r>240 and g>240 and b>240,(500,250,1210,760))>3000,'frame 40: white logo pixels present')
check(count(px,wd,ht,lambda r,g,b:r>240 and 180<g<220 and b<60,(400,640,1300,800))>500,'frame 40: yellow "grip" lettering present')
wd,ht,px=ppm('/tmp/tig_frame_500.ppm')
check(count(px,wd,ht,lambda r,g,b:r>240 and g>240 and b>240,(500,260,1210,800))>3000,'frame 500: menu text present')
check(count(px,wd,ht,lambda r,g,b:b>200 and r<80,(0,150,1710,900))>1000,'frame 500: blue side bars present')
wd,ht,px=ppm('/tmp/tig_frame_760.ppm')
check(count(px,wd,ht,lambda r,g,b:r>190 and 50<g<130 and b<60,(300,600,800,780))>300,'frame 760: orange player cube present')
check(count(px,wd,ht,lambda r,g,b:g>120 and b>130 and r<90,(0,700,1710,1068))>20000,'frame 760: teal gradient background present')
print('\nALL PASS' if not fails else '\n%d FAILED'%fails); sys.exit(1 if fails else 0)
PY
