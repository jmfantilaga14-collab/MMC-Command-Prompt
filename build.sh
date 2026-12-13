#!/bin/sh
# Builds MMCDOS.COM with GCC (-m16). Needs gcc + binutils on Linux/WSL.
set -e
CF="-m16 -march=i386 -Os -Wall -ffreestanding -fno-builtin -fno-pic -fno-pie -fno-stack-protector \
 -fno-asynchronous-unwind-tables -fomit-frame-pointer -fcf-protection=none \
 -fno-tree-loop-distribute-patterns -fno-ident"
gcc $CF -c mmcdos.c -o mmcdos.o
gcc -m16 -c startup.S -o startup.o
ld -m elf_i386 -nostdlib -T link.ld -o mmcdos.elf startup.o mmcdos.o
objcopy -O binary mmcdos.elf MMCDOS.COM
ls -l MMCDOS.COM
