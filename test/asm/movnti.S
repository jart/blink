#include "test/asm/mac.inc"
.globl	_start
_start:	mov	$10,%r15
"test jit too":

//	non-temporal general register store
//	make -j8 o//blink o//test/asm/movnti.elf
//	o//blink/blinkenlights o//test/asm/movnti.elf

	.test	"movnti 64-bit"
	movq	$-1,(%rsp)
	mov	$0x1122334455667788,%rax
	pxor	%xmm0,%xmm0
	movnti	%rax,(%rsp)
	mov	(%rsp),%rcx
	cmp	%rax,%rcx
	.e

	.test	"movnti 32-bit"
	movq	$-1,(%rsp)
	mov	$0x99aabbcc,%edx
	movnti	%edx,(%rsp)
	cmpl	$0x99aabbcc,(%rsp)
	.e
	cmpl	$-1,4(%rsp)
	.e

	dec	%r15
	jnz	"test jit too"
"test succeeded":
	.exit
