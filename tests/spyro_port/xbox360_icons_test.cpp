// [spyro port] xbox360_icons_test: the Xbox 360 button pictures read from the player's Xbox 360 game
// (spyro_port/xbox360_icons.h). Skipped (77) without DOTD_X360_GAME = the 360 game's disc image or folder.
//   DOTD_X360_OUT        where the pictures go (default: xbox360_icons_test.bin in the working folder)
//   DOTD_X360_UNPACK     a .KXE to unpack as well, into DOTD_X360_UNPACK_OUT (to compare with another unpacker)
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "spyro_port/xbox360_icons.h"

namespace {
int g_failures = 0;
void Check(bool ok, const char* what) {
    std::printf("xbox360_icons_test: %s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) ++g_failures;
}
std::vector<uint8_t> ReadFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}
uint32_t U32(const std::vector<uint8_t>& d, size_t at) {
    return d[at] | d[at + 1] << 8 | d[at + 2] << 16 | static_cast<uint32_t>(d[at + 3]) << 24;
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char* game = std::getenv("DOTD_X360_GAME");
    if (game == nullptr || *game == 0) {
        std::printf("xbox360_icons_test: set DOTD_X360_GAME=<the Xbox 360 game's disc image or folder>\n");
        return 77;
    }
    if (const char* kxe = std::getenv("DOTD_X360_UNPACK"); kxe != nullptr && *kxe != 0) {
        std::vector<uint8_t> out;
        std::string error;
        const bool ok = spyro_port::xbox360::UnpackXctd(ReadFile(kxe), &out, &error);
        std::printf("xbox360_icons_test: unpacked %s: %zu bytes %s\n", kxe, out.size(), error.c_str());
        Check(ok, "the .KXE unpacked");
        if (const char* to = std::getenv("DOTD_X360_UNPACK_OUT"); ok && to != nullptr) {
            std::ofstream(to, std::ios::binary).write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()));
        }
    }
    const char* outEnv = std::getenv("DOTD_X360_OUT");
    const std::string out = outEnv != nullptr && *outEnv != 0 ? outEnv : "xbox360_icons_test.bin";
    std::string message;
    const bool ok = spyro_port::xbox360::ExtractButtonIcons(game, out, &message);
    std::printf("xbox360_icons_test: %s\n", message.c_str());
    Check(ok, "the button pictures were read");
    const std::vector<uint8_t> d = ReadFile(out);
    Check(d.size() > 16 + 48 * 8 && U32(d, 0) == 0x32434953u && U32(d, 12) == 48, "the file is SIC2 with 48 pictures");
    if (g_failures == 0) {
        const uint32_t w = U32(d, 4), h = U32(d, 8);
        const size_t atlas = 16 + 48 * 8;
        Check(d.size() == atlas + static_cast<size_t>(w) * h * 4, "the file's size fits its atlas");
        // The face buttons' colours (the 360 numbering: A 16, B 17, X 18, Y 19; cell 2b): the mean of the opaque pixels.
        const char* names[4] = {"A is green", "B is red", "X is blue", "Y is yellow"};
        for (int b = 0; b < 4 && g_failures == 0; ++b) {
            const size_t r = 16 + static_cast<size_t>(2 * (16 + b)) * 8;
            const int x0 = d[r] | d[r + 1] << 8, y0 = d[r + 2] | d[r + 3] << 8, cw = d[r + 4] | d[r + 5] << 8,
                      ch = d[r + 6] | d[r + 7] << 8;
            double sum[3] = {0, 0, 0}, n = 0;
            for (int y = y0; y < y0 + ch; ++y) {
                for (int x = x0; x < x0 + cw; ++x) {
                    const uint8_t* p = &d[atlas + (static_cast<size_t>(y) * w + x) * 4];
                    if (p[3] < 200) continue;
                    for (int k = 0; k < 3; ++k) sum[k] += p[k];
                    ++n;
                }
            }
            const double R = sum[0] / (n + 1e-9), G = sum[1] / (n + 1e-9), B = sum[2] / (n + 1e-9);
            std::printf("xbox360_icons_test: face %d mean %.0f %.0f %.0f over %.0f pixels\n", b, R, G, B, n);
            const bool right = b == 0 ? G > R && G > B : b == 1 ? R > G && R > B : b == 2 ? B > R && B > G : R > B && G > B;
            Check(n > 100 && right, names[b]);
        }
    }
    std::printf("xbox360_icons_test: %d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}
