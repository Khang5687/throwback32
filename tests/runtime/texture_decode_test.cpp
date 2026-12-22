// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-texture-decode-test`
//
// The software texture decoders (runtime/src/hle/texture_decode.h) against
// known blocks: texels worked out by hand for each format's block modes, and
// hashes of pseudo-random images. The hashes come from two independent
// decoders, texture2ddecoder 1.0.6 (PVRTC, ATC) and Pillow 13 (S3TC), run on the
// same bytes; the sizes make PVRTC's block order and edge wrap matter.
//
// Needs no guest, GL or runtime, so it also builds alone on the host:
//   g++ -std=c++20 -O2 -I runtime/src/hle tests/runtime/texture_decode_test.cpp
//
// Exit status 0 when every check passed.
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <vector>

#include "texture_decode.h"

namespace {

int failures = 0;

std::vector<std::uint8_t> Decode(unsigned int gl, const std::vector<std::uint8_t>& data,
                                 std::uint32_t width, std::uint32_t height) {
    const armbat::CompressedFormat* format = armbat::FindCompressedFormat(gl);
    std::vector<std::uint8_t> out(static_cast<std::size_t>(width) * height * 4);
    if (format == nullptr ||
        armbat::CompressedImageSize(format->codec, width, height) != data.size()) {
        std::printf("FAIL 0x%04x %ux%u: unknown format or wrong size\n", gl, width, height);
        ++failures;
        return out;
    }
    armbat::DecodeCompressedImage(*format, data.data(), width, height, out.data());
    return out;
}

// The first row's texels, as 0xRRGGBBAA.
void CheckRow(const char* name, const std::vector<std::uint8_t>& image,
              const std::vector<std::uint32_t>& expected) {
    for (std::size_t x = 0; x < expected.size(); ++x) {
        const std::uint8_t* p = image.data() + x * 4;
        const std::uint32_t got = (static_cast<std::uint32_t>(p[0]) << 24) |
                                  (static_cast<std::uint32_t>(p[1]) << 16) |
                                  (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
        if (got != expected[x]) {
            std::printf("FAIL %s: texel %zu is %08x, expected %08x\n", name, x, got, expected[x]);
            ++failures;
            return;
        }
    }
    std::printf("PASS %s\n", name);
}

std::vector<std::uint8_t> Words(std::initializer_list<std::uint32_t> words, int repeat = 1) {
    std::vector<std::uint8_t> out;
    for (int i = 0; i < repeat; ++i) {
        for (const std::uint32_t word : words) {
            for (int shift = 0; shift < 32; shift += 8) {
                out.push_back(static_cast<std::uint8_t>(word >> shift));
            }
        }
    }
    return out;
}

void CheckHash(const char* name, unsigned int gl, std::uint32_t width, std::uint32_t height,
               std::uint64_t expected) {
    const armbat::CompressedFormat* format = armbat::FindCompressedFormat(gl);
    std::vector<std::uint8_t> data(armbat::CompressedImageSize(format->codec, width, height));
    std::uint32_t state = 0x12345678;
    for (std::uint8_t& byte : data) {
        state = state * 1664525u + 1013904223u;
        byte = static_cast<std::uint8_t>(state >> 24);
    }
    std::uint64_t hash = 0xcbf29ce484222325u;
    for (const std::uint8_t byte : Decode(gl, data, width, height)) {
        hash = (hash ^ byte) * 0x100000001b3u;
    }
    if (hash != expected) {
        std::printf("FAIL %s %ux%u: hash %016llx, expected %016llx\n", name, width, height,
                    static_cast<unsigned long long>(hash),
                    static_cast<unsigned long long>(expected));
        ++failures;
        return;
    }
    std::printf("PASS %s %ux%u\n", name, width, height);
}

void CheckSize(unsigned int gl, std::uint32_t width, std::uint32_t height, std::size_t expected) {
    const std::size_t got =
        armbat::CompressedImageSize(armbat::FindCompressedFormat(gl)->codec, width, height);
    if (got != expected) {
        std::printf("FAIL size 0x%04x %ux%u: %zu, expected %zu\n", gl, width, height, got, expected);
        ++failures;
    }
}

void Time(const char* name, unsigned int gl) {
    constexpr std::uint32_t kEdge = 1024;
    const armbat::CompressedFormat* format = armbat::FindCompressedFormat(gl);
    std::vector<std::uint8_t> data(armbat::CompressedImageSize(format->codec, kEdge, kEdge), 0x5a);
    std::vector<std::uint8_t> out(static_cast<std::size_t>(kEdge) * kEdge * 4);
    const auto start = std::chrono::steady_clock::now();
    armbat::DecodeCompressedImage(*format, data.data(), kEdge, kEdge, out.data());
    const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
    std::printf("TIME %s %ux%u: %.2f ms\n", name, kEdge, kEdge, took.count());
}

}  // namespace

int main() {
    // Red and blue end points; each row's indices are 0, 1, 2, 3.
    constexpr std::uint32_t kRows = 0xe4e4e4e4;
    CheckRow("DXT1, four colours", Decode(0x83f1, Words({0x001ff800, kRows}), 4, 4),
             {0xff0000ff, 0x0000ffff, 0xaa0055ff, 0x5500aaff});
    CheckRow("DXT1, three colours and transparent",
             Decode(0x83f1, Words({0xf800001f, kRows}), 4, 4),
             {0x0000ffff, 0xff0000ff, 0x7f007fff, 0x00000000});
    CheckRow("DXT1 without alpha, black", Decode(0x83f0, Words({0xf800001f, kRows}), 4, 4),
             {0x0000ffff, 0xff0000ff, 0x7f007fff, 0x000000ff});
    // DXT3 and DXT5 have four colours whatever the end points' order.
    CheckRow("DXT3, explicit alpha",
             Decode(0x83f2, Words({0x0000f840, 0, 0xf800001f, kRows}), 4, 4),
             {0x0000ff00, 0xff000044, 0x5500aa88, 0xaa0055ff});
    // Alphas 255 to 0, indices 0, 1, 2, 7.
    CheckRow("DXT5, eight alphas",
             Decode(0x83f3, Words({0x0e8800ff, 0, 0x001ff800, 0}), 4, 4),
             {0xff0000ff, 0xff000000, 0xff0000da, 0xff000024});
    // Alphas 0 to 255 with fixed ends, indices 2, 5, 6, 7.
    CheckRow("DXT5, six alphas and the ends",
             Decode(0x83f3, Words({0x0faaff00, 0, 0x001ff800, 0}), 4, 4),
             {0xff000033, 0xff0000cc, 0xff000000, 0xff0000ff});
    CheckRow("ATC, spread colours", Decode(0x8c92, Words({0x001f7c00, kRows}), 4, 4),
             {0xff0000ff, 0x9f005fff, 0x5f009fff, 0x0000ffff});
    CheckRow("ATC, black and darkened", Decode(0x8c92, Words({0xf800fc00, kRows}), 4, 4),
             {0x000000ff, 0xc00000ff, 0xff0000ff, 0xff0000ff});
    CheckRow("ATC, explicit alpha",
             Decode(0x8c93, Words({0x0000f840, 0, 0x001f7c00, kRows}), 4, 4),
             {0xff000000, 0x9f005f44, 0x5f009f88, 0x0000ffff});
    // Every block alike: opaque red and opaque blue, so only modulation shows.
    CheckRow("PVRTC 4bpp, plain modulation", Decode(0x8c02, Words({kRows, 0x801ffc00}, 4), 8, 8),
             {0xff0000ff, 0x9f005fff, 0x5f009fff, 0x0000ffff});
    CheckRow("PVRTC 4bpp, punch-through", Decode(0x8c02, Words({kRows, 0x801ffc01}, 4), 8, 8),
             {0xff0000ff, 0x7f007fff, 0x7f007f00, 0x0000ffff});
    CheckRow("PVRTC RGB 4bpp ignores alpha", Decode(0x8c00, Words({kRows, 0x801ffc01}, 4), 8, 8),
             {0xff0000ff, 0x7f007fff, 0x7f007fff, 0x0000ffff});
    CheckRow("PVRTC 2bpp, one bit a texel",
             Decode(0x8c03, Words({0xaaaaaaaa, 0x801ffc00}, 4), 16, 8),
             {0xff0000ff, 0x0000ffff, 0xff0000ff, 0x0000ffff});

    CheckHash("PVRTC 4bpp", 0x8c02, 32, 32, 0x7e83fc78363f7829u);
    CheckHash("PVRTC 4bpp", 0x8c02, 64, 16, 0xcc9de5c830bfb53au);
    CheckHash("PVRTC 4bpp", 0x8c02, 16, 64, 0xbe3ce38fdfaed897u);
    CheckHash("PVRTC 2bpp", 0x8c03, 32, 32, 0x1a5c10231a09f3a7u);
    CheckHash("PVRTC 2bpp", 0x8c03, 64, 16, 0xabaeaf7c742d70b2u);
    CheckHash("PVRTC 2bpp", 0x8c03, 16, 64, 0xbb2e2b2831f845f4u);
    CheckHash("ATC RGB", 0x8c92, 18, 30, 0x540819bccbc639adu);
    CheckHash("ATC interpolated", 0x87ee, 18, 30, 0xdcae6d266f831bdcu);
    CheckHash("DXT1", 0x83f1, 32, 32, 0x4272c1640d0164b3u);
    CheckHash("DXT3", 0x83f2, 32, 32, 0xb811e5c2911e00e6u);
    CheckHash("DXT5", 0x83f3, 32, 32, 0xf3c76bba712a1145u);

    // Sizes the driver would check imageSize against, small mip levels included.
    CheckSize(0x8c02, 1, 1, 32);
    CheckSize(0x8c03, 4, 4, 32);
    CheckSize(0x8c02, 256, 128, 16384);
    CheckSize(0x8c02, 100, 64, 0);
    CheckSize(0x83f1, 1, 1, 8);
    CheckSize(0x83f3, 5, 5, 64);
    CheckSize(0x8c93, 8, 4, 32);

    Time("PVRTC 4bpp", 0x8c02);
    Time("PVRTC 2bpp", 0x8c03);
    Time("ATC interpolated", 0x87ee);
    Time("DXT5", 0x83f3);
    std::printf("%s: %d failure(s)\n", failures == 0 ? "PASS" : "FAIL", failures);
    return failures == 0 ? 0 : 1;
}
