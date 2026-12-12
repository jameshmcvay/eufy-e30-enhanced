# hk3fdk's entry on the camera. It is linked against the camera's own uClibc, which comes with no
# crt1, so this does what that would: the global pointer, then __uClibc_main(main, argc, argv, 0, 0,
# the loader's exit function, the stack's end). Floating point as the camera's libraries have it.
    .module fp=64
    .nan 2008
    .text
    .globl __start
    .type __start, @function
    .ent __start
__start:
    .frame $sp, 32, $ra
    .set noreorder
    move  $ra, $zero
    bal   1f
    nop
1:  .cpload $ra
    move  $ra, $zero
    .set reorder
    la    $a0, main
    lw    $a1, 0($sp)
    addiu $a2, $sp, 4
    li    $t0, -8
    and   $sp, $sp, $t0
    addiu $sp, $sp, -32
    move  $a3, $zero
    sw    $zero, 16($sp)
    sw    $v0, 20($sp)
    sw    $sp, 24($sp)
    la    $t9, __uClibc_main
    jalr  $t9
2:  b     2b
    .end __start
