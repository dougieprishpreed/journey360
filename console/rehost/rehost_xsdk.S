# forever360 re-host thunks for the console (xsdk: 32-bit mode, the console's calling convention; rehost.h).
#
# Between the guest (the PS3's ELFv1: frames with LR at 16(r1), TOC at 40(r1), a parameter area from 48) and host
# code built by xsdk's GCC (docs/HARDWARE.md, "The console's calling convention"):
#  - the host keeps r14-r31 (whole, std/ld) and f14-f31 across calls, but no CR field and no v0-v31: the guest
#    expects cr2-cr4 and v20-v31 kept, so these thunks save them around host code;
#  - host frames leave 0-0x5F of their caller's frame alone except what the callee may spill there, so saves here
#    start at 0x60;
#  - r2 is 0 and unused in host code, r13 is the processor control region: the guest never touches r13, and its r2
#    is restored by the guest itself after a stub (ld r2,40(r1)) or by rh_sc_common after a syscall.
# Host functions are reached with bl (the image is far smaller than 32 MB).

    .text

# ---------------------------------------------------------------------------------------------------------------
# rh_hle_thunk: patched import stubs jump here (bctr): r0 = NID, LR = the caller's return, guest TOC saved at 40(r1).
# Save area at 0x60 (rehost.h): r3-r10 [0..7], f1-f13 [8..20], caller sp [21], LR [22]; then CR at 0x118 and
# v20-v31 at 0x120. Frame 0x1F0.
    .globl rh_hle_thunk
    .type rh_hle_thunk, @function
rh_hle_thunk:
    mflr    r12
    stwu    r1, -0x1F0(r1)
    std     r12, 0x110(r1)
    addi    r12, r1, 0x1F0
    std     r12, 0x108(r1)
    std     r3, 0x60(r1)
    std     r4, 0x68(r1)
    std     r5, 0x70(r1)
    std     r6, 0x78(r1)
    std     r7, 0x80(r1)
    std     r8, 0x88(r1)
    std     r9, 0x90(r1)
    std     r10, 0x98(r1)
    stfd    f1, 0xA0(r1)
    stfd    f2, 0xA8(r1)
    stfd    f3, 0xB0(r1)
    stfd    f4, 0xB8(r1)
    stfd    f5, 0xC0(r1)
    stfd    f6, 0xC8(r1)
    stfd    f7, 0xD0(r1)
    stfd    f8, 0xD8(r1)
    stfd    f9, 0xE0(r1)
    stfd    f10, 0xE8(r1)
    stfd    f11, 0xF0(r1)
    stfd    f12, 0xF8(r1)
    stfd    f13, 0x100(r1)
    mfcr    r12
    stw     r12, 0x118(r1)
    li      r12, 0x120
    stvx    v20, r1, r12
    li      r12, 0x130
    stvx    v21, r1, r12
    li      r12, 0x140
    stvx    v22, r1, r12
    li      r12, 0x150
    stvx    v23, r1, r12
    li      r12, 0x160
    stvx    v24, r1, r12
    li      r12, 0x170
    stvx    v25, r1, r12
    li      r12, 0x180
    stvx    v26, r1, r12
    li      r12, 0x190
    stvx    v27, r1, r12
    li      r12, 0x1A0
    stvx    v28, r1, r12
    li      r12, 0x1B0
    stvx    v29, r1, r12
    li      r12, 0x1C0
    stvx    v30, r1, r12
    li      r12, 0x1D0
    stvx    v31, r1, r12
    clrldi  r3, r0, 32
    addi    r4, r1, 0x60
    bl      rh_hle_entry
    li      r12, 0x120
    lvx     v20, r1, r12
    li      r12, 0x130
    lvx     v21, r1, r12
    li      r12, 0x140
    lvx     v22, r1, r12
    li      r12, 0x150
    lvx     v23, r1, r12
    li      r12, 0x160
    lvx     v24, r1, r12
    li      r12, 0x170
    lvx     v25, r1, r12
    li      r12, 0x180
    lvx     v26, r1, r12
    li      r12, 0x190
    lvx     v27, r1, r12
    li      r12, 0x1A0
    lvx     v28, r1, r12
    li      r12, 0x1B0
    lvx     v29, r1, r12
    li      r12, 0x1C0
    lvx     v30, r1, r12
    li      r12, 0x1D0
    lvx     v31, r1, r12
    lwz     r12, 0x118(r1)
    mtcrf   0xFF, r12
    ld      r3, 0x60(r1)
    ld      r4, 0x68(r1)
    lfd     f1, 0xA0(r1)
    ld      r12, 0x110(r1)
    mtlr    r12
    addi    r1, r1, 0x1F0
    blr
    .size rh_hle_thunk, . - rh_hle_thunk

# ---------------------------------------------------------------------------------------------------------------
# rh_sc_common: a syscall site's trampoline calls here (bctrl) with r11 = the lv2 number, r3-r10 its arguments;
# r0, r12, CTR and the site's LR are saved by the trampoline, which dropped 512 bytes. Save area at 0x60: r3-r11
# [0..8], the site's sp [9]; the guest r2 at 0x50, LR at 0x58, CR at 0xB0, v20-v31 at 0xC0. Frame 0x1C0.
    .globl rh_sc_common
    .type rh_sc_common, @function
rh_sc_common:
    mflr    r0
    stwu    r1, -0x1C0(r1)
    std     r0, 0x58(r1)
    std     r2, 0x50(r1)
    std     r3, 0x60(r1)
    std     r4, 0x68(r1)
    std     r5, 0x70(r1)
    std     r6, 0x78(r1)
    std     r7, 0x80(r1)
    std     r8, 0x88(r1)
    std     r9, 0x90(r1)
    std     r10, 0x98(r1)
    std     r11, 0xA0(r1)
    addi    r12, r1, 0x1C0 + 512
    std     r12, 0xA8(r1)
    mfcr    r12
    stw     r12, 0xB0(r1)
    li      r12, 0xC0
    stvx    v20, r1, r12
    li      r12, 0xD0
    stvx    v21, r1, r12
    li      r12, 0xE0
    stvx    v22, r1, r12
    li      r12, 0xF0
    stvx    v23, r1, r12
    li      r12, 0x100
    stvx    v24, r1, r12
    li      r12, 0x110
    stvx    v25, r1, r12
    li      r12, 0x120
    stvx    v26, r1, r12
    li      r12, 0x130
    stvx    v27, r1, r12
    li      r12, 0x140
    stvx    v28, r1, r12
    li      r12, 0x150
    stvx    v29, r1, r12
    li      r12, 0x160
    stvx    v30, r1, r12
    li      r12, 0x170
    stvx    v31, r1, r12
    addi    r3, r1, 0x60
    bl      rh_sc_entry
    li      r12, 0xC0
    lvx     v20, r1, r12
    li      r12, 0xD0
    lvx     v21, r1, r12
    li      r12, 0xE0
    lvx     v22, r1, r12
    li      r12, 0xF0
    lvx     v23, r1, r12
    li      r12, 0x100
    lvx     v24, r1, r12
    li      r12, 0x110
    lvx     v25, r1, r12
    li      r12, 0x120
    lvx     v26, r1, r12
    li      r12, 0x130
    lvx     v27, r1, r12
    li      r12, 0x140
    lvx     v28, r1, r12
    li      r12, 0x150
    lvx     v29, r1, r12
    li      r12, 0x160
    lvx     v30, r1, r12
    li      r12, 0x170
    lvx     v31, r1, r12
    lwz     r12, 0xB0(r1)
    mtcrf   0xFF, r12
    ld      r3, 0x60(r1)
    ld      r4, 0x68(r1)
    ld      r5, 0x70(r1)
    ld      r6, 0x78(r1)
    ld      r7, 0x80(r1)
    ld      r8, 0x88(r1)
    ld      r9, 0x90(r1)
    ld      r10, 0x98(r1)
    ld      r11, 0xA0(r1)
    ld      r2, 0x50(r1)
    ld      r0, 0x58(r1)
    mtlr    r0
    addi    r1, r1, 0x1C0
    blr
    .size rh_sc_common, . - rh_sc_common

# ---------------------------------------------------------------------------------------------------------------
# void rh_enter(uint64_t code, uint64_t toc, uint64_t sp, const uint64_t* args, uint64_t* out)
# Called from host C (32-bit values in their slots' low words). Builds the guest's 144-byte caller frame on the
# guest stack (sp != 0) or below this frame, keeps the host sp at 128 in it, calls code with r2 = toc, r3-r10 and
# r12 = args[0..8], and stores r3 and f1 into out[0..1]. The guest keeps r14-r31 and f14-f31 (ELFv1).
    .globl rh_enter
    .type rh_enter, @function
rh_enter:
    mflr    r0
    stwu    r1, -0x80(r1)
    std     r0, 0x70(r1)
    std     r2, 0x68(r1)
    stw     r7, 0x60(r1)
    mr      r11, r1
    clrldi  r5, r5, 32
    cmpdi   r5, 0
    beq     1f
    clrrdi  r12, r5, 4
    addi    r12, r12, -144
    b       2f
1:  addi    r12, r1, -144
2:  std     r11, 0(r12)
    std     r11, 128(r12)
    mr      r1, r12
    clrldi  r3, r3, 32
    mtctr   r3
    clrldi  r2, r4, 32
    clrldi  r12, r6, 32
    ld      r3, 0(r12)
    ld      r4, 8(r12)
    ld      r5, 16(r12)
    ld      r6, 24(r12)
    ld      r7, 32(r12)
    ld      r8, 40(r12)
    ld      r9, 48(r12)
    ld      r10, 56(r12)
    ld      r12, 64(r12)
    bctrl
    ld      r1, 128(r1)
    ld      r2, 0x68(r1)
    lwz     r7, 0x60(r1)
    std     r3, 0(r7)
    stfd    f1, 8(r7)
    ld      r0, 0x70(r1)
    mtlr    r0
    addi    r1, r1, 0x80
    blr
    .size rh_enter, . - rh_enter

# The pool the game's code is copied into: an image section xsdk marks executable (xsdk_jit_pool).
# journey360 (round 8): 9 MB. forever360's 8 MB held Katamari; Journey needs 0x882000 (the EBOOT's 6.6 MB of code,
# elfUAGold and HotLoadUAGold, the trampolines, 64 KB of alignment), and the first console boot exited with
# "[rehost] .jit pool 0x800000 bytes, need 0x882000". The image is committed memory: the second boot ran out of it
# at the title, so no more than the game's code needs (the test host prints the need at start).
    .section .jit, "awx", @nobits
    .balign 0x10000
    .skip 0x900000
