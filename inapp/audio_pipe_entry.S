/* Fixed entry points for inapp/audio_pipe.c: PIPE_BASE + 0, + 8, + 16 and + 28. */
    .set noreorder
    .section .vectors, "ax"
    .globl pipe_vectors
pipe_vectors:
    j     pipe_init
    nop
    j     pipe_capture
    nop
/* Entered by "jal" from _audio_mgr_aac_callback: sp is that function's frame and
 * s3 the stream-buffer handle it is about to push with. */
    move  $a1, $sp
    j     pipe_sub_mask_c
    move  $a2, $s3
    j     pipe_capture_raw              /* PIPE_BASE + 28 */
    nop
