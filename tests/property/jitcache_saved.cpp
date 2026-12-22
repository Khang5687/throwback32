// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The store of translated blocks and its file (Dynarmic's common/shared_code.h
// and saved_code.h) against a model that translates every time: a block that
// comes out is the one a translator would make of the guest code as it is now,
// and none is lost. The translator here is a function of the guest words; the
// real one writes ARM64 code, which jitcache_flush.cpp runs on an ARM machine.
#include "property.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dynarmic/common/block_table.h"
#include "dynarmic/common/saved_code.h"
#include "dynarmic/common/shared_code.h"
#include "dynarmic/ir/location_descriptor.h"

namespace {

namespace fs = std::filesystem;
using Dynarmic::A32::PackedBlock;
using Dynarmic::A32::SavedCode;
using Dynarmic::A32::SharedBlock;
using Dynarmic::A32::SharedCode;

constexpr std::uint64_t kKey = 0x1234;
constexpr std::size_t kCap = 64u << 20;
std::string g_file;

std::string Hex(std::uint64_t value) {
    char text[24];
    std::snprintf(text, sizeof text, "%llx", static_cast<unsigned long long>(value));
    return text;
}

// ---- A made-up translator ----

struct Made {
    std::uint64_t descriptor = 0;
    SharedBlock block;
    std::vector<bool> linked;

    PackedBlock::Ptr Pack() const { return PackedBlock::Pack(descriptor, block, linked); }
    std::uint32_t Pc() const { return static_cast<std::uint32_t>(descriptor); }
};

// What `made` is once a copy's own links are taken out of it.
bool Same(const PackedBlock& packed, const Made& made) {
    const SharedBlock got = packed.Unpack();
    if (packed.descriptor != made.descriptor || packed.bytes != packed.Size() || got.code.size() != made.block.code.size()) {
        return false;
    }
    for (std::size_t i = 0; i < got.code.size(); ++i) {
        if (got.code[i] != (made.linked[i] ? 0 : made.block.code[i])) {
            return false;
        }
    }
    return got.end_descriptor == made.block.end_descriptor && got.guest_hash == made.block.guest_hash &&
           got.fastmem_marked == made.block.fastmem_marked && got.process_only == made.block.process_only &&
           got.relocations == made.block.relocations && got.block_relocations == made.block.block_relocations &&
           got.fastmem == made.block.fastmem;
}

// A block of `words` host words; the same `random` gives the same block.
Made MakeBlock(prop::Random& random, std::uint64_t descriptor, std::uint32_t guest_bytes, std::uint32_t words) {
    Made made;
    made.descriptor = descriptor;
    made.block.end_descriptor = (descriptor & ~std::uint64_t{0xffffffff}) | static_cast<std::uint32_t>(descriptor + guest_bytes);
    made.block.guest_hash = random.Next();
    made.linked.resize(words);
    const bool repeats = random.Chance(70);  // code does; noise is stored as it is
    for (std::uint32_t i = 0; i < words; ++i) {
        made.block.code.push_back(repeats ? 0xd503201fu + random.Below(4) : static_cast<std::uint32_t>(random.Next()));
    }
    for (std::uint32_t n = random.Below(4); n != 0; --n) {
        const std::uint32_t at = random.Below(words);
        const auto target = static_cast<int>(random.Below(60));
        made.block.relocations.push_back({static_cast<std::ptrdiff_t>(at) * 4, target});
        made.linked[at] = true;
    }
    for (std::uint32_t n = random.Below(3); n != 0; --n) {
        const std::uint32_t at = random.Below(words);
        const auto type = static_cast<int>(random.Below(3));
        const std::uint64_t target = descriptor + random.Below(4096) * 4;
        made.block.block_relocations.push_back({target, static_cast<std::ptrdiff_t>(at) * 4, type});
        made.linked[at] = true;
    }
    for (std::uint32_t n = random.Below(3); n != 0; --n) {
        const std::uint32_t at = random.Below(words);
        const std::uint32_t index = random.Below(100);
        const std::uint32_t call = random.Below(words);
        const bool recompile = random.Chance(50);
        made.block.fastmem.push_back({static_cast<std::ptrdiff_t>(at) * 4, descriptor, index,
                                      static_cast<std::ptrdiff_t>(call) * 4, recompile});
    }
    made.block.fastmem_marked = random.Chance(10);
    return made;
}

std::uint32_t SomeWords(prop::Random& random) {
    const std::uint32_t kind = random.Below(1000);
    return kind < 970 ? 1 + random.Below(60) : kind < 999 ? 1 + random.Below(3000) : 1 + random.Below(100000);
}

// ---- A block packed is the block ----

std::string OnePacked(prop::Random& random) {
    const std::uint64_t descriptor = (random.Next() << 32) | (random.Word() & ~1u);
    const std::uint32_t words = SomeWords(random);
    Made made = MakeBlock(random, descriptor, 2 + random.Below(400) * 2, words);
    made.block.process_only = random.Chance(20);
    bool fits = true;
    if (random.Chance(30)) {
        // One number at the edge of its field, or over it.
        const std::uint32_t which = random.Below(4);
        const bool over = random.Chance(50);
        if (which == 0) {
            made.block.relocations.push_back({0, over ? 0x100 : 0xff});
        } else if (which == 1) {
            made.block.fastmem.push_back({0, descriptor, over ? 0x80000000u : 0x7fffffffu, 0, true});
        } else if (which == 2) {
            made.block.block_relocations.assign(over ? 0x10000 : 0xffff, {descriptor, 0, 1});
        } else {
            made.block.fastmem.push_back({0, over ? descriptor ^ (std::uint64_t{1} << random.Below(64)) : descriptor, 1, 0, false});
        }
        fits = !over;
    }
    const PackedBlock::Ptr packed = made.Pack();
    if ((packed != nullptr) != fits) {
        return std::string("a block that ") + (fits ? "fits" : "does not fit") + (fits ? " was refused" : " was packed");
    }
    return packed == nullptr || Same(*packed, made) ? "" : "block " + Hex(descriptor) + " changed when packed";
}

// ---- Guest code that changes, launches that end, blocks that are copied ----

constexpr std::uint32_t kGuestWords = 96;

struct Step {
    enum Kind { kGet, kWrite, kFlush, kStart, kFinish, kLaunch } kind;
    std::uint32_t a, b, c;
};

std::string Text(const std::vector<Step>& steps) {
    static const char* const kNames[] = {"get", "write", "flush", "start", "finish", "launch"};
    std::string text;
    for (const Step& s : steps) {
        text += std::string(" ") + kNames[s.kind] + "(" + std::to_string(s.a) + "," + std::to_string(s.b) + "," + std::to_string(s.c) + ")";
    }
    return text;
}

std::uint64_t HashOf(const std::uint32_t* words, std::uint32_t count) {
    std::uint64_t hash = count;
    for (std::uint32_t i = 0; i < count; ++i) {
        hash = (hash ^ words[i]) * 0x9E3779B97F4A7C15ull;
        hash ^= hash >> 29;
    }
    return hash;
}

class Game {
public:
    explicit Game(std::uint32_t base) : base_(base) {
        fs::remove(g_file);
        for (std::uint32_t i = 0; i < kGuestWords; ++i) {
            words_[i] = i % 4;
        }
        Launch();
    }

    std::string Run(const std::vector<Step>& steps) {
        for (const Step& step : steps) {
            if (std::string broke = Do(step); !broke.empty()) {
                return broke;
            }
        }
        // Whatever order that was: the next launch, and every block.
        Launch();
        for (std::uint32_t at = 0; at < kGuestWords; ++at) {
            for (std::uint32_t mode = 0; mode < 2; ++mode) {
                if (std::string broke = Get(at, mode, 0); !broke.empty()) {
                    return "in the last launch: " + broke;
                }
            }
        }
        return "";
    }

private:
    struct Pending {
        Made made;
        std::uint64_t epoch;
    };

    // The word a block starts in says how long it is, as a branch does.
    std::uint32_t Span(std::uint32_t at) const { return std::min(1 + words_[at] * 3, kGuestWords - at); }
    std::uint64_t DescriptorOf(std::uint32_t at, std::uint32_t mode) const {
        return std::uint64_t{mode != 0 ? 0x30u : 0x20u} << 32 | (base_ + at * 4);
    }
    std::uint64_t Hash(std::uint32_t at, std::uint32_t count) const { return HashOf(&words_[at], count); }
    // The block of the code as it is now.
    Made Translate(std::uint32_t at, std::uint32_t mode) const {
        const std::uint32_t span = Span(at);
        prop::Random random(Hash(at, span) ^ DescriptorOf(at, mode));
        const std::uint32_t words = 4 + random.Below(40);
        Made made = MakeBlock(random, DescriptorOf(at, mode), span * 4, words);
        made.block.guest_hash = Hash(at, span);
        return made;
    }
    bool Dirty(std::uint32_t at) const {
        return std::any_of(dirty_.begin(), dirty_.end(), [&](std::uint32_t i) { return i >= at && i < at + Span(at); });
    }

    void Launch() {
        pending_.clear();
        store_.reset();  // writes what is left
        store_ = std::make_unique<SharedCode>();
        store_->SaveTo(g_file, kKey, kCap, false);
        saved_ = store_->impl->saved.load();
        in_file_ = written_;
        dirty_.clear();
        touched_.clear();
        published_.clear();
    }

    void Flush(std::uint32_t first, std::uint32_t count) {
        store_->impl->Invalidate(base_ + first * 4, std::size_t{count} * 4);
        std::erase_if(dirty_, [&](std::uint32_t i) { return i >= first && i < first + count; });
        std::erase_if(published_, [&](const auto& entry) {
            return entry.second.first < first + count && entry.second.first + entry.second.second > first;
        });
        ++flushes_;
    }

    void Finish(Pending pending) {
        const std::uint64_t descriptor = pending.made.descriptor;
        const std::uint32_t at = (pending.made.Pc() - base_) / 4;
        PackedBlock::Ptr packed = pending.made.Pack();
        // As the translator does it (backend/arm64/address_space.cpp ShareEmitted).
        if (store_->impl->Epoch() == pending.epoch && saved_->Save(*packed) == SavedCode::SaveResult::Written) {
            written_[descriptor] = pending.made.block.guest_hash;
        }
        const std::uint32_t span = (static_cast<std::uint32_t>(pending.made.block.end_descriptor) - pending.made.Pc()) / 4;
        if (store_->impl->Publish(std::move(packed), pending.epoch)) {
            published_[descriptor] = {at, span};
            saved_->Skip(descriptor);
        }
        touched_.insert(descriptor);
    }

    // `meanwhile`: another thread changes the code and flushes it while the
    // saved block is being checked, 1 before the check reads it and 2 after.
    std::string Get(std::uint32_t at, std::uint32_t mode, std::uint32_t meanwhile) {
        const std::uint64_t descriptor = DescriptorOf(at, mode);
        const std::string name = "block of word " + std::to_string(at) + " mode " + std::to_string(mode);
        // One written in an earlier launch, of the code that is there now, and
        // not asked for yet: it has to be found.
        const auto kept = in_file_.find(descriptor);
        const bool wanted = meanwhile == 0 && !touched_.contains(descriptor) && kept != in_file_.end() &&
                            kept->second == Hash(at, Span(at));
        touched_.insert(descriptor);

        SavedCode::Found found;
        const std::uint64_t flushes = flushes_;
        const PackedBlock* got = saved_->Take(
            descriptor,
            [&](const PackedBlock& block) -> std::optional<std::uint64_t> {
                const std::uint32_t count = (static_cast<std::uint32_t>(block.end_descriptor) - static_cast<std::uint32_t>(descriptor)) / 4;
                const auto change = [&] {
                    meanwhile = 0;
                    words_[at + count - 1] ^= 1;
                    dirty_.insert(at + count - 1);
                    Flush(at + count - 1, 1);
                };
                if (meanwhile == 1) {
                    change();
                }
                const std::uint64_t hash = Hash(at, count);
                if (meanwhile == 2) {
                    change();
                }
                return hash;
            },
            found);
        if (wanted && got == nullptr) {
            return name + " is in the file and its code is the same, but it was not found";
        }
        const Made now = Translate(at, mode);
        const bool clean = !Dirty(at);
        if (got != nullptr) {
            return !clean || Same(*got, now) ? "" : name + " came from the file and is not of the code there now" +
                                                        (flushes != flushes_ ? ", which changed during the check" : "");
        }
        bool same = false;
        const bool shared = store_->impl->WithBlock(descriptor, [&](const PackedBlock& block) { same = Same(block, now); });
        if (shared != published_.contains(descriptor)) {
            return name + (shared ? " was flushed and is still shared" : " was shared, nothing flushed it, and it is gone");
        }
        if (shared) {
            return !clean || same ? "" : name + " came from another thread and is not of the code there now";
        }
        Finish({now, store_->impl->Epoch()});
        return "";
    }

    std::string Do(const Step& step) {
        switch (step.kind) {
        case Step::kGet:
            return Get(step.a, step.b, step.c);
        case Step::kWrite:
            words_[step.a] = step.b;
            dirty_.insert(step.a);
            if (step.c != 0) {
                Flush(step.a, 1);
            }
            return "";
        case Step::kFlush:
            Flush(step.a, step.b);
            return "";
        case Step::kStart:
            pending_.push_back({Translate(step.a, step.b), store_->impl->Epoch()});
            return "";
        case Step::kFinish:
            if (!pending_.empty()) {
                Finish(std::move(pending_.front()));
                pending_.erase(pending_.begin());
            }
            return "";
        case Step::kLaunch:
            Launch();
            return "";
        }
        return "";
    }

    const std::uint32_t base_;
    std::uint32_t words_[kGuestWords];
    std::unique_ptr<SharedCode> store_;
    SavedCode* saved_ = nullptr;
    std::vector<Pending> pending_;
    std::set<std::uint32_t> dirty_;      // words written and not flushed yet
    std::set<std::uint64_t> touched_;    // asked for or made in this launch
    std::map<std::uint64_t, std::uint64_t> written_;  // descriptor -> hash of the code, in the file or on its way
    std::map<std::uint64_t, std::uint64_t> in_file_;  // the same when this launch began
    std::map<std::uint64_t, std::pair<std::uint32_t, std::uint32_t>> published_;
    std::uint64_t flushes_ = 0;
};

std::string OneGame(prop::Random& random) {
    const std::uint32_t base = random.Pick(std::vector<std::uint32_t>{0x40000000u, 0x40000ff0u, 0xfffff000u, 0x1000u});
    std::vector<Step> steps;
    const std::uint32_t count = 20 + random.Below(60);
    const std::uint32_t busy = random.Below(kGuestWords - 8);  // most steps meet here
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint32_t kind = random.Below(100);
        const std::uint32_t at = random.Chance(80) ? busy + random.Below(8) : random.Below(kGuestWords);
        const std::uint32_t mode = random.Below(2);
        if (kind < 40) {
            const std::uint32_t meanwhile = random.Chance(20) ? 1 + random.Below(2) : 0;
            steps.push_back({Step::kGet, at, mode, meanwhile});
        } else if (kind < 60) {
            const std::uint32_t value = random.Below(4);
            steps.push_back({Step::kWrite, at, value, random.Chance(60) ? 1u : 0u});
        } else if (kind < 68) {
            steps.push_back({Step::kFlush, at, 1 + random.Below(kGuestWords - at), 0});
        } else if (kind < 80) {
            steps.push_back({Step::kStart, at, mode, 0});
        } else if (kind < 92) {
            steps.push_back({Step::kFinish, 0, 0, 0});
        } else {
            steps.push_back({Step::kLaunch, 0, 0, 0});
        }
    }
    const auto run = [&](const std::vector<Step>& some) { return Game(base).Run(some); };
    if (run(steps).empty()) {
        return "";
    }
    steps = prop::Shrink(steps, [&](const std::vector<Step>& some) { return !run(some).empty(); });
    return run(steps) + "; steps:" + Text(steps);
}

// ---- A flush drops the blocks it touches and no other ----

struct Range {
    std::uint64_t descriptor;  // a block to publish, or, with `flush`, the first address
    std::uint64_t bytes;
    bool flush;
};

// Published blocks all over the 4 GiB against a list that is searched whole.
std::string FlushMap(const std::vector<Range>& ranges) {
    SharedCode store;
    struct Code {
        std::uint64_t first, end;
    };
    std::map<std::uint64_t, Code> model;
    std::uint32_t longest = 4;
    for (const Range& range : ranges) {
        const auto start = static_cast<std::uint32_t>(range.descriptor);
        if (!range.flush) {
            prop::Random random(range.descriptor);
            const Made made = MakeBlock(random, range.descriptor, static_cast<std::uint32_t>(range.bytes), 4);
            if (!store.impl->Publish(made.Pack(), store.impl->Epoch())) {
                return "a block was refused with no flush under way";
            }
            // One that ends where it starts is of the instruction there.
            const std::uint64_t covers = range.bytes == 0 ? 4 : range.bytes;
            longest = std::max(longest, static_cast<std::uint32_t>(covers));
            model[range.descriptor] = {start, start + covers};
        } else {
            store.impl->Invalidate(start, range.bytes);
            std::erase_if(model, [&](const auto& entry) {
                return range.bytes != 0 && entry.second.first < start + range.bytes && entry.second.end > start;
            });
            for (const auto& [descriptor, code] : model) {
                if (!store.impl->WithBlock(descriptor, [](const PackedBlock&) {})) {
                    return "a flush also dropped the block of " + Hex(code.first) + " to " + Hex(code.end);
                }
            }
            std::size_t held = 0;
            for (const auto& stripe : store.impl->stripes) {
                held += stripe.blocks.size();
            }
            if (held != model.size()) {
                return "a flush left a block of the code it covers";
            }
        }
        // Every flush looks this far back, so one wrong length makes all of them slow.
        if (store.impl->longest.load() > longest) {
            return "the longest block has " + Hex(longest) + " bytes, a flush looks " + Hex(store.impl->longest.load()) + " back";
        }
    }
    return "";
}

std::string OneFlushMap(prop::Random& random) {
    const std::vector<std::uint32_t> places{0x0u, 0x40000000u, 0x40100ff0u, 0x7ffff000u, 0xffffe000u};
    std::vector<Range> ranges;
    for (std::uint32_t step = 0; step < 120; ++step) {
        const std::uint32_t base = random.Pick(places);
        const std::uint32_t at = base + random.Below(0x1800);
        if (random.Chance(70)) {
            const std::uint32_t pc = at & ~1u;
            std::uint64_t bytes = 0;
            if (!random.Chance(8)) {
                const std::uint32_t most = random.Chance(10) ? 6000 : 60;
                bytes = 2 + random.Below(most) * 2;
            }
            // Guest code may end at the last byte there is, not after it.
            bytes = std::min<std::uint64_t>(bytes, (std::uint64_t{1} << 32) - pc);
            const std::uint64_t mode = random.Below(3);
            ranges.push_back({mode << (32 + random.Below(20)) | pc, bytes, false});
        } else {
            const std::uint32_t kind = random.Below(10);
            const std::uint64_t bytes = kind == 0 ? 0 : kind == 1 ? random.Next() >> 32 : 1 + random.Below(kind < 6 ? 64 : 0x3000);
            ranges.push_back({at, bytes, true});
        }
    }
    if (FlushMap(ranges).empty()) {
        return "";
    }
    ranges = prop::Shrink(ranges, [](const std::vector<Range>& some) { return !FlushMap(some).empty(); });
    std::string text = FlushMap(ranges) + ":";
    for (const Range& range : ranges) {
        text += (range.flush ? " flush " : " block ") + Hex(range.descriptor) + "+" + Hex(range.bytes);
    }
    return text;
}

// ---- The file ----

struct Region {
    std::size_t end;
    std::vector<std::size_t> blocks;  // index in Library::made
};

// Blocks saved in one or more launches, and where each region of them ends.
struct Library {
    std::vector<Made> made;
    std::vector<Region> regions;
};

std::uint64_t FileSize() {
    std::error_code none;
    const auto size = fs::file_size(g_file, none);
    return none ? 0 : size;
}

std::string ReadFile() {
    std::ifstream file(g_file, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

void WriteFile(const std::string& bytes) { std::ofstream(g_file, std::ios::binary | std::ios::trunc) << bytes; }

const PackedBlock* TakeAny(SavedCode& saved, std::uint64_t descriptor, SavedCode::Found& found) {
    return saved.Take(descriptor, [](const PackedBlock& block) { return std::optional<std::uint64_t>{block.guest_hash}; }, found);
}

// Descriptors that are close, one bit apart, or of the same pc.
std::vector<std::uint64_t> SomeDescriptors(prop::Random& random, std::size_t count) {
    std::set<std::uint64_t> set;
    std::uint64_t last = (random.Next() << 32 | 0x40000000u) & ~std::uint64_t{1};
    while (set.size() < count) {
        set.insert(last);
        const std::uint32_t kind = random.Below(3);
        last = kind == 0 ? last + 2 + random.Below(64) * 2 : kind == 1 ? last ^ (std::uint64_t{2} << random.Below(63))
                                                                       : (random.Next() << 32) | static_cast<std::uint32_t>(last);
    }
    return {set.begin(), set.end()};
}

Library WriteLibrary(prop::Random& random, std::uint32_t most) {
    fs::remove(g_file);
    Library library;
    const std::size_t blocks = 1 + random.Below(most);
    for (const std::uint64_t descriptor : SomeDescriptors(random, blocks)) {
        const std::uint32_t words = SomeWords(random);
        library.made.push_back(MakeBlock(random, descriptor, 2 + random.Below(100) * 2, words));
    }
    std::size_t next = 0;
    while (next < library.made.size()) {
        SavedCode saved(g_file, kKey, kCap, false);
        const std::size_t flushes = 1 + random.Below(3);
        for (std::size_t i = 0; i < flushes && next < library.made.size(); ++i) {
            Region region;
            // Below 64 KB, so that only Flush() ends the region.
            std::size_t bytes = 0;
            for (std::size_t n = 1 + random.Below(12); n != 0 && next < library.made.size(); --n) {
                const PackedBlock::Ptr packed = library.made[next].Pack();
                bytes += packed->bytes;
                if (bytes >= 60000 && !region.blocks.empty()) {
                    break;
                }
                saved.Save(*packed);
                region.blocks.push_back(next++);
                if (bytes >= 60000) {
                    break;
                }
            }
            saved.Flush();
            region.end = FileSize();
            library.regions.push_back(region);
        }
    }
    return library;
}

// Every block of the library is there, whole.
std::string AllThere(SavedCode& saved, const Library& library, std::size_t regions) {
    for (std::size_t r = 0; r < regions; ++r) {
        for (const std::size_t i : library.regions[r].blocks) {
            SavedCode::Found found;
            const PackedBlock* const block = TakeAny(saved, library.made[i].descriptor, found);
            if (block == nullptr || !Same(*block, library.made[i])) {
                return "block " + Hex(library.made[i].descriptor) + " in region " + std::to_string(r) + (block == nullptr ? " is lost" : " changed");
            }
        }
    }
    return "";
}

std::string OneRoundTrip(prop::Random& random) {
    const Library library = WriteLibrary(random, 40);
    {
        SavedCode saved(g_file, kKey, kCap, false);
        if (saved.Indexed() != library.made.size()) {
            return "saved " + std::to_string(library.made.size()) + " blocks, " + std::to_string(saved.Indexed()) + " came back";
        }
        if (std::string broke = AllThere(saved, library, library.regions.size()); !broke.empty()) {
            return broke;
        }
        // One that was not saved is not there, however close its descriptor is.
        for (int i = 0; i < 20; ++i) {
            const std::uint64_t near = library.made[random.Below(static_cast<std::uint32_t>(library.made.size()))].descriptor ^
                                       (std::uint64_t{1} << random.Below(64));
            const bool known = std::any_of(library.made.begin(), library.made.end(), [&](const Made& m) { return m.descriptor == near; });
            SavedCode::Found found;
            if (!known && TakeAny(saved, near, found) != nullptr) {
                return "a block came back for " + Hex(near) + ", which was never saved";
            }
        }
        // Known already: a second launch does not write them again.
        for (const Made& made : library.made) {
            if (saved.Save(*made.Pack()) == SavedCode::SaveResult::Written) {
                return "block " + Hex(made.descriptor) + " was saved twice";
            }
        }
    }
    return FileSize() == library.regions.back().end ? "" : "the file grew with nothing new";
}

std::string OneDamagedFile(prop::Random& random) {
    const Library library = WriteLibrary(random, 40);
    std::string bytes = ReadFile();
    std::string what;
    // Regions before the damage are not touched by it.
    std::size_t whole = library.regions.size();
    const auto damaged_at = [&](std::size_t at) {
        std::size_t r = 0;
        while (r < library.regions.size() && library.regions[r].end <= at) {
            ++r;
        }
        whole = at < 32 ? 0 : std::min(whole, r);
        what += " at " + std::to_string(at);
    };
    const std::uint32_t kind = random.Below(6);
    std::uint64_t key = kKey;
    if (kind == 0) {
        const std::size_t cut = random.Below(static_cast<std::uint32_t>(bytes.size()));
        what = "cut";
        damaged_at(cut);
        bytes.resize(cut);
    } else if (kind <= 2) {
        what = "flipped";
        for (std::uint32_t n = 1 + random.Below(3); n != 0; --n) {
            const std::size_t at = random.Below(static_cast<std::uint32_t>(bytes.size()));
            bytes[at] = static_cast<char>(bytes[at] ^ (1 << random.Below(8)));
            damaged_at(at);
        }
    } else if (kind == 3) {
        what = "zeros";
        const std::size_t at = random.Below(static_cast<std::uint32_t>(bytes.size()));
        const std::size_t length = std::min<std::size_t>(1 + random.Below(5000), bytes.size() - at);
        damaged_at(at);
        std::fill_n(bytes.begin() + static_cast<std::ptrdiff_t>(at), length, '\0');
    } else if (kind == 4) {
        what = "rubbish after the end";
        for (std::uint32_t n = 1 + random.Below(300); n != 0; --n) {
            bytes += static_cast<char>(random.Next());
        }
    } else if (random.Chance(50)) {
        what = "the key of another build";
        key ^= std::uint64_t{1} << random.Below(64);
        whole = 0;
    } else {
        what = "an older format";
        bytes[8] = static_cast<char>(1 + random.Below(2));
        whole = 0;
    }
    WriteFile(bytes);
    const auto fail = [&](const std::string& broke) { return "file with damage: " + what + ": " + broke; };
    {
        SavedCode saved(g_file, key, kCap, false);
        if (!saved.Usable()) {
            return fail("can't be used any more");
        }
        if (whole == 0 && (key != kKey || kind == 5) && saved.Indexed() != 0) {
            return fail("its blocks were taken");
        }
        for (const Made& made : library.made) {
            SavedCode::Found found;
            const PackedBlock* const block = TakeAny(saved, made.descriptor, found);
            if (block != nullptr && !Same(*block, made)) {
                return fail("gave a wrong block for " + Hex(made.descriptor));
            }
        }
        if (std::string broke = AllThere(saved, library, whole); !broke.empty()) {
            return fail(broke);
        }
        for (const Made& made : library.made) {
            saved.Save(*made.Pack());
        }
    }
    // One launch later the damage is gone.
    SavedCode saved(g_file, key, kCap, false);
    const std::string broke = AllThere(saved, library, library.regions.size());
    return broke.empty() ? "" : fail("after saving again, " + broke);
}

std::string OneFullFile(prop::Random& random) {
    fs::remove(g_file);
    const std::size_t cap = 32 + random.Below(60000);
    std::map<std::uint64_t, Made> all;
    for (std::uint32_t launch = 0; launch < 4; ++launch) {
        SavedCode saved(g_file, kKey, cap, false);
        for (const auto& [descriptor, made] : all) {
            SavedCode::Found found;
            if (const PackedBlock* const block = TakeAny(saved, descriptor, found); block != nullptr && !Same(*block, made)) {
                return "block " + Hex(descriptor) + " of a full file changed";
            }
        }
        for (const std::uint64_t descriptor : SomeDescriptors(random, 1 + random.Below(60))) {
            const std::uint32_t words = SomeWords(random);
            Made made = MakeBlock(random, descriptor, 2 + random.Below(100) * 2, words);
            if (all.contains(descriptor)) {
                continue;
            }
            saved.Save(*made.Pack());
            all.emplace(descriptor, std::move(made));
            if (random.Chance(10)) {
                saved.Flush();
            }
            if (FileSize() > cap) {
                return "a file that may have " + std::to_string(cap) + " bytes has " + std::to_string(FileSize());
            }
        }
        saved.Flush();
        if (FileSize() > cap) {
            return "a file that may have " + std::to_string(cap) + " bytes has " + std::to_string(FileSize());
        }
    }
    return "";
}

// Several processes of one app open its file; a lock belongs to one open(), so
// they can all be in this process.
std::string OneCrowd(prop::Random& random) {
    const Library library = WriteLibrary(random, 8);
    const std::uint64_t size = FileSize();
    std::vector<std::unique_ptr<SavedCode>> processes(4);
    int holder = -1;
    std::string steps;
    for (std::uint32_t step = 0; step < 24; ++step) {
        const std::uint32_t who = random.Below(4);
        if (processes[who] != nullptr) {
            steps += " " + std::to_string(who) + " closes";
            processes[who].reset();
            holder = holder == static_cast<int>(who) ? -1 : holder;
            continue;
        }
        // One of another build would start the file over.
        const bool other = holder >= 0 && random.Chance(40);
        steps += " " + std::to_string(who) + (other ? " opens with another key" : " opens");
        processes[who] = std::make_unique<SavedCode>(g_file, other ? kKey + 1 : kKey, kCap, false);
        if (processes[who]->Usable() != (holder < 0)) {
            return std::string(holder < 0 ? "nobody has the file and it can't be used:" : "two have the file at once:") + steps;
        }
        if (holder < 0) {
            holder = static_cast<int>(who);
        }
        if (FileSize() != size) {
            return "the file changed:" + steps;
        }
        if (std::string broke = AllThere(*processes[static_cast<std::size_t>(holder)], library, library.regions.size()); !broke.empty()) {
            return broke + ":" + steps;
        }
        if (random.Chance(50) && holder != static_cast<int>(who)) {
            // It saves nothing, and does not fall over.
            processes[who]->Save(*library.made[0].Pack());
            processes[who]->Flush();
        }
    }
    return "";
}

// ---- Tables of blocks ----

std::string OneTable(prop::Random& random) {
    Dynarmic::BlockTable table;
    std::unordered_map<std::uint64_t, std::pair<std::uint32_t, std::uint32_t>> model;
    const std::size_t count = 1 + random.Below(3000);
    for (const std::uint64_t descriptor : SomeDescriptors(random, count)) {
        if (random.Below(4000) == 0) {
            table.Clear();
            model.clear();
        }
        if (model.contains(descriptor) != (table.Find(descriptor) != nullptr)) {
            return "block " + Hex(descriptor) + " is in the table before it was put there";
        }
        auto& slot = table[descriptor];
        if (slot.first != 0 || slot.second != 0) {
            return "block " + Hex(descriptor) + " got the place of another";
        }
        slot.first = static_cast<std::uint32_t>(random.Next()) | 1;
        slot.second = static_cast<std::uint32_t>(random.Next());
        model[descriptor] = {slot.first, slot.second};
    }
    if (table.Size() != model.size()) {
        return std::to_string(model.size()) + " blocks, " + std::to_string(table.Size()) + " in the table";
    }
    for (const auto& [descriptor, value] : model) {
        const auto* const slot = table.Find(descriptor);
        if (slot == nullptr || slot->first != value.first || slot->second != value.second) {
            return "block " + Hex(descriptor) + (slot == nullptr ? " is lost" : " has the values of another");
        }
    }
    return "";
}

// A hash set takes the low bits of the hash. The blocks of one stretch of code
// differ in the low half of the descriptor, in the high half, or in both; they
// have to spread over the set in each case.
std::string OneSpread(prop::Random& random) {
    constexpr std::size_t kBlocks = 4096;
    const std::uint32_t pcs = 1u << random.Below(12);
    const std::uint32_t step = 2u << random.Below(5);
    const std::uint32_t shift = random.Below(16);  // of the flags in the high half
    std::vector<std::uint16_t> places(kBlocks);
    std::size_t most = 0;
    for (std::uint32_t i = 0; i < kBlocks; ++i) {
        const std::uint64_t descriptor = std::uint64_t{i / pcs} << (32 + shift) | (0x40000000u + i % pcs * step);
        const std::size_t hash = std::hash<Dynarmic::IR::LocationDescriptor>{}(Dynarmic::IR::LocationDescriptor{descriptor});
        most = std::max<std::size_t>(most, ++places[hash % kBlocks]);
    }
    // As many blocks as places: chance puts about 7 in the fullest.
    return most <= 16 ? "" : std::to_string(most) + " of 4096 blocks (" + std::to_string(pcs) + " pcs " + std::to_string(step) +
                                 " apart, flags from bit " + std::to_string(32 + shift) + ") share one place of 4096";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <cache folder>\n", argv[0]);
        return 2;
    }
    const fs::path folder = fs::path(argv[1]) / "prop-jitcache-saved";
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    fs::create_directories(folder);
    g_file = (folder / "game.tb32code").string();

    prop::Check("a packed block is the block", 2000, OnePacked);
    prop::Check("blocks are of the code there now, over launches", 300, OneGame);
    prop::Check("a flush drops the blocks it touches", 300, OneFlushMap);
    prop::Check("what is saved comes back", 60, OneRoundTrip);
    prop::Check("a damaged file gives no wrong block", 100, OneDamagedFile);
    prop::Check("a file stays under its limit", 40, OneFullFile);
    prop::Check("one process has the file", 20, OneCrowd);
    prop::Check("a table keeps blocks apart", 100, OneTable);
    prop::Check("blocks spread over a hash set", 200, OneSpread);

    fs::remove_all(folder, ignored);
    return prop::Finish();
}
