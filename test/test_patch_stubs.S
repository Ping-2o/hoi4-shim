// x86_64 stub carrying the same sequence as the HOI4 1.17 state-release site:
//   movl $1, %eax          b8 01 00 00 00
//   xchg %eax, 0x48(%rbx)   87 43 48
// _test_xchg_seq marks the mov, so the test can verify and patch exactly the
// 8-byte window the production sites use.  The trailing reload makes the stub
// return the value left in memory (not the xchg's discarded old value), so the
// test can compare behaviour before and after the patch.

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
