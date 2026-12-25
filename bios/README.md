
This BIOS is an open source replacement for Nintendo's official BIOS.
It was written originally by Normmatt and the VBA/VBA-M team, and its source
code can be found at https://github.com/Nebuleon/ReGBA/tree/master/bios

It is distributed under the GPL2 license (see repo)

MultiBoot (SWI 25h, and the receiver that starts when Start and Select are held
at boot) was added to it here, in source/multiboot.s. The receiver works in
multiplayer mode only. open_gba_bios.bin gets it from multiboot/Makefile, which
needs binutils for ARM (`make -C bios/multiboot`) and leaves the rest of the
BIOS as it is. `make -C bios/multiboot check` says whether the two agree.
