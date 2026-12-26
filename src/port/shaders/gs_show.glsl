// O acabamento do quadro exibido, comum a gs_display.comp e gs_movie.comp: brilho e contador de FPS (port_video.h).

// 3x5, uma linha a cada 3 bits: 0 a 9, F, P, S.
const uint kGlyphs[13] = uint[](075557u, 026227u, 071747u, 071717u, 055711u, 074717u, 074757u, 071111u, 075757u, 075717u, 074744u, 075744u, 074717u);

bool FpsInk(ivec2 at, uint fps)  // at: em pontos da letra, a partir do canto do texto "60 FPS"
{
    if (at.x < 0 || at.y < 0 || at.y > 4 || at.x > 27 || at.x % 4 == 3) return false;
    int cell = at.x / 4;
    uint g;
    if (cell == 0) { if (fps < 100u) return false; g = (fps / 100u) % 10u; }
    else if (cell == 1) { if (fps < 10u) return false; g = (fps / 10u) % 10u; }
    else if (cell == 2) g = fps % 10u;
    else if (cell == 3) return false;
    else g = uint(cell) + 6u;
    return ((kGlyphs[g] >> uint(14 - at.y * 3 - at.x % 4)) & 1u) != 0u;
}

// power: expoente do brilho (1, ou 0: como veio). fps: 0 sem contador. aspect: a proporção em que o quadro aparece na tela.
uint Show(uint rgba, uvec2 p, uvec2 size, float power, uint fps, float aspect)
{
    if (power != 0.0 && power != 1.0) rgba = packUnorm4x8(vec4(pow(unpackUnorm4x8(rgba).rgb, vec3(power)), 1.0));
    if (fps != 0u) {
        float tall = max(float(size.y) / 200.0, 1.0);
        vec2 unit = vec2(tall * float(size.x) / float(size.y) / aspect, tall);
        ivec2 at = ivec2(floor((vec2(p) + 0.5) / unit)) - ivec2(fps < 100u ? 0 : 4, 4);
        if (FpsInk(at, fps)) return 0xFF40E0FFu;
        for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) if (FpsInk(at + ivec2(x, y), fps)) return 0xFF000000u;
    }
    return rgba;
}
