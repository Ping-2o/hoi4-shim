// x86_64 stub carrying the same sequence as the HOI4 1.17 state-release site:
//   movl $1, %eax          b8 01 00 00 00
//   xchg %eax, 0x48(%rbx)   87 43 48
// _test_xchg_seq marks the mov, so the test can verify and patch exactly the
// 8-byte window the production sites use.  The trailing reload makes the stub
// return the value left in memory (not the xchg's discarded old value), so the
// test can compare behaviour before and after the patch.
//
// _test_worker_inc_seq / _test_worker_dec_seq are byte-for-byte copies of the
// two worker-loop windows from the 1.17 binary.  They are data for the
// multi-byte patch test and are never executed.

.text

.globl _test_xchg_store
.p2align 4
_test_xchg_store:
    pushq %rbx
    movq  %rdi, %rbx
.globl _test_xchg_seq
_test_xchg_seq:
    movl  $1, %eax
    xchg  %eax, 0x48(%rbx)
    movl  0x48(%rbx), %eax
    popq  %rbx
    retq

.globl _test_worker_inc_seq
.p2align 4
_test_worker_inc_seq:
    .byte 0x48,0x85,0xdb,0x74,0x38,0xf0,0xff,0x43,0x08
    retq

.globl _test_worker_dec_seq
.p2align 4
_test_worker_dec_seq:
    .byte 0xf0,0xff,0x4f,0x08,0x75,0x07,0x48,0x8b,0x07,0xff,0x50,0x08,0x90
    retq
