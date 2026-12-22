// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The textures the bridge decodes itself (runtime/src/hle/texture_decode.h), for
// any size and any bytes: a picture is its blocks put side by side, a PVRTC
// picture wraps round, an opaque format has no hole in it, and the decoder
// stays inside the bytes the size promises.
#include "property.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "texture_decode.h"

namespace {

using armbat::CompressedFormat;
using armbat::CompressedImageSize;
using armbat::DecodeCompressedImage;

// `length` bytes that end where the next page faults: one byte read or written
// past the end stops the test.
class Fenced {
public:
    Fenced() {
        const auto page = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
        size_ = (kLargest + page - 1) / page * page;
        void* const mapped = mmap(nullptr, size_ + page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        base_ = mapped != MAP_FAILED ? static_cast<std::uint8_t*>(mapped) : nullptr;
        if (base_ == nullptr || mprotect(base_ + size_, page, PROT_NONE) != 0) {
            std::printf("FAIL no memory for the test\n");
            std::exit(1);
        }
    }
    std::uint8_t* Last(std::size_t length) { return base_ + size_ - length; }

private:
    static constexpr std::size_t kLargest = 256 * 1024;
    std::uint8_t* base_ = nullptr;
    std::size_t size_ = 0;
};

Fenced g_input;
Fenced g_output;

std::string Name(const CompressedFormat& format, std::uint32_t width, std::uint32_t height) {
    return std::string(format.name) + " " + std::to_string(width) + "x" + std::to_string(height);
}

// Random bytes, where some blocks are flat or have both colours equal: the
// order of the two colours picks a block's palette.
void Fill(prop::Random& random, std::uint8_t* data, std::size_t size) {
    for (std::size_t at = 0; at < size; at += 8) {
        std::uint64_t block = random.Next();
        const std::uint32_t kind = random.Below(8);
        if (kind == 0) {
            block = 0;
        } else if (kind == 1) {
            block = ~0ull;
        } else if (kind == 2) {
            block = (block & ~0xffffull) | ((block >> 16) & 0xffff);
        }
        std::memcpy(data + at, &block, 8);
    }
}

std::vector<std::uint8_t> Decode(const CompressedFormat& format, const std::uint8_t* data, std::uint32_t width,
                                 std::uint32_t height) {
    const std::size_t size = static_cast<std::size_t>(width) * height * 4;
    std::uint8_t* const out = g_output.Last(size);
    std::memset(out - 16, 0x5a, 16);
    DecodeCompressedImage(format, data, width, height, out);
    for (int i = 1; i <= 16; ++i) {
        if (out[-i] != 0x5a) {
            return {};
        }
    }
    return {out, out + size};
}

std::string HasNoHole(const CompressedFormat& format, const std::vector<std::uint8_t>& image) {
    for (std::size_t i = 3; format.opaque && i < image.size(); i += 4) {
        if (image[i] != 255) {
            return ": texel " + std::to_string(i / 4) + " has alpha " + std::to_string(image[i]);
        }
    }
    return "";
}

// S3TC and ATC: every 4x4 piece of a picture is its own block, whatever the
// picture's size, and the last column and row of blocks are cut off.
std::string BlocksSideBySide(prop::Random& random) {
    const CompressedFormat* format = nullptr;
    do {
        format = &armbat::kCompressedFormats[random.Below(std::size(armbat::kCompressedFormats))];
    } while (armbat::IsPvrtc(format->codec));
    const std::uint32_t width = 1 + random.Below(33);
    const std::uint32_t height = 1 + random.Below(21);
    const std::uint32_t across = (width + 3) / 4;
    const std::uint32_t down = (height + 3) / 4;
    // 4 bits a texel where alpha has no block of its own, else 8.
    const bool small = format->gl == 0x8c92 || format->gl == 0x83f0 || format->gl == 0x83f1 ||
                       format->gl == 0x8c4c || format->gl == 0x8c4d;
    const std::size_t block = small ? 8 : 16;
    const std::string what = Name(*format, width, height);
    const std::size_t size = CompressedImageSize(format->codec, width, height);
    if (size != block * across * down) {
        return what + " takes " + std::to_string(size) + " bytes, not " + std::to_string(block * across * down);
    }
    std::uint8_t* const data = g_input.Last(size);
    Fill(random, data, size);
    const std::vector<std::uint8_t> image = Decode(*format, data, width, height);
    if (image.empty()) {
        return what + " wrote in front of the picture";
    }
    for (std::uint32_t by = 0; by < down; ++by) {
        for (std::uint32_t bx = 0; bx < across; ++bx) {
            std::uint8_t* const alone = g_input.Last(block);
            std::uint8_t saved[16];
            std::memcpy(saved, alone, block);
            std::uint8_t one[16];
            std::memcpy(one, data + (static_cast<std::size_t>(by) * across + bx) * block, block);
            std::memcpy(alone, one, block);
            const std::vector<std::uint8_t> piece = Decode(*format, alone, 4, 4);
            std::memcpy(alone, saved, block);
            for (std::uint32_t y = by * 4; y < height && y < by * 4 + 4; ++y) {
                for (std::uint32_t x = bx * 4; x < width && x < bx * 4 + 4; ++x) {
                    if (std::memcmp(&image[(static_cast<std::size_t>(y) * width + x) * 4],
                                    &piece[((y % 4) * 4 + x % 4) * 4], 4) != 0) {
                        return what + ": texel " + std::to_string(x) + "," + std::to_string(y) +
                               " is not the one its block has";
                    }
                }
            }
        }
    }
    const std::string hole = HasNoHole(*format, image);
    return hole.empty() ? "" : what + hole;
}

// The place of a block in a PVRTC image: the bits of x and y interleaved, y
// first; the longer side's extra bits on top.
std::size_t PvrtcPlace(std::uint32_t x, std::uint32_t y, std::uint32_t across, std::uint32_t down) {
    std::size_t place = 0;
    std::uint32_t bit = 0;
    for (std::uint32_t side = 1; side < across || side < down; side *= 2) {
        if (side < down) {
            place |= static_cast<std::size_t>((y / side) % 2) << bit++;
        }
        if (side < across) {
            place |= static_cast<std::size_t>((x / side) % 2) << bit++;
        }
    }
    return place;
}

// PVRTC blends each block with the ones next to it and wraps at the edges, so
// moving every block round by some places moves the picture round with them.
std::string PvrtcWraps(prop::Random& random) {
    const CompressedFormat* format = nullptr;
    do {
        format = &armbat::kCompressedFormats[random.Below(std::size(armbat::kCompressedFormats))];
    } while (!armbat::IsPvrtc(format->codec));
    const bool two = format->codec == armbat::TextureCodec::kPvrtc2;
    const std::uint32_t columns = two ? 8 : 4;
    const std::uint32_t width = columns * 2 << random.Below(4);
    const std::uint32_t height = 8u << random.Below(4);
    const std::uint32_t across = width / columns;
    const std::uint32_t down = height / 4;
    const std::string what = Name(*format, width, height);
    const std::size_t size = CompressedImageSize(format->codec, width, height);
    if (size != static_cast<std::size_t>(across) * down * 8) {
        return what + " takes " + std::to_string(size) + " bytes";
    }
    std::vector<std::uint8_t> blocks(size);
    Fill(random, blocks.data(), size);
    const std::uint32_t move_x = random.Below(across);
    const std::uint32_t move_y = random.Below(down);
    std::uint8_t* const data = g_input.Last(size);
    std::memcpy(data, blocks.data(), size);
    const std::vector<std::uint8_t> still = Decode(*format, data, width, height);
    for (std::uint32_t y = 0; y < down; ++y) {
        for (std::uint32_t x = 0; x < across; ++x) {
            std::memcpy(data + PvrtcPlace((x + move_x) % across, (y + move_y) % down, across, down) * 8,
                        &blocks[PvrtcPlace(x, y, across, down) * 8], 8);
        }
    }
    const std::vector<std::uint8_t> moved = Decode(*format, data, width, height);
    if (still.empty() || moved.empty()) {
        return what + " wrote in front of the picture";
    }
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint32_t to_x = (x + move_x * columns) % width;
            const std::uint32_t to_y = (y + move_y * 4) % height;
            if (std::memcmp(&still[(static_cast<std::size_t>(y) * width + x) * 4],
                            &moved[(static_cast<std::size_t>(to_y) * width + to_x) * 4], 4) != 0) {
                return what + ": blocks moved by " + std::to_string(move_x) + "," + std::to_string(move_y) +
                       ", texel " + std::to_string(x) + "," + std::to_string(y) + " did not move with them";
            }
        }
    }
    const std::string hole = HasNoHole(*format, still);
    return hole.empty() ? "" : what + hole;
}

// A PVRTC picture too small for two blocks a side is the corner of the
// smallest one that has them; a side that is no power of two has no size.
std::string PvrtcSmall(prop::Random& random) {
    const bool two = random.Chance(50);
    const CompressedFormat& format = *armbat::FindCompressedFormat(two ? 0x8c03 : 0x8c02);
    const std::uint32_t whole = two ? 16 : 8;
    const std::uint32_t width = 1 + random.Below(whole);
    const std::uint32_t height = 1 + random.Below(8);
    const std::string what = Name(format, width, height);
    const std::size_t size = CompressedImageSize(format.codec, width, height);
    if ((width & (width - 1)) != 0 || (height & (height - 1)) != 0) {
        return size == 0 ? "" : what + " takes " + std::to_string(size) + " bytes";
    }
    if (size != 32) {
        return what + " takes " + std::to_string(size) + " bytes, not 32";
    }
    std::uint8_t* const data = g_input.Last(size);
    Fill(random, data, size);
    const std::vector<std::uint8_t> small = Decode(format, data, width, height);
    const std::vector<std::uint8_t> full = Decode(format, data, whole, 8);
    for (std::uint32_t y = 0; y < height; ++y) {
        if (small.empty() ||
            std::memcmp(&small[static_cast<std::size_t>(y) * width * 4], &full[static_cast<std::size_t>(y) * whole * 4],
                        static_cast<std::size_t>(width) * 4) != 0) {
            return what + ": row " + std::to_string(y) + " is not the corner of " + Name(format, whole, 8);
        }
    }
    return "";
}

}  // namespace

int main() {
    prop::Check("a picture is its blocks side by side", 3000, BlocksSideBySide);
    prop::Check("a PVRTC picture wraps round", 1500, PvrtcWraps);
    prop::Check("a small PVRTC picture is a corner", 1000, PvrtcSmall);
    return prop::Finish();
}
