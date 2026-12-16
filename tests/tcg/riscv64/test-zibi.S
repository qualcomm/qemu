	.option norvc

	.text
	.globl _start
_start:
	li t0, 7
	.word 0x0072a463
	j fail
	.word 0x0062a463
	j 1f
	j fail
1:
	.word 0x0062b463
	j fail
	.word 0x0072b463
	j 2f
	j fail
2:
	li a0, 0
	j exit
fail:
	li a0, 1
exit:
	li a7, 93
	ecall
