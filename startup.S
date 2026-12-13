/* DOS .COM entry: CS=DS=ES=SS, load address 0x100 */
.code16
.section .text.start,"ax"
.globl _start
_start:
    cli
    movw %cs,%ax
    movw %ax,%ds
    movw %ax,%es
    movw %ax,%ss
    movl $0xFFFE,%esp
    sti
    cld
    movw $__bss_start,%di
    movw $__bss_end,%cx
    subw %di,%cx
    xorb %al,%al
    rep stosb
    calll main
    movw $0x4C00,%ax
    int $0x21
