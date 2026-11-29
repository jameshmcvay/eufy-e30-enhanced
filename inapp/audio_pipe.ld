/* The in-app audio pipeline as one flat image at PIPE_BASE. The app's own code is
 * at 0x00400000 to 0x00b73000 and its heap follows, so 0x08000000 is clear of both
 * and still within reach of a "jal" from the app. */
PIPE_BASE = 0x08000000;
ENTRY(pipe_vectors)
SECTIONS
{
    . = PIPE_BASE;
    .image : { KEEP(*(.vectors)) *(.text .text.*) *(.rodata .rodata.*) *(.data .data.*) *(.sdata .sdata.*) *(.got .got.*) }
    __image_end = .;
    .bss : { *(.sbss .sbss.*) *(.bss .bss.*) *(COMMON) }
    __bss_end = .;
    /DISCARD/ : { *(.eh_frame_hdr) *(.MIPS.abiflags) *(.reginfo) *(.pdr) *(.comment) *(.eh_frame) *(.mdebug.*) *(.note.*) *(.gnu.*) }
}
