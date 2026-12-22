// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Software decoding of the compressed texture formats old games ship and the
// phone's GPU may lack: PVRTC 1 (PowerVR), ATC (Adreno) and S3TC (Tegra). The
// GLES layer decodes to RGBA8 only when the driver does not list the format.
// Written from the public descriptions (Khronos Data Format Specification for
// PVRTC and S3TC, GL_AMD_compressed_ATC_texture for ATC's names and sizes).
//
// Header-only and free of GL, so tests/runtime/texture_decode_test.cpp builds
// it alone. Texels come out in memory order R, G, B, A.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace armbat {

enum class TextureCodec { kPvrtc2, kPvrtc4, kAtcRgb, kAtcExplicit, kAtcInterpolated,
                          kDxt1Rgb, kDxt1Rgba, kDxt3, kDxt5 };

// What a driver has to offer before a format is its own to decode.
enum TextureFamily : unsigned int {
    kTexturePvrtc = 1u << 0,
    kTexturePvrtcSrgb = 1u << 1,
    kTextureAtc = 1u << 2,
    kTextureDxt1 = 1u << 3,
    kTextureS3tc = 1u << 4,
    kTextureS3tcSrgb = 1u << 5,
    kTextureEtc1 = 1u << 6,
};

struct CompressedFormat {
    unsigned int gl;
    TextureCodec codec;
    TextureFamily family;
    bool srgb;
    bool opaque;  // no alpha channel: every texel reads 1.0, whatever the block says
    const char* name;
};

inline constexpr CompressedFormat kCompressedFormats[] = {
    {0x8c00, TextureCodec::kPvrtc4, kTexturePvrtc, false, true, "PVRTC RGB 4bpp"},
    {0x8c01, TextureCodec::kPvrtc2, kTexturePvrtc, false, true, "PVRTC RGB 2bpp"},
    {0x8c02, TextureCodec::kPvrtc4, kTexturePvrtc, false, false, "PVRTC RGBA 4bpp"},
    {0x8c03, TextureCodec::kPvrtc2, kTexturePvrtc, false, false, "PVRTC RGBA 2bpp"},
    {0x8a54, TextureCodec::kPvrtc2, kTexturePvrtcSrgb, true, true, "PVRTC sRGB 2bpp"},
    {0x8a55, TextureCodec::kPvrtc4, kTexturePvrtcSrgb, true, true, "PVRTC sRGB 4bpp"},
    {0x8a56, TextureCodec::kPvrtc2, kTexturePvrtcSrgb, true, false, "PVRTC sRGB+alpha 2bpp"},
    {0x8a57, TextureCodec::kPvrtc4, kTexturePvrtcSrgb, true, false, "PVRTC sRGB+alpha 4bpp"},
    {0x8c92, TextureCodec::kAtcRgb, kTextureAtc, false, true, "ATC RGB"},
    {0x8c93, TextureCodec::kAtcExplicit, kTextureAtc, false, false, "ATC RGBA explicit"},
    {0x87ee, TextureCodec::kAtcInterpolated, kTextureAtc, false, false, "ATC RGBA interpolated"},
    {0x83f0, TextureCodec::kDxt1Rgb, kTextureDxt1, false, true, "DXT1 RGB"},
    {0x83f1, TextureCodec::kDxt1Rgba, kTextureDxt1, false, false, "DXT1 RGBA"},
    {0x83f2, TextureCodec::kDxt3, kTextureS3tc, false, false, "DXT3"},
    {0x83f3, TextureCodec::kDxt5, kTextureS3tc, false, false, "DXT5"},
    {0x8c4c, TextureCodec::kDxt1Rgb, kTextureS3tcSrgb, true, true, "DXT1 sRGB"},
    {0x8c4d, TextureCodec::kDxt1Rgba, kTextureS3tcSrgb, true, false, "DXT1 sRGB+alpha"},
    {0x8c4e, TextureCodec::kDxt3, kTextureS3tcSrgb, true, false, "DXT3 sRGB"},
    {0x8c4f, TextureCodec::kDxt5, kTextureS3tcSrgb, true, false, "DXT5 sRGB"},
};

inline const CompressedFormat* FindCompressedFormat(unsigned int gl) {
    for (const CompressedFormat& format : kCompressedFormats) {
        if (format.gl == gl) {
            return &format;
        }
    }
    return nullptr;
}

inline bool IsPvrtc(TextureCodec codec) {
    return codec == TextureCodec::kPvrtc2 || codec == TextureCodec::kPvrtc4;
}

// Bytes of one compressed image, as glCompressedTexImage2D's imageSize must
// say. 0 for a size the format cannot have (PVRTC 1 is power-of-two only).
inline std::size_t CompressedImageSize(TextureCodec codec, std::uint32_t width,
                                       std::uint32_t height) {
    const std::size_t w = width;
    const std::size_t h = height;
    if (IsPvrtc(codec)) {
        if (w == 0 || h == 0 || (w & (w - 1)) != 0 || (h & (h - 1)) != 0) {
            return 0;
        }
        return codec == TextureCodec::kPvrtc4
                   ? std::max<std::size_t>(w, 8) * std::max<std::size_t>(h, 8) / 2
                   : std::max<std::size_t>(w, 16) * std::max<std::size_t>(h, 8) / 4;
    }
    const std::size_t block = codec == TextureCodec::kAtcRgb || codec == TextureCodec::kDxt1Rgb ||
                                      codec == TextureCodec::kDxt1Rgba
                                  ? 8
                                  : 16;
    return ((w + 3) / 4) * ((h + 3) / 4) * block;
}

namespace texture_decode {

inline std::uint32_t Load16(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8);
}

inline std::uint32_t Load32(const std::uint8_t* p) {
    return Load16(p) | (Load16(p + 2) << 16);
}

struct Rgba {
    std::uint8_t r, g, b, a;
};

inline Rgba Expand565(std::uint32_t c) {
    const std::uint32_t r = (c >> 11) & 31;
    const std::uint32_t g = (c >> 5) & 63;
    const std::uint32_t b = c & 31;
    return {static_cast<std::uint8_t>((r << 3) | (r >> 2)),
            static_cast<std::uint8_t>((g << 2) | (g >> 4)),
            static_cast<std::uint8_t>((b << 3) | (b >> 2)), 255};
}

// (a * wa + b * wb) / div per colour channel.
inline Rgba Mix(Rgba a, Rgba b, unsigned int wa, unsigned int wb, unsigned int div) {
    return {static_cast<std::uint8_t>((a.r * wa + b.r * wb) / div),
            static_cast<std::uint8_t>((a.g * wa + b.g * wb) / div),
            static_cast<std::uint8_t>((a.b * wa + b.b * wb) / div), 255};
}

// The four colours of an S3TC colour block. Only DXT1 has the three-colour form.
inline void DxtPalette(const std::uint8_t* block, TextureCodec codec, Rgba* out) {
    const std::uint32_t c0 = Load16(block);
    const std::uint32_t c1 = Load16(block + 2);
    out[0] = Expand565(c0);
    out[1] = Expand565(c1);
    const bool dxt1 = codec == TextureCodec::kDxt1Rgb || codec == TextureCodec::kDxt1Rgba;
    if (c0 > c1 || !dxt1) {
        out[2] = Mix(out[0], out[1], 2, 1, 3);
        out[3] = Mix(out[0], out[1], 1, 2, 3);
    } else {
        out[2] = Mix(out[0], out[1], 1, 1, 2);
        out[3] = {0, 0, 0,
                  static_cast<std::uint8_t>(codec == TextureCodec::kDxt1Rgba ? 0 : 255)};
    }
}

// ATC: the first colour is RGB 555 with a mode bit on top, the second RGB 565.
// Mode 0 spreads two colours between them; mode 1 has black, both colours and
// the first darkened by a quarter of the second.
inline void AtcPalette(const std::uint8_t* block, Rgba* out) {
    const std::uint32_t c0 = Load16(block);
    const std::uint32_t r = (c0 >> 10) & 31;
    const std::uint32_t g = (c0 >> 5) & 31;
    const std::uint32_t b = c0 & 31;
    const Rgba first = {static_cast<std::uint8_t>((r << 3) | (r >> 2)),
                        static_cast<std::uint8_t>((g << 3) | (g >> 2)),
                        static_cast<std::uint8_t>((b << 3) | (b >> 2)), 255};
    const Rgba second = Expand565(Load16(block + 2));
    out[3] = second;
    if ((c0 & 0x8000) == 0) {
        out[0] = first;
        out[1] = Mix(first, second, 5, 3, 8);
        out[2] = Mix(first, second, 3, 5, 8);
        return;
    }
    const auto less = [](std::uint8_t a, std::uint8_t c) {
        return static_cast<std::uint8_t>(std::max(0, static_cast<int>(a) - c / 4));
    };
    out[0] = {0, 0, 0, 255};
    out[1] = {less(first.r, second.r), less(first.g, second.g), less(first.b, second.b), 255};
    out[2] = first;
}

// The eight alphas of a DXT5 (and ATC interpolated) alpha block.
inline void AlphaPalette(const std::uint8_t* block, std::uint8_t* out) {
    const unsigned int a0 = block[0];
    const unsigned int a1 = block[1];
    out[0] = block[0];
    out[1] = block[1];
    if (a0 > a1) {
        for (unsigned int i = 1; i < 7; ++i) {
            out[i + 1] = static_cast<std::uint8_t>(((7 - i) * a0 + i * a1) / 7);
        }
    } else {
        for (unsigned int i = 1; i < 5; ++i) {
            out[i + 1] = static_cast<std::uint8_t>(((5 - i) * a0 + i * a1) / 5);
        }
        out[6] = 0;
        out[7] = 255;
    }
}

inline void DecodeBlocks(TextureCodec codec, const std::uint8_t* data, std::uint32_t width,
                         std::uint32_t height, std::uint8_t* rgba) {
    const bool atc = codec == TextureCodec::kAtcRgb || codec == TextureCodec::kAtcExplicit ||
                     codec == TextureCodec::kAtcInterpolated;
    const bool explicit_alpha = codec == TextureCodec::kAtcExplicit || codec == TextureCodec::kDxt3;
    const bool interpolated_alpha =
        codec == TextureCodec::kAtcInterpolated || codec == TextureCodec::kDxt5;
    for (std::uint32_t top = 0; top < height; top += 4) {
        const std::uint32_t rows = std::min<std::uint32_t>(4, height - top);
        for (std::uint32_t left = 0; left < width; left += 4) {
            const std::uint32_t columns = std::min<std::uint32_t>(4, width - left);
            std::uint64_t alpha_bits = 0;
            std::uint8_t alphas[8] = {};
            if (explicit_alpha || interpolated_alpha) {
                alpha_bits = Load32(data) | (static_cast<std::uint64_t>(Load32(data + 4)) << 32);
                if (interpolated_alpha) {
                    AlphaPalette(data, alphas);
                    alpha_bits >>= 16;
                }
                data += 8;
            }
            Rgba palette[4];
            if (atc) {
                AtcPalette(data, palette);
            } else {
                DxtPalette(data, codec, palette);
            }
            const std::uint32_t indices = Load32(data + 4);
            data += 8;
            for (std::uint32_t y = 0; y < rows; ++y) {
                std::uint8_t* out = rgba + (static_cast<std::size_t>(top + y) * width + left) * 4;
                for (std::uint32_t x = 0; x < columns; ++x, out += 4) {
                    const std::uint32_t texel = y * 4 + x;
                    Rgba colour = palette[(indices >> (texel * 2)) & 3];
                    if (explicit_alpha) {
                        colour.a = static_cast<std::uint8_t>(((alpha_bits >> (texel * 4)) & 15) * 17);
                    } else if (interpolated_alpha) {
                        colour.a = alphas[(alpha_bits >> (texel * 3)) & 7];
                    }
                    std::memcpy(out, &colour, 4);
                }
            }
        }
    }
}

// PVRTC 1: each block holds two colours and a modulation per texel. The colours
// of four neighbouring blocks are blended across the texels between the blocks'
// centres (wrapping at the edges), then the texel's modulation mixes the two.
using Lanes = std::int16_t __attribute__((vector_size(16)));
struct PvrtcColours {
    // R, G, B, A of colour A, then of colour B. Five bits each; alpha has four,
    // kept doubled.
    Lanes c;
};

inline PvrtcColours UnpackPvrtcColours(std::uint32_t word) {
    const auto lane = [](std::uint32_t value) { return static_cast<std::int16_t>(value); };
    const auto five = [&lane](std::uint32_t four) { return lane((four << 1) | (four >> 3)); };
    PvrtcColours out{};
    if ((word & 0x8000) != 0) {  // A opaque: RGB 554
        out.c[0] = lane((word >> 10) & 31);
        out.c[1] = lane((word >> 5) & 31);
        out.c[2] = five((word >> 1) & 15);
        out.c[3] = 30;
    } else {  // ARGB 3443
        const std::uint32_t blue = (word >> 1) & 7;
        out.c[0] = five((word >> 8) & 15);
        out.c[1] = five((word >> 4) & 15);
        out.c[2] = lane((blue << 2) | (blue >> 1));
        out.c[3] = lane(((word >> 12) & 7) << 2);
    }
    if ((word & 0x80000000u) != 0) {  // B opaque: RGB 555
        out.c[4] = lane((word >> 26) & 31);
        out.c[5] = lane((word >> 21) & 31);
        out.c[6] = lane((word >> 16) & 31);
        out.c[7] = 30;
    } else {  // ARGB 3444
        out.c[4] = five((word >> 24) & 15);
        out.c[5] = five((word >> 20) & 15);
        out.c[6] = five((word >> 16) & 15);
        out.c[7] = lane(((word >> 28) & 7) << 2);
    }
    return out;
}

// Blocks are stored in Morton order (y in the low bit) over the square part;
// the longer side's remaining bits sit on top.
inline std::uint32_t PvrtcBlockIndex(std::uint32_t x, std::uint32_t y, std::uint32_t across,
                                     std::uint32_t down) {
    const std::uint32_t square = std::min(across, down);
    std::uint32_t index = 0;
    std::uint32_t shift = 0;
    for (std::uint32_t bit = 1; bit < square; bit <<= 1, ++shift) {
        index |= (y & bit) << shift;
        index |= (x & bit) << (shift + 1);
    }
    const std::uint32_t rest = across > down ? x : y;
    return index | ((rest >> shift) << (2 * shift));
}

inline constexpr std::uint8_t kPunchThrough = 0x80;

// One modulation (0 to 8, B's share in eighths) per texel of the image.
inline void PvrtcModulation(TextureCodec codec, const std::uint8_t* data, std::uint32_t across,
                            std::uint32_t down, std::uint8_t* out) {
    static constexpr std::uint8_t kPlain[4] = {0, 3, 5, 8};
    static constexpr std::uint8_t kPunch[4] = {0, 4, 4 | kPunchThrough, 8};
    const bool two = codec == TextureCodec::kPvrtc2;
    const std::uint32_t columns = two ? 8 : 4;
    const std::uint32_t stride = across * columns;
    const std::uint32_t texel_rows = down * 4;
    bool any_interpolated = false;
    for (std::uint32_t by = 0; by < down; ++by) {
        for (std::uint32_t bx = 0; bx < across; ++bx) {
            const std::uint8_t* block =
                data + static_cast<std::size_t>(PvrtcBlockIndex(bx, by, across, down)) * 8;
            std::uint32_t bits = Load32(block);
            const bool mode = (block[4] & 1) != 0;
            std::uint8_t* first = out + static_cast<std::size_t>(by) * 4 * stride + bx * columns;
            if (!two) {
                const std::uint8_t* values = mode ? kPunch : kPlain;
                for (std::uint32_t y = 0; y < 4; ++y) {
                    for (std::uint32_t x = 0; x < 4; ++x, bits >>= 2) {
                        first[y * stride + x] = values[bits & 3];
                    }
                }
            } else if (!mode) {
                for (std::uint32_t y = 0; y < 4; ++y) {
                    for (std::uint32_t x = 0; x < 8; ++x, bits >>= 1) {
                        first[y * stride + x] = (bits & 1) != 0 ? 8 : 0;
                    }
                }
            } else {
                // Two bits for every second texel. The low bits of the first and
                // of the centre sample are flags instead, and those two samples
                // repeat their high bit.
                any_interpolated = true;
                if ((bits & 1) != 0) {
                    bits = (bits & ~(1u << 20)) | (((bits >> 21) & 1) << 20);
                }
                bits = (bits & ~1u) | ((bits >> 1) & 1);
                for (std::uint32_t y = 0; y < 4; ++y) {
                    for (std::uint32_t x = y & 1; x < 8; x += 2, bits >>= 2) {
                        first[y * stride + x] = kPlain[bits & 3];
                    }
                }
            }
        }
    }
    if (!any_interpolated) {
        return;
    }
    // The texels between: their neighbours are samples, in this block or the next.
    for (std::uint32_t by = 0; by < down; ++by) {
        for (std::uint32_t bx = 0; bx < across; ++bx) {
            const std::uint8_t* block =
                data + static_cast<std::size_t>(PvrtcBlockIndex(bx, by, across, down)) * 8;
            if ((block[4] & 1) == 0) {
                continue;
            }
            const std::uint32_t bits = Load32(block);
            for (std::uint32_t y = 0; y < 4; ++y) {
                for (std::uint32_t x = (y & 1) ^ 1; x < 8; x += 2) {
                    const std::uint32_t px = bx * 8 + x;
                    const std::uint32_t py = by * 4 + y;
                    const auto at = [&](std::uint32_t tx, std::uint32_t ty) -> unsigned int {
                        return out[static_cast<std::size_t>(ty % texel_rows) * stride + tx % stride];
                    };
                    const unsigned int sides = at(px + stride - 1, py) + at(px + 1, py);
                    const unsigned int ends = at(px, py + texel_rows - 1) + at(px, py + 1);
                    unsigned int value = 0;
                    if ((bits & 1) == 0) {
                        value = (sides + ends + 2) / 4;
                    } else if ((bits & (1u << 20)) != 0) {
                        value = (ends + 1) / 2;
                    } else {
                        value = (sides + 1) / 2;
                    }
                    out[static_cast<std::size_t>(py) * stride + px] =
                        static_cast<std::uint8_t>(value);
                }
            }
        }
    }
}

inline void DecodePvrtc(TextureCodec codec, const std::uint8_t* data, std::uint32_t width,
                        std::uint32_t height, std::uint8_t* rgba) {
    const std::uint32_t columns = codec == TextureCodec::kPvrtc2 ? 8 : 4;
    // The smallest image is two blocks by two; a smaller one shows its corner.
    const std::uint32_t across = std::max<std::uint32_t>(width / columns, 2);
    const std::uint32_t down = std::max<std::uint32_t>(height / 4, 2);
    const std::uint32_t stride = across * columns;
    const std::size_t blocks = static_cast<std::size_t>(across) * down;
    const auto modulation = std::make_unique_for_overwrite<std::uint8_t[]>(blocks * columns * 4);
    PvrtcModulation(codec, data, across, down, modulation.get());
    const auto colours = std::make_unique_for_overwrite<PvrtcColours[]>(blocks);
    for (std::uint32_t by = 0; by < down; ++by) {
        for (std::uint32_t bx = 0; bx < across; ++bx) {
            colours[static_cast<std::size_t>(by) * across + bx] = UnpackPvrtcColours(Load32(
                data + static_cast<std::size_t>(PvrtcBlockIndex(bx, by, across, down)) * 8 + 4));
        }
    }
    // The blend multiplies by 4 * columns, so a lane reaches 9 or 10 bits. Its
    // top 8 plus their own top bits spread it over 0 to 255: the top 3 for
    // five-bit colour, the top 4 for four-bit alpha.
    const int high = columns == 8 ? 2 : 1;
    const int low = columns == 8 ? 7 : 6;
    static constexpr Lanes kAlpha = {0, 0, 0, -1, 0, 0, 0, -1};
    // A's share, then B's, in eighths, by modulation.
    static constexpr Lanes kShares[9] = {
        {8, 8, 8, 8, 0, 0, 0, 0}, {7, 7, 7, 7, 1, 1, 1, 1}, {6, 6, 6, 6, 2, 2, 2, 2},
        {5, 5, 5, 5, 3, 3, 3, 3}, {4, 4, 4, 4, 4, 4, 4, 4}, {3, 3, 3, 3, 5, 5, 5, 5},
        {2, 2, 2, 2, 6, 6, 6, 6}, {1, 1, 1, 1, 7, 7, 7, 7}, {0, 0, 0, 0, 8, 8, 8, 8}};
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint32_t shifted_y = y + down * 4 - 2;
        const std::uint32_t row0 = (shifted_y / 4) % down;
        const std::uint32_t row1 = (row0 + 1) % down;
        const std::int16_t v = static_cast<std::int16_t>(shifted_y % 4);
        const std::int16_t above = static_cast<std::int16_t>(4 - v);
        const std::uint8_t* weights = modulation.get() + static_cast<std::size_t>(y) * stride;
        std::uint8_t* out = rgba + static_cast<std::size_t>(y) * width * 4;
        std::uint32_t x = 0;
        while (x < width) {
            const std::uint32_t shifted_x = x + stride - columns / 2;
            const std::uint32_t column0 = (shifted_x / columns) % across;
            const std::uint32_t column1 = (column0 + 1) % across;
            const std::uint32_t u = shifted_x % columns;
            const std::uint32_t run = std::min(columns - u, width - x);
            const Lanes p = colours[static_cast<std::size_t>(row0) * across + column0].c;
            const Lanes q = colours[static_cast<std::size_t>(row0) * across + column1].c;
            const Lanes r = colours[static_cast<std::size_t>(row1) * across + column0].c;
            const Lanes s = colours[static_cast<std::size_t>(row1) * across + column1].c;
            const Lanes left = p * above + r * v;
            const Lanes step = q * above + s * v - left;
            Lanes value = left * static_cast<std::int16_t>(columns) + step * static_cast<std::int16_t>(u);
            for (std::uint32_t i = 0; i < run; ++i, ++x, out += 4) {
                const std::uint8_t weight = weights[x];
                const Lanes spread = ((value >> low) & ~kAlpha) | ((value >> (low - 1)) & kAlpha);
                const Lanes shares = ((value >> high) + spread) * kShares[weight & 15];
                const Lanes mixed =
                    (shares + __builtin_shufflevector(shares, shares, 4, 5, 6, 7, 0, 1, 2, 3)) >> 3;
                using Bytes = std::uint8_t __attribute__((vector_size(8)));
                const Bytes bytes = __builtin_convertvector(mixed, Bytes);
                std::memcpy(out, &bytes, 4);
                if ((weight & kPunchThrough) != 0) {
                    out[3] = 0;
                }
                value += step;
            }
        }
    }
}

}  // namespace texture_decode

// `data` holds CompressedImageSize(...) bytes, `rgba` takes width * height * 4.
inline void DecodeCompressedImage(const CompressedFormat& format, const std::uint8_t* data,
                                  std::uint32_t width, std::uint32_t height, std::uint8_t* rgba) {
    if (!IsPvrtc(format.codec)) {
        texture_decode::DecodeBlocks(format.codec, data, width, height, rgba);
        return;
    }
    texture_decode::DecodePvrtc(format.codec, data, width, height, rgba);
    if (format.opaque) {
        const std::size_t texels = static_cast<std::size_t>(width) * height;
        for (std::size_t i = 0; i < texels; ++i) {
            rgba[i * 4 + 3] = 255;
        }
    }
}

}  // namespace armbat
