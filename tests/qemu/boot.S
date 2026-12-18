/* boot.S - Multiboot v1 entry for the bare-metal QEMU test harness */
    .set MB_MAGIC, 0x1BADB002
    .set MB_FLAGS, 0x00000003          /* page-align modules, provide mem info */

    .section .multiboot, "a"
    .align 4
    .long MB_MAGIC
    .long MB_FLAGS
    .long -(MB_MAGIC + MB_FLAGS)

    .section .bss
    .align 16
stack_bottom:
    .skip 131072
stack_top:

    .section .text
    .global _start
_start:
    cli
    mov  $stack_top, %esp
    push %ebx                          /* multiboot info */
    push %eax                          /* multiboot magic */
    call kmain
1:  cli
    hlt
    jmp 1b
