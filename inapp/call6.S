/* One-shot call stub for baize_eufy 1.2.2.2, with a return value and up to six arguments.
 *
 * Lives at 0xb72d80 and is reached from the periodic log call in
 * video_main_callback (0x45f364). Parameter block at 0xb72e40:
 *   +0 function, +4..+24 six arguments, +28 return value.
 * Flag at 0xb72e20: 0 armed, 1 running, 2 finished. Then it continues to the logger.
 */
    .set noreorder
    .set noat
    .text
    .globl call6
call6:
    addiu $sp, $sp, -56
    sw    $ra, 52($sp)
    sw    $a0, 48($sp)
    sw    $a1, 44($sp)
    sw    $a2, 40($sp)
    sw    $a3, 36($sp)
    lui   $t0, 0xb7
    lw    $t1, 0x2e20($t0)
    bnez  $t1, 1f
    nop
    addiu $t1, $zero, 1
    sw    $t1, 0x2e20($t0)
    lw    $t1, 0x2e54($t0)
    sw    $t1, 16($sp)
    lw    $t1, 0x2e58($t0)
    sw    $t1, 20($sp)
    lw    $a0, 0x2e44($t0)
    lw    $a1, 0x2e48($t0)
    lw    $a2, 0x2e4c($t0)
    lw    $t9, 0x2e40($t0)
    jalr  $t9
    lw    $a3, 0x2e50($t0)
    lui   $t0, 0xb7
    sw    $v0, 0x2e5c($t0)
    addiu $t1, $zero, 2
    sw    $t1, 0x2e20($t0)
1:  lw    $ra, 52($sp)
    lw    $a0, 48($sp)
    lw    $a1, 44($sp)
    lw    $a2, 40($sp)
    lw    $a3, 36($sp)
    lui   $t1, 0x99
    ori   $t1, $t1, 0xabe0
    jr    $t1
    addiu $sp, $sp, 56
