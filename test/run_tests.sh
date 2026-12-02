#!/bin/sh
# Lifter semantics vs real x86 hardware (needs an x86-64 host), then the C++ runtime unit tests.
set -e
python3 test/difftest.py && gcc -std=gnu11 -O1 -w -masm=intel -mno-red-zone -Iinclude /tmp/dt.c -o /tmp/dt -lm && /tmp/dt
mkdir -p build
for f in rt shims_libc shims_cxx; do gcc -std=gnu11 -O1 -w -Iinclude -Isrc -c src/$f.c -o build/t_$f.o; done
gcc -std=gnu11 -O1 -w -Iinclude -Isrc test/cxxtest.c build/t_rt.o build/t_shims_libc.o build/t_shims_cxx.o -o build/cxxtest -lm -lpthread
./build/cxxtest
[ -z "$TIG_APP" ] || { echo; echo "== headless end-to-end =="; ./test/headless_smoke.sh "$TIG_APP"; }   # TIG_APP=/path/to/TheImpossibleGame.app
