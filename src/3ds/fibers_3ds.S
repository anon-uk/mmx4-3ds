@ Cooperative fiber context switcher for Nintendo 3DS (ARMv6K, hard-float VFPv2).
@
@ void mmx4_3ds_fiber_switch(void** from_sp, void* to_sp);
@   r0 = &from_sp
@   r1 = to_sp
@
@ Stack frame layout (104 bytes = 26 words, preserving 8-byte ARM EABI stack alignment):
@   [sp +   0 .. sp +  63] : d8 - d15 (8 x 8-byte VFP callee-saved regs = 64 bytes)
@   [sp +  64]             : r3       (4-byte alignment padding)
@   [sp +  68 .. sp +  99] : r4 - r11 (8 x 4-byte ARM callee-saved regs = 32 bytes)
@   [sp + 100]             : lr / pc  (4 bytes)

    .syntax unified
    .arch armv6k
    .fpu vfpv2
    .arm
    .text

    .global mmx4_3ds_fiber_switch
    .type mmx4_3ds_fiber_switch, %function
mmx4_3ds_fiber_switch:
    push    {r3-r11, lr}
    vpush   {d8-d15}
    str     sp, [r0]
    mov     sp, r1
    vpop    {d8-d15}
    pop     {r3-r11, pc}
    .size mmx4_3ds_fiber_switch, .-mmx4_3ds_fiber_switch

    .global mmx4_3ds_fiber_trampoline
    .type mmx4_3ds_fiber_trampoline, %function
mmx4_3ds_fiber_trampoline:
    @ r4 holds the thread slot index set up by prepare_thread().
    mov     r0, r4
    bl      mmx4_3ds_fiber_entry
1:
    b       1b
    .size mmx4_3ds_fiber_trampoline, .-mmx4_3ds_fiber_trampoline
