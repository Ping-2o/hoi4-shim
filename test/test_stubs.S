// x86_64 stubs with a fixed 8-byte, position-independent prologue:
//   pushq %rbp           55
//   movq  %rsp, %rbp     48 89 e5
//   subq  $16, %rsp      48 83 ec 10
// The shim overwrites the first 5 bytes with a JMP; the trampoline relocates
// all 8 bytes.  Each stub then calls a C fake body.

.text

.macro STUB name, body
    .globl _\name
    .p2align 4
_\name:
    pushq %rbp
    movq  %rsp, %rbp
    subq  $16, %rsp
    callq _\body
    leave
    retq
.endm

STUB test_inflate_init2, fake_inflate_init2
STUB test_inflate,       fake_inflate
STUB test_inflate_end,   fake_inflate_end
STUB test_deflate_init2, fake_deflate_init2
STUB test_deflate,       fake_deflate
STUB test_deflate_end,   fake_deflate_end
STUB test_crc32,         fake_crc32
STUB test_adler32,       fake_adler32
STUB test_deflate_reset_keep, fake_deflate_reset_keep
STUB test_inflate_reset, fake_inflate_reset

// Render-hook target: same 8-byte prologue, a sentinel body past it.
.globl _test_render_stub
.p2align 4
_test_render_stub:
    pushq %rbp
    movq  %rsp, %rbp
    subq  $16, %rsp
    movl  $0x1234, %eax
    leave
    retq
