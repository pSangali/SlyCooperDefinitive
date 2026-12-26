// SlyCooperDefinitive — formato dos dados que a CPU monta para os shaders do GS (arena).
// Válido em GLSL e em C++ (gs_vulkan.cpp inclui com `using uint = uint32_t;`): uma só definição.

// Parâmetros de desenho (um por estado distinto num lote), kParamWords palavras. Compactos: cada amostra os lê muitas
// vezes. Um campo é palavra << 16 | deslocamento << 8 | bits.
const uint kFlags = 0x000011u;
const uint kAtst = 0x001103u;
const uint kAfail = 0x001402u;
const uint kZtst = 0x001602u;
const uint kAlphaA = 0x001802u;
const uint kAlphaB = 0x001A02u;
const uint kAlphaC = 0x001C02u;
const uint kAlphaD = 0x001E02u;
const uint kFbmsk = 0x010020u;
const uint kColorAt = 0x02001Au;  // kFbp, kFbw e kFpsm juntos
const uint kFbp = 0x02000Eu;
const uint kFbw = 0x020E06u;
const uint kFpsm = 0x021406u;
const uint kDepthAt = 0x03001Au;  // kZbp, kZbw e kZpsm juntos
const uint kZbp = 0x03000Eu;
const uint kZbw = 0x030E06u;
const uint kZpsm = 0x031406u;
const uint kAref = 0x040008u;
const uint kAlphaFix = 0x040808u;
const uint kTfx = 0x041002u;
const uint kWms = 0x041202u;
const uint kWmt = 0x041402u;
const uint kCsa = 0x041605u;
const uint kFogR = 0x050008u;
const uint kFogG = 0x050808u;
const uint kFogB = 0x051008u;
const uint kGlyph = 0x051801u;  // letra, número ou ícone da interface: ampliação suave (SampleGlyph)
const uint kLineAa = 0x051901u;  // AA1 com mistura e sem textura: a linha (contorno dos personagens) tem borda suave
const uint kTexa0 = 0x060008u;
const uint kTexaAem = 0x060801u;
const uint kTexa1 = 0x060908u;
const uint kHdTexture = 0x070020u;  // 0, ou a textura HD (índice + 1) | repete em U << 16 | repete em V << 17 | alfa até 128 << 18 | logo ou ícone << 19
const uint kTbp = 0x08000Eu;
const uint kTbw = 0x080E06u;
const uint kTpsm = 0x081406u;
const uint kClutSlot = 0x090018u;
const uint kTw = 0x091804u;  // log2
const uint kTh = 0x091C04u;  // log2
const uint kMinU = 0x0A0010u;
const uint kMaxU = 0x0A1010u;
const uint kMinV = 0x0B0010u;
const uint kMaxV = 0x0B1010u;
const uint kParamWords = 12u;  // múltiplo de 4: os blocos começam alinhados no arena

const uint kFlagTme = 1u, kFlagFge = 2u, kFlagAbe = 4u, kFlagFst = 8u, kFlagIip = 16u, kFlagZmsk = 32u;
const uint kFlagAte = 64u, kFlagDate = 128u, kFlagDatm = 256u, kFlagZte = 512u, kFlagFba = 1024u;
const uint kFlagColclamp = 2048u, kFlagPabe = 4096u, kFlagBilinear = 8192u, kFlagTcc = 16384u;
const uint kFlagRendered = 65536u;  // a textura é uma área desenhada pelo GS (tela, sombra), não um envio
const uint kFlagFeedback = 32768u;  // textura lida do instantâneo (binding 3), não da VRAM viva

// Primitiva: tipo (0 ponto, 6 sprite, outros triângulo), parâmetro, e 3 vértices de kVertexWords:
// x y z(uint) rgba(4 bytes) | s t q f, com u v no lugar de s t quando a coordenada é UV (kFlagFst). Floats, menos z e rgba.
// Caixa em pixels (x | y << 16, inclusiva, já cortada pelo scissor): fora dela nada é desenhado.
const uint kTile = 8u;  // lado do ladrilho (o local_size de gs_draw.comp)
// Uma linha vem de duas formas: os pontos do PS2, para a amostra exata, e a linha, para as outras (kPrimLine).
const uint kPrimLine = 1u, kPrimLinePoint = 7u;
const uint kPrimBoxMin = 2u, kPrimBoxMax = 3u;
const uint kPrimType = 0u, kPrimParam = 1u, kPrimVertex = 4u, kVertexWords = 8u;
const uint kPrimWords = 28u;
