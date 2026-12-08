#include "test/metal/mac.inc"

//	tests ansi escape sequences printed through bios teletype output
//	e.g. the elks headless console uses these to edit the line

	.section .head,"ax",@progbits
	.code16

.globl	_start
_start:
	ljmpw	$0,$1f
1:	xor	%ax,%ax
	mov	%ax,%ds
	mov	$0xb800,%ax
	mov	%ax,%es
	cld

	.test	"cursor movement and erase in line"
	mov	$0x0200,%ax		// move cursor to row 0 col 0
	xor	%bx,%bx
	xor	%dx,%dx
	int	$0x10
	mov	$msg1,%si
	call	puts
	mov	$0x0300,%ax		// get cursor position
	xor	%bx,%bx
	int	$0x10
	cmp	$0x0003,%dx		// row 0 col 3
	.e
	cmpb	$'A',%es:0
	.e
	cmpb	$'X',%es:2
	.e
	cmpb	$'Y',%es:4
	.e
	cmpb	$' ',%es:6		// 'D' was erased
	.e
	cmpb	$' ',%es:8		// 'E' was erased
	.e

	.test	"cursor position and unknown sequences are swallowed"
	mov	$msg2,%si
	call	puts
	mov	$0x0300,%ax
	xor	%bx,%bx
	int	$0x10
	cmp	$0x0205,%dx		// row 2 col 5
	.e
	cmpb	$'Q',%es:(2*80+3)*2
	.e
	cmpb	$'Z',%es:(2*80+4)*2
	.e

"test succeeded":
	.exit

puts:	lodsb
	test	%al,%al
	jz	9f
	mov	$0x0e,%ah
	mov	$0x0007,%bx
	int	$0x10
	jmp	puts
9:	ret

msg1:	.asciz	"ABCDE\033[4DXY\033[0K"
msg2:	.asciz	"\033[3;4H\033[1;31mQ\033[?25l\033cZ"
