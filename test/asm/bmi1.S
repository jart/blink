#include "test/asm/mac.inc"
.globl	_start
_start:	mov	$10,%r15
"test jit too":

//	bit manipulation instruction set 1
//	make -j8 o//blink o//test/asm/bmi1.elf
//	o//blink/blinkenlights o//test/asm/bmi1.elf

	mov	$7,%eax			# extended features
	xor	%ecx,%ecx
	cpuid
	bt	$3,%ebx			# bmi1
	jnc	"test not possible"

	.test	"andn 32"
	mov	$-1,%rax
	mov	$0xf0f0f0f0,%ebx
	mov	$0xffff0000,%ecx
	stc
	andn	%ecx,%ebx,%eax		# eax = ~ebx & ecx
	.nc
	.nz
	.ns
	.no
	mov	$0x0f0f0000,%edx
	cmp	%rdx,%rax		# zero extended
	.e

	.test	"andn 64 sign"
	xor	%ebx,%ebx
	movabs	$0x8000000000000000,%rcx
	andn	%rcx,%rbx,%rax
	.s
	.nz
	cmp	%rcx,%rax
	.e

	.test	"andn zero"
	mov	$-1,%rbx
	mov	$123,%rcx
	andn	%rcx,%rbx,%rax
	.z
	.ns

	.test	"blsr"
	mov	$-1,%rax
	mov	$0b1100,%ecx
	stc
	blsr	%ecx,%eax
	.nc
	.nz
	cmp	$0b1000,%rax
	.e

	.test	"blsr zero"
	xor	%ecx,%ecx
	blsr	%ecx,%eax
	.c
	.z
	cmp	$0,%rax
	.e

	.test	"blsmsk"
	mov	$0b1100,%ecx
	blsmsk	%ecx,%eax
	.nc
	.nz
	cmp	$0b0111,%rax
	.e

	.test	"blsmsk zero"
	xor	%ecx,%ecx
	blsmsk	%ecx,%eax
	.c
	.nz
	.s
	mov	$0xffffffff,%edx
	cmp	%rdx,%rax
	.e

	.test	"blsi"
	mov	$0b1100,%ecx
	blsi	%ecx,%eax
	.c
	.nz
	cmp	$0b0100,%rax
	.e

	.test	"blsi zero"
	xor	%ecx,%ecx
	stc
	blsi	%ecx,%eax
	.nc
	.z

	.test	"blsi 64 memory"
	movabs	$0x8000000000000000,%rcx
	mov	%rcx,-8(%rsp)
	blsi	-8(%rsp),%r9
	.c
	.s
	cmp	%rcx,%r9
	.e

	.test	"bextr"
	mov	$-1,%rax
	mov	$0x0804,%ebx		# start=4 len=8
	mov	$0x12345678,%ecx
	stc
	bextr	%ebx,%ecx,%eax
	.nc
	.nz
	cmp	$0x67,%rax
	.e

	.test	"bextr start past end"
	mov	$0x0820,%ebx		# start=32 len=8
	bextr	%ebx,%ecx,%eax
	.z
	cmp	$0,%rax
	.e

	.test	"bextr zero length"
	mov	$0x0004,%ebx
	bextr	%ebx,%ecx,%eax
	.z

	.test	"bextr 64"
	movabs	$0xfedcba9876543210,%rcx
	mov	$0x2020,%ebx		# start=32 len=32
	bextr	%rbx,%rcx,%rax
	mov	$0xfedcba98,%edx
	cmp	%rdx,%rax
	.e

	.test	"bextr long length"
	mov	$0xff3c,%ebx		# start=60 len=255
	bextr	%rbx,%rcx,%rax
	cmp	$0xf,%rax
	.e

	.test	"tzcnt"
	mov	$8,%ecx
	stc
	tzcnt	%ecx,%eax
	.nc
	.nz
	cmp	$3,%eax
	.e

	.test	"tzcnt zero"
	xor	%ecx,%ecx
	tzcnt	%ecx,%eax
	.c
	.nz
	cmp	$32,%eax
	.e

	.test	"tzcnt one"
	mov	$1,%rcx
	tzcnt	%rcx,%rax
	.nc
	.z

	mov	$0x80000001,%eax	# extended features
	cpuid
	bt	$5,%ecx			# lzcnt
	jnc	"test not possible"

	.test	"lzcnt 32"
	mov	$1,%ecx
	lzcnt	%ecx,%eax
	.nc
	.nz
	cmp	$31,%eax
	.e

	.test	"lzcnt top bit"
	mov	$0x80000000,%ecx
	lzcnt	%ecx,%eax
	.z
	cmp	$0,%eax
	.e

	.test	"lzcnt zero"
	xor	%ecx,%ecx
	lzcnt	%ecx,%eax
	.c
	cmp	$32,%eax
	.e

	.test	"lzcnt 64"
	mov	$0x10000,%rcx
	lzcnt	%rcx,%rax
	cmp	$47,%rax
	.e

	.test	"lzcnt 16 preserves upper bits"
	mov	$-1,%rax
	mov	$1,%cx
	lzcnt	%cx,%ax
	mov	$0xffffffffffff000f,%rdx
	cmp	%rdx,%rax
	.e

	dec	%r15
	jnz	"test jit too"
"test succeeded":
	.exit
"test not possible":
	.exit
