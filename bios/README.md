
This BIOS is an open source replacement for Nintendo's official BIOS.
It was written originally by Normmatt and the VBA/VBA-M team, and its source
code can be found at https://github.com/Nebuleon/ReGBA/tree/master/bios

It is distributed under the GPL2 license (see repo)

MultiBoot (`SWI 25h` master transfer and Start+Select client boot) lives in
`bios/multiboot/` and is baked into `open_gba_bios.bin`. To regenerate it
after editing `bios/multiboot/multiboot.c`, run `make -C bios/multiboot`
(requires `clang` + `ld.lld` + `llvm-objcopy` + `llvm-nm` or
`arm-none-eabi-gcc`, plus Python 3; normal gpSP builds embed
`open_gba_bios.bin` directly and do not need these tools).
