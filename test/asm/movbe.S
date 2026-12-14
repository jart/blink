#include "test/asm/mac.inc"
.globl	_start
_start:	mov	$10,%r15
"test jit too":

//	move data after swapping bytes
//	make -j8 o//blink o//test/asm/movbe.elf
//	o//blink/blinkenlights o//test/asm/movbe.elf

	mov	$1,%eax			# basic features
	cpuid
	bt	$22,%ecx		# movbe
	jnc	"test not possible"

	.test	"movbe load 64"
	movabs	$0x0123456789abcdef,%rax
	mov	%rax,-8(%rsp)
	movbe	-8(%rsp),%rbx
	movabs	$0xefcdab8967452301,%rcx
	cmp	%rcx,%rbx
	.e

	.test	"movbe load 32 zero extends"
	movabs	$0xffffffffffffffff,%rbx
	movl	$0x01234567,-8(%rsp)
	movbe	-8(%rsp),%ebx
	movabs	$0x0000000067452301,%rcx
	cmp	%rcx,%rbx
	.e

	.test	"movbe load 16 preserves upper bits"
	movabs	$0xffffffffffffffff,%rbx
	movw	$0x1234,-8(%rsp)
	movbe	-8(%rsp),%bx
	movabs	$0xffffffffffff3412,%rcx
	cmp	%rcx,%rbx
	.e

	.test	"movbe load r10"
	movl	$0x01234567,-8(%rsp)
	movbe	-8(%rsp),%r10d
	cmp	$0x67452301,%r10
	.e

	.test	"movbe store 64"
	movabs	$0x0123456789abcdef,%rax
	movbe	%rax,-8(%rsp)
	movabs	$0xefcdab8967452301,%rcx
	cmp	%rcx,-8(%rsp)
	.e
	movabs	$0x0123456789abcdef,%rcx
	cmp	%rcx,%rax		# unchanged
	.e

	.test	"movbe store 32"
	movq	$-1,-8(%rsp)
	mov	$0x01234567,%eax
	movbe	%eax,-8(%rsp)
	movabs	$0xffffffff67452301,%rcx
	cmp	%rcx,-8(%rsp)
	.e

	.test	"movbe store 16"
	movq	$-1,-8(%rsp)
	mov	$0x1234,%eax
	movbe	%ax,-8(%rsp)
	movabs	$0xffffffffffff3412,%rcx
	cmp	%rcx,-8(%rsp)
	.e

	.test	"movbe store r9"
	movq	$0,-8(%rsp)
	mov	$0x01234567,%r9d
	movbe	%r9d,-8(%rsp)
	cmpl	$0x67452301,-8(%rsp)
	.e

	dec	%r15
	jnz	"test jit too"
"test succeeded":
	.exit
"test not possible":
	.exit
