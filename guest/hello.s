# A guest for minikvm, in 16-bit real mode.
#
# Prints a greeting, then echoes everything it reads from the console back
# in upper case until the input ends, and halts. Every IN and OUT below
# leaves the guest and is handled by minikvm.

	.code16
	.set	CONSOLE, 0xe9

	.globl	_start
_start:
	xor	%ax, %ax
	mov	%ax, %ds
	mov	%ax, %ss
	mov	$0x8000, %sp

	mov	$hello, %si
	call	puts

echo:
	in	$CONSOLE, %al
	test	%al, %al		# 0 means end of input
	jz	done
	cmp	$'a', %al
	jb	1f
	cmp	$'z', %al
	ja	1f
	sub	$('a' - 'A'), %al
1:	out	%al, $CONSOLE
	jmp	echo

done:
	mov	$bye, %si
	call	puts
	hlt

# Write the NUL terminated string at %si to the console.
puts:
	lodsb
	test	%al, %al
	jz	1f
	out	%al, $CONSOLE
	jmp	puts
1:	ret

hello:	.asciz	"Hello from the guest! Type something, Ctrl-D to stop.\n"
bye:	.asciz	"Bye.\n"
