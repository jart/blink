#include "test/asm/mac.inc"
//	tests elf loading when segments share a host page
//	make -j8 o//blink o//test/asm/overlap.com
//	o//test/asm/overlap.com
//
//	this program is linked by test/asm/overlap.lds which puts the RX
//	.text, a tiny R .rodata, and RW .data in the same 16kb page. when
//	the host page is bigger than 4096 bytes, blink must merge all
//	three protections, otherwise .text stops being executable.

	.globl	_start
_start:

	.test	"overlapping program headers"
	mov	ro(%rip),%eax
	cmp	$0x1234,%eax
	.e
	movl	$42,rw(%rip)
	cmpl	$42,rw(%rip)
	.e
	incl	bss(%rip)
	cmpl	$1,bss(%rip)
	.e
	call	func
	cmp	$7,%eax
	.e
	.exit

func:	mov	$7,%eax
	ret

	.section .rodata,"a",@progbits
	.balign	4
ro:	.long	0x1234

	.data
	.balign	4
rw:	.long	0

	.bss
	.balign	4
bss:	.zero	4
