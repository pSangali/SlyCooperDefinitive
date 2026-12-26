# SlyCooperDefinitive — globais que o jogo trata como um bloco contíguo.
#
# No PS2 o linker põe estas variáveis em sequência, e o código as usa como um bloco só. No PC só
# uma mesma seção garante a ordem e a ausência de lacunas; os rótulos têm os nomes e tamanhos das
# definições do decomp (tools/port/patches.py troca as definições por declarações extern).
#
# display.cpp: o DisplayDoubleBuffer de src/sdk/graph.c (0x230 bytes) que FillDisplayDoubleBuffer
# preenche a partir de g_displayRegisters; pause_menu.cpp e render_frame.cpp leem partes dele.
	.section .data$sly_display,"dw"
	.balign 16
	.globl _g_displayRegisters
_g_displayRegisters:          # DisplayRegs[2], 0x28 cada
	.fill 0x50,1,0
	.globl _g_drawRegistersTag0
_g_drawRegistersTag0:         # 0x050
	.fill 0x10,1,0
	.globl _g_drawRegisters0
_g_drawRegisters0:            # 0x060
	.fill 0x10,1,0
	.globl _g_drawRegisters0Zbuf
_g_drawRegisters0Zbuf:        # 0x070
	.fill 0xD0,1,0
	.globl _g_drawRegistersTag1
_g_drawRegistersTag1:         # 0x140
	.fill 0x10,1,0
	.globl _g_drawRegisters1
_g_drawRegisters1:            # 0x150
	.fill 0x10,1,0
	.globl _g_drawRegisters1Zbuf
_g_drawRegisters1Zbuf:        # 0x160 .. 0x230
	.fill 0xD0,1,0

# game_progress.cpp: g_sprintSpeedUpCounter é lido como Counter (8 bytes: ResetCounter,
# ClearTwoWords); a palavra em +4 é g_timerRateExponent (0x002623D8 / 0x002623DC no PS2).
	.section .data$sly_sprint,"dw"
	.balign 8
	.globl _g_sprintSpeedUpCounter
_g_sprintSpeedUpCounter:
	.fill 4,1,0
	.globl _g_timerRateExponent
_g_timerRateExponent:
	.fill 4,1,0

# Região de sobreposição do PS2 (0x2C3B00..0x604700, 0x340C00 bytes): os buffers de pacotes do
# render, os de filme, a captura de luz e os pedidos adiados ficam em posições fixas dentro dela, e
# RunPendingWorldLoad usa a região inteira como buffer de leitura da fase (InitBufferedStream com
# 0x340C00 bytes a partir de g_packetBufferMemory); InitRenderFrames também indexa os pacotes de GS
# e VIF além do tamanho declarado de cada array. Deslocamentos = endereço no PS2 - 0x2C3B00
# (matching/include/names.h). tools/port/prepare_decomp.py (overlay_globals) troca as definições
# por extern.
	.section .bss$sly_overlay,"bw"
	.balign 128
	.globl _g_packetBufferMemory
_g_packetBufferMemory:        # 0x000000
	.space 0x8040
	.globl _g_movieDataRingBuffer
_g_movieDataRingBuffer:       # 0x008040
	.space 0xC000
	.globl _g_movieDecoderWork
_g_movieDecoderWork:          # 0x014040
	.space 0x100000 - 0x14040
	.globl _g_vifPacketMemory
_g_vifPacketMemory:           # 0x100000
	.space 0x166FC0 - 0x100000
	.globl _g_movieVideoRingBuffer
_g_movieVideoRingBuffer:      # 0x166FC0
	.space 0x30000
	.globl _g_moviePictureBuffer
_g_moviePictureBuffer:        # 0x196FC0
	.space 0x2C2FC0 - 0x196FC0
	.globl _g_movieUploadPacket
_g_movieUploadPacket:         # 0x2C2FC0
	.space 0x2DF240 - 0x2C2FC0
	.globl _g_movieDrawPacket
_g_movieDrawPacket:           # 0x2DF240
	.space 0x120
	.globl _g_movieCrcTable
_g_movieCrcTable:             # 0x2DF360
	.space 0x300000 - 0x2DF360
	.globl _g_lightCaptureMemory
_g_lightCaptureMemory:        # 0x300000
	.space 0x20C00
	.globl _g_deferredRequests
_g_deferredRequests:          # 0x320C00
	.space 0x20000
	.globl _g_overlayRegionEnd
_g_overlayRegionEnd:          # 0x340C00
