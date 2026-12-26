// Ajusta os filtros de src/port/movie_enhance.cpp: train_movie_filter <pares.raw> <saida.bin> [avaliar.raw]
// Cada par: brilho 640x480 do disco e 1920x1440 da versão ampliada pelo Real-ESRGAN. Os pares são do disco de quem treina e não
// ficam no projeto; a tabela só tem pesos. Compilar em 64 bits, com src/port/movie_enhance.cpp.
#include "port_movie_enhance.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <thread>
constexpr int W = 640, H = 480, N = kEnhanceSide * kEnhanceSide, T = 4;
struct Acc { std::vector<double> a = std::vector<double>(size_t(kEnhanceClasses) * N * N), b = std::vector<double>(size_t(kEnhanceClasses) * N * 9); std::vector<double> n = std::vector<double>(kEnhanceClasses); };
int main(int argc, char** argv)
{
    std::vector<uint8_t> low(W * H), high(W * H * 9), out(W * H * 9), cls(W * H);
    EnhancePlane p;
    std::vector<Acc> acc(T);
    FILE* f = std::fopen(argv[1], "rb");
    int pairs = 0;
    for (; std::fread(low.data(), 1, low.size(), f) == low.size() && std::fread(high.data(), 1, high.size(), f) == high.size(); pairs++) {
        p.Set(low.data(), W, H);
        EnhanceClassify(p, 0, H, cls.data());
        std::vector<std::thread> t;
        for (int k = 0; k < T; k++) t.emplace_back([&, k] {
            Acc& c = acc[k];
            for (int y = 62 + k; y < 418; y += T)
                for (int x = 4; x < W - 4; x++) {
                    const int q = cls[y * W + x];
                    if (!q && (x * 7 + y * 13 + pairs) % 16) continue;  // liso: sobra amostra
                    float v[N];
                    const int16_t* s = p.At(x - 3, y - 3);
                    for (int j = 0; j < 7; j++) for (int i = 0; i < 7; i++) v[j * 7 + i] = float(s[j * p.stride + i]);
                    double* a = &c.a[size_t(q) * N * N]; double* b = &c.b[size_t(q) * N * 9];
                    for (int i = 0; i < N; i++) for (int j = 0; j < N; j++) a[i * N + j] += v[i] * v[j];
                    for (int m = 0; m < 9; m++) { const float o = high[size_t(y * 3 + m / 3) * W * 3 + x * 3 + m % 3]; for (int i = 0; i < N; i++) b[m * N + i] += v[i] * o; }
                    c.n[q]++;
                }
        });
        for (auto& i : t) i.join();
    }
    std::fclose(f);
    std::vector<int16_t> table(kEnhanceTable);
    int poor = 0;
    for (int q = 0; q < kEnhanceClasses; q++) {
        std::vector<double> a(N * N), b(N * 9);
        double n = 0;
        for (auto& c : acc) { for (int i = 0; i < N * N; i++) a[i] += c.a[size_t(q) * N * N + i]; for (int i = 0; i < N * 9; i++) b[i] += c.b[size_t(q) * N * 9 + i]; n += c.n[q]; }
        poor += n < 5000;
        // Puxa de leve para a interpolação bilinear: decide onde há poucas amostras.
        const double ridge = 4.0 * n + 1e4;
        for (int i = 0; i < N; i++) a[i * N + i] += ridge;
        for (int m = 0; m < 9; m++) {
            const double dx = (m % 3 - 1) / 3.0, dy = (m / 3 - 1) / 3.0;
            for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) b[m * N + (3 + j) * 7 + 3 + i] += ridge * std::max(0.0, 1 - std::abs(i - dx)) * std::max(0.0, 1 - std::abs(j - dy));
        }
        for (int i = 0; i < N; i++) for (int j = 0; j <= i; j++) {  // Cholesky
            double s = a[i * N + j];
            for (int k = 0; k < j; k++) s -= a[i * N + k] * a[j * N + k];
            a[i * N + j] = i == j ? std::sqrt(s) : s / a[j * N + j];
        }
        for (int m = 0; m < 9; m++) {
            double* x = &b[m * N];
            for (int i = 0; i < N; i++) { for (int k = 0; k < i; k++) x[i] -= a[i * N + k] * x[k]; x[i] /= a[i * N + i]; }
            for (int i = N; i-- > 0;) { for (int k = i + 1; k < N; k++) x[i] -= a[k * N + i] * x[k]; x[i] /= a[i * N + i]; }
            int16_t* o = &table[(size_t(q) * 9 + m) * 56];
            for (int j = 0; j < 7; j++) for (int i = 0; i < 7; i++) o[j * 8 + i] = int16_t(std::clamp(std::lround(x[j * 7 + i] * (1 << kEnhanceShift)), -32767L, 32767L));
        }
    }
    f = std::fopen(argv[2], "wb"); std::fwrite(table.data(), 2, table.size(), f); std::fclose(f);
    std::printf("%d pares, classes com poucas amostras: %d de %d\n", pairs, poor, kEnhanceClasses);
    if (argc < 4) return 0;
    std::vector<int16_t> linear(kEnhanceTable);
    for (size_t q = 0; q < size_t(kEnhanceClasses) * 9; q++) { const int m = int(q % 9); const double dx = (m % 3 - 1) / 3.0, dy = (m / 3 - 1) / 3.0;
        for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) linear[q * 56 + (3 + j) * 8 + 3 + i] = int16_t(std::lround(8192 * std::max(0.0, 1 - std::abs(i - dx)) * std::max(0.0, 1 - std::abs(j - dy)))); }
    f = std::fopen(argv[3], "rb");
    double e[2] = {}; long long n = 0; int k = 0;
    FILE* g = std::fopen("avaliado.raw", "wb");
    for (; std::fread(low.data(), 1, low.size(), f) == low.size() && std::fread(high.data(), 1, high.size(), f) == high.size(); k++) {
        p.Set(low.data(), W, H);
        for (int m = 0; m < 2; m++) { EnhanceRows(p, 0, H, m ? table.data() : linear.data(), out.data()); std::fwrite(out.data(), 1, out.size(), g);
            for (size_t i = size_t(62 * 3) * W * 3; i < size_t(418 * 3) * W * 3; i++) { const double d = double(out[i]) - high[i]; e[m] += d * d; } }
        std::fwrite(high.data(), 1, high.size(), g);
        n += (418 - 62) * 3 * W * 3;
    }
    std::fclose(g);
    std::printf("avaliação em %d quadros fora do treino: comum %.2f dB, este %.2f dB\n", k, 10 * std::log10(65025 * n / e[0]), 10 * std::log10(65025 * n / e[1]));
}
