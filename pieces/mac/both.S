// both_native(state, code): loads the state, runs the word at code + 4, comes back to both_native_end. both_piece(state, cell): the same from a cell; the next cell holds both_piece_end.
.text
.macro THREAD r
    mrs \r, tpidrro_el0
    and \r, \r, #0xfffffffffffffff8
.endm
.macro SAVEHOST
    stp x29, x30, [sp, #-176]!
    stp x19, x20, [sp, #16]
    stp x21, x22, [sp, #32]
    stp x23, x24, [sp, #48]
    stp x25, x26, [sp, #64]
    stp x27, x28, [sp, #80]
    stp d8, d9, [sp, #96]
    stp d10, d11, [sp, #112]
    stp d12, d13, [sp, #128]
    stp d14, d15, [sp, #144]
    mov x9, sp
    adrp x10, _both_host@PAGE
    str x9, [x10, _both_host@PAGEOFF]
    adrp x10, _both_state@PAGE
    str x0, [x10, _both_state@PAGEOFF]
.endm
.macro LOADVECTORS
    add x9, x0, #272
    ld1 {v0.16b, v1.16b, v2.16b, v3.16b}, [x9], #64
    ld1 {v4.16b, v5.16b, v6.16b, v7.16b}, [x9], #64
    ld1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x9], #64
    ld1 {v12.16b, v13.16b, v14.16b, v15.16b}, [x9], #64
    ld1 {v16.16b, v17.16b, v18.16b, v19.16b}, [x9], #64
    ld1 {v20.16b, v21.16b, v22.16b, v23.16b}, [x9], #64
    ld1 {v24.16b, v25.16b, v26.16b, v27.16b}, [x9], #64
    ld1 {v28.16b, v29.16b, v30.16b, v31.16b}, [x9], #64
    ldr x9, [x0, #248]
    mov sp, x9
    ldr x9, [x0, #256]
    msr nzcv, x9
.endm
.macro LOADREST
    ldp x2, x3, [x0, #16]
    ldp x4, x5, [x0, #32]
    ldp x6, x7, [x0, #48]
    ldp x8, x9, [x0, #64]
    ldp x10, x11, [x0, #80]
    ldp x12, x13, [x0, #96]
    ldp x14, x15, [x0, #112]
    ldp x19, x20, [x0, #152]
    ldp x21, x22, [x0, #168]
    ldp x23, x24, [x0, #184]
    ldp x25, x26, [x0, #200]
    ldr x27, [x0, #216]
    ldp x29, x30, [x0, #232]
.endm
.macro SAVEREST            // base x0
    stp x2, x3, [x0, #16]
    stp x4, x5, [x0, #32]
    stp x6, x7, [x0, #48]
    stp x8, x9, [x0, #64]
    stp x10, x11, [x0, #80]
    stp x12, x13, [x0, #96]
    stp x14, x15, [x0, #112]
    stp x19, x20, [x0, #152]
    stp x21, x22, [x0, #168]
    stp x23, x24, [x0, #184]
    stp x25, x26, [x0, #200]
    str x27, [x0, #216]
    stp x29, x30, [x0, #232]
    mov x9, sp
    str x9, [x0, #248]
    mrs x9, nzcv
    str x9, [x0, #256]
    add x9, x0, #272
    st1 {v0.16b, v1.16b, v2.16b, v3.16b}, [x9], #64
    st1 {v4.16b, v5.16b, v6.16b, v7.16b}, [x9], #64
    st1 {v8.16b, v9.16b, v10.16b, v11.16b}, [x9], #64
    st1 {v12.16b, v13.16b, v14.16b, v15.16b}, [x9], #64
    st1 {v16.16b, v17.16b, v18.16b, v19.16b}, [x9], #64
    st1 {v20.16b, v21.16b, v22.16b, v23.16b}, [x9], #64
    st1 {v24.16b, v25.16b, v26.16b, v27.16b}, [x9], #64
    st1 {v28.16b, v29.16b, v30.16b, v31.16b}, [x9], #64
.endm
.macro HOST
    adrp x10, _both_host@PAGE
    ldr x9, [x10, _both_host@PAGEOFF]
    mov sp, x9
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
.endm
.globl _both_native, _both_native_end, _both_piece, _both_piece_end
.p2align 4
_both_native:
    SAVEHOST
    str x1, [x0, #136 + 8]     // x18's place: where to
    LOADVECTORS
    LOADREST
    ldp x16, x17, [x0, #128]
    ldr x28, [x0, #224]
    ldr x1, [x0, #8]
    ldr x0, [x0, #144]
    br x0                      // it begins by loading x0
.p2align 4
_both_native_end:              // jumped to with x0's value below the stack pointer, x0 free
    str x1, [sp, #-232]
    adrp x0, _both_state@PAGE
    ldr x0, [x0, _both_state@PAGEOFF]
    stp x16, x17, [x0, #128]
    str x28, [x0, #224]
    ldur x1, [sp, #-240]
    str x1, [x0]
    ldur x1, [sp, #-232]
    str x1, [x0, #8]
    SAVEREST
    HOST
.p2align 4
_both_piece:
    SAVEHOST
    LOADVECTORS
    THREAD x9
    ldr x10, [x0, #136]
    str x10, [x9, #4000]
    ldr x10, [x0, #224]
    str x10, [x9, #4008]
    mov x28, x1
    LOADREST
    ldr x16, [x0, #128]
    ldp x0, x1, [x0]
    ldr x17, [x28]
    br x17
.p2align 4
_both_piece_end:
    adrp x17, _both_state@PAGE
    ldr x17, [x17, _both_state@PAGEOFF]
    stp x0, x1, [x17]
    str x16, [x17, #128]
    mov x0, x17
    SAVEREST
    THREAD x9
    ldr x10, [x9, #4000]
    str x10, [x0, #136]
    ldr x10, [x9, #4008]
    str x10, [x0, #224]
    HOST
.data
.globl _both_host, _both_state
.p2align 3
_both_host: .quad 0
_both_state: .quad 0
