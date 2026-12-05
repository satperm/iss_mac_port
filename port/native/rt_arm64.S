// Native arm64 runtime glue for lifted code (static recompilation; LOCAL ONLY).
// Ctx layout (lifted.h): rax 0x00 rcx 0x08 rdx 0x10 rbx 0x18 rsp 0x20 rbp 0x28 rsi 0x30 rdi 0x38
// r8 0x40 r9 0x48 ... v[16][8] at 0x80 (32 bytes per register), fs_base 0x280.
        .text
        .p2align 2
        .globl _native_hle_invoke
// native_hle_invoke(fn, ctx): call a host function with the guest's SysV arguments.
_native_hle_invoke:
        stp x29, x30, [sp, #-32]!
        mov x29, sp
        stp x19, x20, [sp, #16]
        mov x19, x1
        mov x16, x0
        ldr x9, [x19, #0x20]
        sub sp, sp, #64
        ldp x10, x11, [x9, #24]
        stp x10, x11, [sp, #0]
        ldp x10, x11, [x9, #40]
        stp x10, x11, [sp, #16]
        ldp x10, x11, [x9, #56]
        stp x10, x11, [sp, #32]
        ldp x10, x11, [x9, #72]
        stp x10, x11, [sp, #48]
        ldr x6, [x9, #8]
        ldr x7, [x9, #16]
        ldr x0, [x19, #0x38]
        ldr x1, [x19, #0x30]
        ldr x2, [x19, #0x10]
        ldr x3, [x19, #0x08]
        ldr x4, [x19, #0x40]
        ldr x5, [x19, #0x48]
        ldr q0, [x19, #0x80]
        ldr q1, [x19, #0xa0]
        ldr q2, [x19, #0xc0]
        ldr q3, [x19, #0xe0]
        ldr q4, [x19, #0x100]
        ldr q5, [x19, #0x120]
        ldr q6, [x19, #0x140]
        ldr q7, [x19, #0x160]
        blr x16
        str x0, [x19, #0x00]
        str x1, [x19, #0x10]
        str q0, [x19, #0x80]
        str q1, [x19, #0xa0]
        add sp, sp, #64
        ldp x19, x20, [sp, #16]
        ldp x29, x30, [sp], #32
        ret

        .globl _native_host_to_guest_tramp
// Entered (from the fault handler) instead of executing guest x86 bytes: x16 = the guest
// address the host tried to call, x0-x5 its arguments, lr = where to return.
_native_host_to_guest_tramp:
        stp x29, x30, [sp, #-16]!
        mov x29, sp
        mov x6, x5
        mov x5, x4
        mov x4, x3
        mov x3, x2
        mov x2, x1
        mov x1, x0
        mov x0, x16
        bl _native_guest_call
        ldp x29, x30, [sp], #16
        ret
