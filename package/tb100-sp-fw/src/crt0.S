    .section .ivt, "ax", @progbits
    .align 4
    .global _ivt
_ivt:
    j       _start          /* Vektor 0  (0x00): Reset */
    j       isr_default     /* Vektor 1  (0x08): Memory Error */
    j       isr_default     /* Vektor 2  (0x10): Instruction Error */
    j       isr_timer0      /* Vektor 3  (0x18): Timer 0 (System Tick) */
    j       isr_timer1      /* Vektor 4  (0x20): Timer 1 / Watchdog */
    j       isr_default     /* Vektor 5  (0x28): Hardware IRQ 5 */
    j       isr_default     /* Vektor 6  (0x30): Hardware IRQ 6 */
    j       isr_default     /* Vektor 7  (0x38): Hardware IRQ 7 */
    j       isr_demux_dma   /* Vektor 8  (0x40): TS-Demux DMA IRQ (0x12b0) */
    j       isr_periph2     /* Vektor 9  (0x48): Peripherie 2 IRQ (0x1960) */
    j       isr_mailbox     /* Vektor 10 (0x50): Mailbox IPC IRQ (0x092c) */
    .rept 21
    j       isr_default     /* Vektoren 11..31 (0x58 - 0xF8) */
    .endr

/* =========================================================================
 * Reset-Handler (liegt durch Linker-Skript exakt bei 0x00000100)
 * ========================================================================= */
    .section .text.startup, "ax", @progbits
    .align 4
    .global _start
_start:
    mov     r0, 0
    mov     r1, 0
    mov     r2, 0
    mov     r3, 0
    mov     r4, 0
    mov     r5, 0
    mov     r6, 0
    mov     r7, 0
    mov     r8, 0
    mov     r9, 0
    mov     r10, 0
    mov     r11, 0
    mov     r12, 0
    mov     r13, 0
    mov     r14, 0
    mov     r15, 0
    mov     r16, 0
    mov     r17, 0
    mov     r18, 0
    mov     r19, 0
    mov     r20, 0
    mov     r21, 0
    mov     r22, 0
    mov     r23, 0
    mov     r24, 0
    mov     r25, 0

    mov     sp, __stack_top
    mov     fp, 0

    /* .data Sektion vom ROM ins SRAM kopieren */
    mov     r0, __data_start
    mov     r1, __data_load
    mov     r2, __data_end
1:
    brge    r0, r2, 2f
    ld.ab   r3, [r1, 4]
    st.ab   r3, [r0, 4]
    b       1b
2:

    /* .bss Sektion im SRAM auf 0 setzen */
    mov     r0, __bss_start
    mov     r1, __bss_end
    mov     r2, 0
3:
    brge    r0, r1, 4f
    st.ab   r2, [r0, 4]
    b       3b
4:

    jl      main

_halt:
    flag    1
    nop
    nop
    b       _halt

/* =========================================================================
 * Interrupt Service Routinen (ARC600 nutzt j.f [ilink1])
 * ========================================================================= */
    .text
    .align 4

/* Vektor 3 (0x18): Timer 0 ISR */
isr_timer0:
    st.aw   r0, [sp, -4]
    st.aw   r1, [sp, -4]

    lr      r0, [0x22]
    bclr    r0, r0, 3
    sr      r0, [0x22]

    ld      r0, [g_tick_offset]
    add     r0, r0, 1
    st      r0, [g_tick_offset]

    ld.ab   r1, [sp, 4]
    ld.ab   r0, [sp, 4]
    j.f     [ilink1]

/* Vektor 4 (0x20): Timer 1 / Watchdog ISR (0x32c0) */
isr_timer1:
    st.aw   r0, [sp, -4]
    st.aw   r1, [sp, -4]

    lr      r0, [0x101]
    bclr    r0, r0, 3
    sr      r0, [0x101]

    /* Bit 4 (0x10) im IPC-Register 0xFE001004 quittieren */
    mov     r1, 0xfe001000
    mov     r0, 0x10
    st.di   r0, [r1, 4]

    ld.ab   r1, [sp, 4]
    ld.ab   r0, [sp, 4]
    j.f     [ilink1]

/* Vektor 8 (0x40): TS-Demux DMA ISR (0x12b0) */
isr_demux_dma:
    st.aw   r0, [sp, -4]
    st.aw   r1, [sp, -4]

    /* Demux Hardware-Block 0xFF317000 */
    mov     r1, 0xff317000

    /* Overflow/Error Status (Offset 141 * 4 = 0x234) lesen & quittieren */
    ld.di.as r0, [r1, 141]
    breq    r0, 0, 1f
    st.di.as r0, [r1, 141]
1:
    /* Channel IRQ Status (Offset 142 * 4 = 0x238) lesen & quittieren */
    ld.di.as r0, [r1, 142]
    breq    r0, 0, 2f
    st.di.as r0, [r1, 142]

    /* Channel-Bits in g_demux_irq_mask sichern und Event-Bit 2 setzen */
    st      r0, [g_demux_irq_mask]
    ld      r0, [g_irq_events]
    or      r0, r0, 2
    st      r0, [g_irq_events]
2:
    ld.ab   r1, [sp, 4]
    ld.ab   r0, [sp, 4]
    j.f     [ilink1]

/* Vektor 9 (0x48): Peripherie 2 ISR (0x1960) */
isr_periph2:
    st.aw   r0, [sp, -4]
    st.aw   r1, [sp, -4]

    mov     r1, 0xff318000
    ld.di.as r0, [r1, 141]
    breq    r0, 0, 1f
    st.di.as r0, [r1, 141]
1:
    ld.di.as r0, [r1, 142]
    breq    r0, 0, 2f
    st.di.as r0, [r1, 142]

    st      r0, [g_periph2_irq_mask]
    ld      r0, [g_irq_events]
    or      r0, r0, 4
    st      r0, [g_irq_events]
2:
    ld.ab   r1, [sp, 4]
    ld.ab   r0, [sp, 4]
    j.f     [ilink1]

/* Vektor 10 (0x50): Mailbox IPC ISR (0x092c) */
isr_mailbox:
    st.aw   r0, [sp, -4]
    st.aw   r1, [sp, -4]

    /* Mailbox-Interrupt im Hardware-Register (0xfe001000) quittieren */
    mov     r1, 0xfe001000
    ld.di   r0, [r1, 0x18]
    st.di   r0, [r1, 0x18]

    /* Event-Bit 1 in g_irq_events für die Hauptschleife setzen */
    ld      r0, [g_irq_events]
    or      r0, r0, 1
    st      r0, [g_irq_events]

    ld.ab   r1, [sp, 4]
    ld.ab   r0, [sp, 4]
    j.f     [ilink1]

isr_default:
    j.f     [ilink1]

