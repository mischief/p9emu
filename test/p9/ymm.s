// SPDX-License-Identifier: ISC
// 6a has no AVX mnemonics, so the instructions are bytes.

// VPCMPEQB Y0, Y0, Y0: all bits of ymm0 set.
TEXT ymmset(SB), $0
	BYTE $0xC5; BYTE $0xFD; BYTE $0x74; BYTE $0xC0
	RET

// VZEROALL
TEXT ymmclear(SB), $0
	BYTE $0xC5; BYTE $0xFC; BYTE $0x77
	RET

// VMOVDQU Y0, (AX)
TEXT ymmstore(SB), $0
	MOVQ BP, AX
	BYTE $0xC5; BYTE $0xFE; BYTE $0x7F; BYTE $0x00
	RET
