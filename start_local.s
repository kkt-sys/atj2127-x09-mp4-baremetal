	.section .text._start, "ax", @progbits
	.set	nomips16
	.set	noreorder
	.set	nomacro
	.set	mips32r2
	.p2align 2
	.globl	_start
	.ent	_start
	.type	_start, @function
_start:
	lui	$v0, %hi(entry_main)
	addiu	$v0, $v0, %lo(entry_main)
	jr	$v0
	nop
	.end	_start
	.size	_start, .-_start
