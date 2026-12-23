// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// Which parts of a code image are read before the game asks for them (Dynarmic's
// common/read_ahead.h): what runs first in any library comes first, nothing is
// read twice or for nothing, and no more than there is room for.
#include "property.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <vector>

#include "dynarmic/common/read_ahead.h"

namespace {

using Dynarmic::FilePiece;

std::string Order(prop::Random& random) {
    const std::size_t chunk = std::size_t{1} << (4 + random.Below(16));
    std::vector<FilePiece> pieces;
    std::size_t at = random.Below(1000);
    const std::uint32_t count = random.Below(12);
    std::string what = "chunk " + std::to_string(chunk) + ", pieces";
    for (std::uint32_t i = 0; i < count; ++i) {
        // Some empty, many small ones in one chunk, a few big ones; some with a gap.
        const std::uint32_t kind = random.Below(10);
        const std::size_t size = kind == 0 ? 0 : kind < 5 ? random.Below(static_cast<std::uint32_t>(chunk)) : random.Below(static_cast<std::uint32_t>(chunk * 9));
        pieces.push_back({at, at + size});
        what += " " + std::to_string(at) + "+" + std::to_string(size);
        at += size + (random.Chance(30) ? random.Below(static_cast<std::uint32_t>(chunk * 3)) : 0);
    }
    // How far into a piece a chunk is, at the least: that is when it is needed.
    std::map<std::size_t, std::size_t> depth;
    for (const FilePiece& piece : pieces) {
        for (std::size_t byte = piece.begin; byte < piece.end; ++byte) {
            const std::size_t deep = byte / chunk - piece.begin / chunk;
            const auto [known, fresh] = depth.try_emplace(byte / chunk, deep);
            known->second = std::min(known->second, deep);
            byte = std::max(byte, std::min(piece.end, (byte / chunk + 1) * chunk) - 1);
        }
    }
    const std::size_t all = depth.size() * chunk;
    const std::size_t most = random.Chance(40) ? all + random.Below(3) : random.Below(static_cast<std::uint32_t>(all + chunk + 1));
    what += ", at most " + std::to_string(most);

    const std::vector<std::size_t> order = Dynarmic::ReadAheadOrder(pieces, chunk, most);
    if (order.size() != std::min(depth.size(), most / chunk)) {
        return what + ": " + std::to_string(order.size()) + " chunks of " + std::to_string(depth.size());
    }
    std::size_t before = 0;
    for (const std::size_t taken : order) {
        const auto wanted = depth.find(taken);
        if (wanted == depth.end()) {
            return what + ": chunk " + std::to_string(taken) + " is read twice or holds nothing";
        }
        if (wanted->second < before) {
            return what + ": chunk " + std::to_string(taken) + " comes after one that is needed later";
        }
        before = wanted->second;
        depth.erase(wanted);
    }
    // What was left out is not needed earlier than what was read.
    for (const auto& [left, deep] : depth) {
        if (deep < before) {
            return what + ": chunk " + std::to_string(left) + " was left out for one that is needed later";
        }
    }
    return "";
}

std::string Room(prop::Random& random) {
    // A 128 MB image on a phone with less than 1 GB to spare: not all of it, and
    // on one with nothing to spare, nothing.
    constexpr std::size_t kMegabyte = 1u << 20;
    const std::size_t available = random.Below(8192) * kMegabyte;
    const std::size_t most = Dynarmic::ReadAheadMost(available);
    if (available < 1024 * kMegabyte && most >= 128 * kMegabyte) {
        return std::to_string(available / kMegabyte) + " MB to spare and all of a big image is read";
    }
    if (available >= 2048 * kMegabyte && most < 128 * kMegabyte) {
        return std::to_string(available / kMegabyte) + " MB to spare and a big image is not read whole";
    }
    if (available == 0 && most != 0) {
        return "nothing to spare and something is read";
    }
    return "";
}

}  // namespace

int main() {
    prop::Check("the order to read an image in", 4000, Order);
    prop::Check("the memory a read ahead may take", 500, Room);
    return prop::Finish();
}
