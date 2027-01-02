#include "test/asm/mac.inc"
.globl	_start
_start:
	.test	"TEST with a SIB memory operand before Jcc"
	// With REX.B set, the SIB escape in ModR/M looks like %r12.
	// Both outcomes must depend on memory, even on a compiled path.
	lea	words(%rip),%r13
	mov	$2048,%r12d
	mov	$64,%ecx
1:	xor	%ebx,%ebx
	test	%r12,(%r13,%rbx)
	jnz	2f
	add	$8,%rbx
	test	%r12,(%r13,%rbx)
	jz	2f
	dec	%ecx
	jnz	1b
	.exit
	// Kill flags on the failure path so the JIT can fuse TEST and Jcc.
2:	xor	%eax,%eax
	int3

.data
words:	.quad	0,2048
