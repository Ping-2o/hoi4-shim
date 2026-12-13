// Byte-for-byte copies of the 1.17 prologues the peace layer relocates.
// Only the first `copy_len` bytes are used (the 5-byte jump overwrites the
// first five); these stubs are never executed.

.text

.globl _test_peace_vfunc5_seq
.p2align 4
_test_peace_vfunc5_seq:
    .byte 0x55,0x48,0x89,0xe5,0x41,0x57
    retq

.globl _test_peace_begin_seq
.p2align 4
_test_peace_begin_seq:
    .byte 0x55,0x48,0x89,0xe5,0x48,0x83,0xec,0x10
    retq

.globl _test_peace_end_seq
.p2align 4
_test_peace_end_seq:
    .byte 0x55,0x48,0x89,0xe5,0x53
    retq
