// The ways into the program's code from native code, and to its thread variables. Slots of the thread: 4000 its x17, 4008 its x28, 4016 our own stack.
.text
.macro THREAD r
    mrs \r, tpidrro_el0
    and \r, \r, #0xfffffffffffffff8
.endm

// x17: where in the program's code, and the top bit when valve_returned is to see the result. Everything else as for a call there.
.globl _valve_enter
.p2align 4
_valve_enter:
    THREAD x16
    ldr x16, [x16, #4016]
    cbz x16, 2f
1:  stp x28, x30, [x16]
    mov x28, sp
    stp x28, x17, [x16, #16]
    and x17, x17, #0x7fffffffffffffff
    add x16, x16, #32
    THREAD x28
    str x16, [x28, #4016]
    adr x30, _valve_back
    adrp x28, _pieces_shift@GOTPAGE
    ldr x28, [x28, _pieces_shift@GOTPAGEOFF]
    ldr x28, [x28]
    add x28, x28, x17, lsl #2
    ldr x17, [x28]
    br x17
2:  stp x29, x30, [sp, #-240]!
    mov x29, sp
    stp x0, x1, [sp, #16]
    stp x2, x3, [sp, #32]
    stp x4, x5, [sp, #48]
    stp x6, x7, [sp, #64]
    stp x8, x17, [sp, #80]
    stp q0, q1, [sp, #96]
    stp q2, q3, [sp, #128]
    stp q4, q5, [sp, #160]
    stp q6, q7, [sp, #192]
    bl _valve_thread
    mov x16, x0
    ldp x0, x1, [sp, #16]
    ldp x2, x3, [sp, #32]
    ldp x4, x5, [sp, #48]
    ldp x6, x7, [sp, #64]
    ldp x8, x17, [sp, #80]
    ldp q0, q1, [sp, #96]
    ldp q2, q3, [sp, #128]
    ldp q4, q5, [sp, #160]
    ldp q6, q7, [sp, #192]
    ldp x29, x30, [sp], #240
    b 1b

// Where the program returns to. Its jobs have stacks of their own and are switched in any order, so the record is the newest one with this stack
// pointer, not always the last. Taken ones have 0 there and go once they are last.
.globl _valve_back
.p2align 4
_valve_back:
    THREAD x16
    ldr x17, [x16, #4016]
    mov x30, sp
3:  sub x17, x17, #32
    ldr x28, [x17, #16]
    cmp x28, x30
    b.ne 3b
    ldr x30, [x17, #24]
    tbnz x30, #63, 12f
    str xzr, [x17, #16]
    ldp x28, x30, [x17]
    ldr x17, [x16, #4016]
5:  ldur x16, [x17, #-16]
    cbnz x16, 6f
    sub x17, x17, #32
    b 5b
6:  THREAD x16
    str x17, [x16, #4016]
    ret
12: str xzr, [x17, #24]
    sub sp, sp, #96
    stp x0, x1, [sp]
    stp q0, q1, [sp, #16]
    stp q2, q3, [sp, #48]
    str x29, [sp, #80]
    mov x29, sp
    bl _valve_returned
    ldp x0, x1, [sp]
    ldp q0, q1, [sp, #16]
    ldp q2, q3, [sp, #48]
    ldr x29, [sp, #80]
    add sp, sp, #96
    b _valve_back

// The program's own setjmp and longjmp: its x28 is in the thread's slot, the real one is our position
.globl _valve_setjmp
.p2align 4
_valve_setjmp:
    THREAD x16
    ldr x16, [x16, #4008]
    mov x17, sp
    stp x19, x20, [x0]
    stp x21, x22, [x0, #16]
    stp x23, x24, [x0, #32]
    stp x25, x26, [x0, #48]
    stp x27, x28, [x0, #64]
    stp x29, x30, [x0, #80]
    stp x16, x17, [x0, #96]
    stp d8, d9, [x0, #112]
    stp d10, d11, [x0, #128]
    stp d12, d13, [x0, #144]
    stp d14, d15, [x0, #160]
    mov w0, #0
    ret
.globl _valve_longjmp
.p2align 4
_valve_longjmp:
    ldp x19, x20, [x0]
    ldp x21, x22, [x0, #16]
    ldp x23, x24, [x0, #32]
    ldp x25, x26, [x0, #48]
    ldp x27, x28, [x0, #64]
    ldp x29, x30, [x0, #80]
    ldp x16, x17, [x0, #96]
    ldp d8, d9, [x0, #112]
    ldp d10, d11, [x0, #128]
    ldp d12, d13, [x0, #144]
    ldp d14, d15, [x0, #160]
    mov sp, x17
    THREAD x17
    str x16, [x17, #4008]
    cmp w1, #0
    csinc w0, w1, wzr, ne
    ret


// A thread variable's address: only x0, x16 and x17 may change
.globl _valve_variable
.p2align 4
_valve_variable:
    ldr x16, [x0, #8]
    THREAD x17
    ldr x16, [x17, x16, lsl #3]
    cbz x16, 4f
    ldr x17, [x0, #16]
    add x0, x16, x17
    ret
4:  sub sp, sp, #672
    stp x29, x30, [sp]
    mov x29, sp
    stp x0, x1, [sp, #16]
    stp x2, x3, [sp, #32]
    stp x4, x5, [sp, #48]
    stp x6, x7, [sp, #64]
    stp x8, x9, [sp, #80]
    stp x10, x11, [sp, #96]
    stp x12, x13, [sp, #112]
    stp x14, x15, [sp, #128]
    stp q0, q1, [sp, #144]
    stp q2, q3, [sp, #176]
    stp q4, q5, [sp, #208]
    stp q6, q7, [sp, #240]
    stp q16, q17, [sp, #272]
    stp q18, q19, [sp, #304]
    stp q20, q21, [sp, #336]
    stp q22, q23, [sp, #368]
    stp q24, q25, [sp, #400]
    stp q26, q27, [sp, #432]
    stp q28, q29, [sp, #464]
    stp q30, q31, [sp, #496]
    ldr x0, [x0, #8]
    bl _valve_variables
    mov x16, x0
    ldp x0, x1, [sp, #16]
    ldp x2, x3, [sp, #32]
    ldp x4, x5, [sp, #48]
    ldp x6, x7, [sp, #64]
    ldp x8, x9, [sp, #80]
    ldp x10, x11, [sp, #96]
    ldp x12, x13, [sp, #112]
    ldp x14, x15, [sp, #128]
    ldp q0, q1, [sp, #144]
    ldp q2, q3, [sp, #176]
    ldp q4, q5, [sp, #208]
    ldp q6, q7, [sp, #240]
    ldp q16, q17, [sp, #272]
    ldp q18, q19, [sp, #304]
    ldp q20, q21, [sp, #336]
    ldp q22, q23, [sp, #368]
    ldp q24, q25, [sp, #400]
    ldp q26, q27, [sp, #432]
    ldp q28, q29, [sp, #464]
    ldp q30, q31, [sp, #496]
    ldp x29, x30, [sp]
    add sp, sp, #672
    ldr x17, [x0, #16]
    add x0, x16, x17
    ret

// valve_same(at, x0..x15 and x17, v0..v31, through pieces): a call with every register and 128 bytes of stack given
.globl _valve_same
.p2align 4
_valve_same:
    stp x29, x30, [sp, #-176]!
    mov x29, sp
    stp x19, x20, [sp, #16]
    stp x21, x22, [sp, #32]
    stp x23, x24, [sp, #48]
    stp x25, x26, [sp, #64]
    stp x27, x28, [sp, #80]
    stp d8, d9, [sp, #96]
    stp d10, d11, [sp, #112]
    stp d12, d13, [sp, #128]
    stp d14, d15, [sp, #144]
    sub sp, sp, #128
    mov x19, x0
    mov x20, x1
    mov x21, x3
    mov x9, sp
    mov x10, #0
7:  ldr x11, [x20, x10]
    str x11, [x9, x10]
    add x10, x10, #8
    cmp x10, #128
    b.ne 7b
    ld1 {v0.16b, v1.16b, v2.16b, v3.16b}, [x2], #64
    ld1 {v4.16b, v5.16b, v6.16b, v7.16b}, [x2], #64
    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x2], #64
    ld1 {v12.16b, v13.16b, v14.16b, v15.16b}, [x2], #64
    ld1 {v16.16b, v17.16b, v18.16b, v19.16b}, [x2], #64
    ld1 {v20.16b, v21.16b, v22.16b, v23.16b}, [x2], #64
    ld1 {v24.16b, v25.16b, v26.16b, v27.16b}, [x2], #64
    ld1 {v28.16b, v29.16b, v30.16b, v31.16b}, [x2], #64
    ldp x2, x3, [x20, #16]
    ldp x4, x5, [x20, #32]
    ldp x6, x7, [x20, #48]
    ldp x8, x9, [x20, #64]
    ldp x10, x11, [x20, #80]
    ldp x12, x13, [x20, #96]
    ldp x14, x15, [x20, #112]
    ldp x0, x1, [x20]
    cbnz x21, 8f
    ldr x17, [x20, #136]
    THREAD x16
    ldr x16, [x16, #4016]
    add x16, x16, #32          // as valve_enter leaves it
    blr x19
    b 9f
8:  THREAD x16
    ldr x17, [x20, #136]
    str x17, [x16, #4000]
    mov x17, x19
    bl _valve_enter
9:  mov sp, x29
    ldp x19, x20, [sp, #16]
    ldp x21, x22, [sp, #32]
    ldp x23, x24, [sp, #48]
    ldp x25, x26, [sp, #64]
    ldp x27, x28, [sp, #80]
    ldp d8, d9, [sp, #96]
    ldp d10, d11, [sp, #112]
    ldp d12, d13, [sp, #128]
    ldp d14, d15, [sp, #144]
    ldp x29, x30, [sp], #176
    ret

// The signed ways in. valve_ways[n] is what Apple's code gets for a function of the program, whose place is in valve_targets[n].
.globl _valve_ways, _valve_gates
.p2align 14
_valve_ways:
.rept 32768
    adr x17, .
    b 10f
.endr
10: adrp x16, _valve_ways@PAGE
    sub x17, x17, x16
    adrp x16, _valve_targets@PAGE
    ldr x17, [x16, x17]
    b _valve_enter

// And what the program gets for a function of Apple's that takes one of its own: valve_gate changes the arguments first
.p2align 14
_valve_gates:
.rept 4096
    adr x17, .
    b 11f
.endr
11: stp x29, x30, [sp, #-240]!
    mov x29, sp
    stp x0, x1, [sp, #16]
    stp x2, x3, [sp, #32]
    stp x4, x5, [sp, #48]
    stp x6, x7, [sp, #64]
    stp x8, x17, [sp, #80]
    stp q0, q1, [sp, #96]
    stp q2, q3, [sp, #128]
    stp q4, q5, [sp, #160]
    stp q6, q7, [sp, #192]
    adrp x0, _valve_gates@PAGE
    sub x0, x17, x0
    lsr x0, x0, #3
    add x1, sp, #16
    bl _valve_gate
    mov x16, x0
    ldp x0, x1, [sp, #16]
    ldp x2, x3, [sp, #32]
    ldp x4, x5, [sp, #48]
    ldp x6, x7, [sp, #64]
    ldr x8, [sp, #80]
    ldp q0, q1, [sp, #96]
    ldp q2, q3, [sp, #128]
    ldp q4, q5, [sp, #160]
    ldp q6, q7, [sp, #192]
    ldp x29, x30, [sp], #240
    br x16

.globl _valve_targets
.zerofill __DATA,__bss,_valve_targets,262144,14
