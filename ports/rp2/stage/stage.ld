/* SPDX-License-Identifier: Apache-2.0 */
/* RP2040 boot stage: boot2 (256 bytes, the SDK's, checksummed) at flash 0,
 * the stage's vector table at 0x100 (where boot2 enters), all in 4 KB. */
MEMORY
{
    FLASH(rx) : ORIGIN = 0x10000000, LENGTH = 4K
    RAM(rwx)  : ORIGIN = 0x20000000, LENGTH = 264K
}
ENTRY(stage_main)

SECTIONS
{
    .boot2 : {
        __stage_boot2_start = .;
        KEEP (*(.boot2))
        __stage_boot2_end = .;
    } > FLASH

    .text : {
        __stage_vectors = .;
        KEEP (*(.vectors))
        *(.text*)
        *(.rodata*)
    } > FLASH

    /* nothing initialises RAM before the stage runs */
    .data : {
        __stage_data_start = .;
        *(.data*)
        __stage_data_end = .;
    } > RAM AT > FLASH
    .bss : {
        __stage_bss_start = .;
        *(.bss*) *(COMMON)
        __stage_bss_end = .;
    } > RAM
}
ASSERT(__stage_boot2_end - __stage_boot2_start == 256, "stage: boot2 must be exactly 256 bytes")
ASSERT(__stage_vectors == 0x10000100, "stage: the vector table must be at 0x10000100")
ASSERT(__stage_data_end == __stage_data_start && __stage_bss_end == __stage_bss_start,
       "stage: no .data or .bss allowed")
