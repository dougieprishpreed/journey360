# forever360 re-host thunks for the ppc64 BE Linux test host (ELFv1, the PS3's own ABI). rehost.h has the contracts.
# The executable is linked below 2 GB (console/CMakeLists.txt), so lis/addi reach every symbol here.

    .machine power5
    .abiversion 1
    .text

# ---------------------------------------------------------------------------------------------------------------
# rh_hle_thunk: a patched import stub jumps here (bctr) with r0 = NID, LR = the caller's return address, the guest
# TOC already saved at 40(r1) as the real stub did, arguments in r3-r10 and f1-f13. Saves them, calls
# rh_hle_entry(nid, save) on this stack, returns r3, r4 and f1 from the save area.
# Frame: 112 linkage, then the save area rh_hle_entry reads (rehost.h): 8 GPRs at 112, 13 FPRs at 176, the
# caller's stack pointer at 280 (save[21]) and LR at 288 (save[22]); 304 in all.
    .globl rh_hle_thunk
    .type rh_hle_thunk, @function
rh_hle_thunk:
    mflr    %r12
    std     %r12, 16(%r1)
    stdu    %r1, -304(%r1)
    std     %r12, 288(%r1)
    addi    %r12, %r1, 304
    std     %r12, 280(%r1)
    std     %r3, 112(%r1)
    std     %r4, 120(%r1)
    std     %r5, 128(%r1)
    std     %r6, 136(%r1)
    std     %r7, 144(%r1)
    std     %r8, 152(%r1)
    std     %r9, 160(%r1)
    std     %r10, 168(%r1)
    stfd    %f1, 176(%r1)
    stfd    %f2, 184(%r1)
    stfd    %f3, 192(%r1)
    stfd    %f4, 200(%r1)
    stfd    %f5, 208(%r1)
    stfd    %f6, 216(%r1)
    stfd    %f7, 224(%r1)
    stfd    %f8, 232(%r1)
    stfd    %f9, 240(%r1)
    stfd    %f10, 248(%r1)
    stfd    %f11, 256(%r1)
    stfd    %f12, 264(%r1)
    stfd    %f13, 272(%r1)
    clrldi  %r3, %r0, 32
    addi    %r4, %r1, 112
    lis     %r11, rh_hle_entry@ha
    addi    %r11, %r11, rh_hle_entry@l
    ld      %r12, 0(%r11)
    ld      %r2, 8(%r11)
    mtctr   %r12
    bctrl
    ld      %r3, 112(%r1)
    ld      %r4, 120(%r1)
    lfd     %f1, 176(%r1)
    addi    %r1, %r1, 304
    ld      %r12, 16(%r1)
    mtlr    %r12
    blr
    .size rh_hle_thunk, . - rh_hle_thunk

# ---------------------------------------------------------------------------------------------------------------
# rh_sc_common: a syscall site's trampoline calls here (bctrl) with r11 = the lv2 call number and its arguments in
# r3-r10; r0, r12, CTR and the site's LR are already saved by the trampoline. Calls rh_sc_entry(save) and returns
# with r3 = the result and r4-r11 as they were.
    .globl rh_sc_common
    .type rh_sc_common, @function
rh_sc_common:
    mflr    %r0
    std     %r0, 16(%r1)
    stdu    %r1, -208(%r1)
    std     %r2, 192(%r1)            # the guest's TOC: code after `sc` keeps using r2 (no reload as after a stub)
    addi    %r12, %r1, 208 + 512     # the site's stack pointer (the trampoline dropped 512): save[9]
    std     %r12, 184(%r1)
    std     %r3, 112(%r1)
    std     %r4, 120(%r1)
    std     %r5, 128(%r1)
    std     %r6, 136(%r1)
    std     %r7, 144(%r1)
    std     %r8, 152(%r1)
    std     %r9, 160(%r1)
    std     %r10, 168(%r1)
    std     %r11, 176(%r1)
    addi    %r3, %r1, 112
    lis     %r11, rh_sc_entry@ha
    addi    %r11, %r11, rh_sc_entry@l
    ld      %r12, 0(%r11)
    ld      %r2, 8(%r11)
    mtctr   %r12
    bctrl
    ld      %r3, 112(%r1)
    ld      %r4, 120(%r1)
    ld      %r5, 128(%r1)
    ld      %r6, 136(%r1)
    ld      %r7, 144(%r1)
    ld      %r8, 152(%r1)
    ld      %r9, 160(%r1)
    ld      %r10, 168(%r1)
    ld      %r11, 176(%r1)
    ld      %r2, 192(%r1)
    addi    %r1, %r1, 208
    ld      %r0, 16(%r1)
    mtlr    %r0
    blr
    .size rh_sc_common, . - rh_sc_common

# ---------------------------------------------------------------------------------------------------------------
# void rh_enter(uint64_t code, uint64_t toc, uint64_t sp, const uint64_t* args, uint64_t* out)
# Host -> guest. Builds a 144-byte caller frame for the guest (linkage + parameter save area) on the guest stack
# (sp != 0) or below this frame, keeps the host stack pointer in it at 128, calls code with r2 = toc and
# r3-r10 = args, and on return stores r3 and f1 into out[0..1]. The guest preserves the non-volatiles (same ABI).
    .section ".opd", "aw"
    .align 3
    .globl rh_enter
rh_enter:
    .quad .rh_enter, .TOC.@tocbase, 0
    .previous
    .type .rh_enter, @function
.rh_enter:
    mflr    %r0
    std     %r0, 16(%r1)
    stdu    %r1, -160(%r1)
    std     %r2, 112(%r1)
    std     %r7, 120(%r1)
    mr      %r11, %r1
    cmpdi   %r5, 0
    beq     1f
    clrrdi  %r12, %r5, 4
    addi    %r12, %r12, -144
    b       2f
1:  addi    %r12, %r1, -144
2:  std     %r11, 0(%r12)
    std     %r11, 128(%r12)
    mr      %r1, %r12
    mtctr   %r3
    mr      %r2, %r4
    mr      %r12, %r6
    ld      %r3, 0(%r12)
    ld      %r4, 8(%r12)
    ld      %r5, 16(%r12)
    ld      %r6, 24(%r12)
    ld      %r7, 32(%r12)
    ld      %r8, 40(%r12)
    ld      %r9, 48(%r12)
    ld      %r10, 56(%r12)
    ld      %r12, 64(%r12)
    bctrl
    ld      %r1, 128(%r1)
    ld      %r2, 112(%r1)
    ld      %r7, 120(%r1)
    std     %r3, 0(%r7)
    stfd    %f1, 8(%r7)
    addi    %r1, %r1, 160
    ld      %r0, 16(%r1)
    mtlr    %r0
    blr
    .size .rh_enter, . - .rh_enter

    .section .note.GNU-stack, "", @progbits
