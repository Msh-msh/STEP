    .section .text.step_start,"ax",@progbits
    .globl _step_start
    .type _step_start,@function
_step_start:
    .option push
    .option norelax
    la gp, __global_pointer$
    la tp, __step_tls_base
    call __libc_init_array
    li a0, 0
    la a1, .Lstep_argv
    mv a2, a1
    call main
    tail exit
    .option pop
    .size _step_start, .-_step_start

    .section .text.step_exit,"ax",@progbits
    .globl _exit
    .type _exit,@function
_exit:
    ebreak
    .size _exit, .-_exit

    .section .rodata.step_argv,"a",@progbits
    .balign 4
.Lstep_argv:
    .word 0
