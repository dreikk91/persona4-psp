#!/bin/sh
# mk.sh OUT : edk.prx (kernel) and edu.prx and edc.prx (user) from this folder into OUT; PSPDEV must be set (b601, docs/vram_edram.md)
set -e
S=$(cd "$(dirname "$0")" && pwd); O=${1:?output folder}; B=$PSPDEV/bin; K=$PSPDEV/psp/sdk; mkdir -p "$O"
F="-O2 -G0 -Wall -fno-builtin -ffreestanding -D_PSP_FW_VERSION=600 -I$K/include"
"$B"/psp-build-exports -b "$S/edk.exp" > "$O/edkx.c"
"$B"/psp-gcc $F -c "$S/edk.c" -o "$O/edk.o"
"$B"/psp-gcc $F -c "$S/imp.S" -o "$O/imp.o"
"$B"/psp-gcc $F -c "$O/edkx.c" -o "$O/edkx.o"
"$B"/psp-gcc -G0 -nostartfiles -L"$K/lib" -specs="$K/lib/prxspecs" -Wl,-q,-T"$K/lib/linkfile.prx" "$O/edk.o" "$O/imp.o" "$O/edkx.o" -lpspkernel -lgcc -o "$O/edk.elf"
"$B"/psp-fixup-imports "$O/edk.elf" && "$B"/psp-prxgen "$O/edk.elf" "$O/edk.prx"
for p in edu edc; do
"$B"/psp-gcc -O2 -G0 -Wall -D_PSP_FW_VERSION=600 -I"$K/include" -c "$S/$p.c" -o "$O/$p.o"
"$B"/psp-gcc -G0 -L"$K/lib" -Wl,-zmax-page-size=128 -specs="$K/lib/prxspecs" -Wl,-q,-T"$K/lib/linkfile.prx" "$O/$p.o" "$K/lib/prxexports.o" -lpspgu -lpspge -lpspdisplay -lpspvfpu -lm -o "$O/$p.elf"
"$B"/psp-fixup-imports "$O/$p.elf" && "$B"/psp-prxgen "$O/$p.elf" "$O/$p.prx"
done
ls -la "$O"/*.prx
