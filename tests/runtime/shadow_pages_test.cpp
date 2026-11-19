// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// runtime/src/hle/shadow_pages on its own, without a GPU or a guest.
//
//   model   Random guest writes and reads, pushes, "GPU" writes into the other
//           copy and expires, against a plain model of what each copy must
//           hold. Exit status 1 on the first mismatch.
//   replay  The pattern behind Subway Surfers' shadow-sync cost (Unity,
//           Vulkan): per frame two submits, each followed by two waits;
//           three rings with three frames in flight, so a region is written
//           again six submits later; a few GPU-writable pages next to
//           CPU data that the game touches every frame. Once with the GPU
//           never writing those pages, once with it writing them every
//           frame (a readback). Prints the tracker's counters, the bytes
//           pushed against the bytes the guest wrote, and time per submit, so
//           a change to the tracker can be measured off the phone.
//
// Host build: c++ -std=c++20 -O2 -Iruntime/src/hle tests/runtime/shadow_pages_test.cpp
// runtime/src/hle/shadow_pages.cpp -o /tmp/shadow_pages_test
#include "shadow_pages.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>

#include <sys/mman.h>

namespace sp = armbat::shadow_pages;

namespace {

struct Region {
    std::byte* guest = nullptr;
    std::vector<std::byte> other;
    std::size_t length = 0;
    int slot = -1;
};

Region Make(std::size_t pages, const std::vector<std::uint8_t>& gpu, std::mt19937& random) {
    Region r;
    r.length = pages * sp::PageSize();
    void* guest = ::mmap(nullptr, r.length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (guest == MAP_FAILED) {
        std::perror("mmap");
        std::exit(2);
    }
    r.guest = static_cast<std::byte*>(guest);
    r.other.resize(r.length);
    for (auto& b : r.other) {
        b = static_cast<std::byte>(random());
    }
    r.slot = sp::Track(r.guest, r.other.data(), r.length, gpu.empty() ? nullptr : gpu.data());
    if (r.slot < 0) {
        std::fprintf(stderr, "Track failed\n");
        std::exit(2);
    }
    return r;
}

void Drop(Region& r) {
    sp::Untrack(r.slot);
    ::munmap(r.guest, r.length);
}

int Fail(const char* what, std::size_t step, std::size_t page) {
    std::fprintf(stderr, "model: %s at step %zu, page %zu\n", what, step, page);
    return 1;
}

int Model() {
    std::mt19937 random(12345);
    const std::size_t size = sp::PageSize();
    constexpr std::size_t kPages = 64;
    std::vector<std::uint8_t> gpu(kPages, 0);
    for (std::size_t p = 40; p < 48; ++p) {
        gpu[p] = 1;
    }
    Region r = Make(kPages, gpu, random);
    std::vector<std::byte> model = r.other;  // what the guest must read
    sp::TakeCounters();
    std::size_t gpu_writes = 0;
    for (std::size_t step = 0; step < 200000; ++step) {
        const unsigned op = random() % 100;
        if (op < 45) {
            // Guest write, sometimes across a page boundary.
            const std::size_t at = random() % (r.length - 64);
            const std::size_t n = 1 + random() % 64;
            std::byte bytes[64];
            for (std::size_t i = 0; i < n; ++i) {
                bytes[i] = static_cast<std::byte>(random());
            }
            std::memcpy(r.guest + at, bytes, n);
            std::memcpy(model.data() + at, bytes, n);
        } else if (op < 90) {
            const std::size_t page = random() % kPages;
            if (std::memcmp(r.guest + page * size, model.data() + page * size, size) != 0) {
                return Fail("guest read differs", step, page);
            }
        } else {
            // A frame: submit, the GPU writes some GPU-writable bytes (or
            // none), wait.
            sp::Push(r.slot);
            for (std::size_t page = 0; page < kPages; ++page) {
                if (std::memcmp(r.other.data() + page * size, model.data() + page * size, size) != 0) {
                    return Fail("other copy differs after push", step, page);
                }
            }
            if (random() % 2 == 0) {
                const std::size_t page = 40 + random() % 8;
                const std::size_t at = page * size + random() % (size - 16);
                for (std::size_t i = 0; i < 16; ++i) {
                    r.other[at + i] = static_cast<std::byte>(random());
                }
                std::memcpy(model.data() + at, r.other.data() + at, 16);
                ++gpu_writes;
            }
            sp::Expire(r.slot);
        }
    }
    const sp::Counters c = sp::TakeCounters();
    sp::Push(r.slot);
    if (std::memcmp(r.other.data(), model.data(), r.length) != 0) {
        return Fail("other copy differs at the end", 0, 0);
    }
    Drop(r);
    std::printf("model: ok, %zu GPU writes; %llu write faults, %llu stale reads, %llu expired, %llu verified\n",
                gpu_writes, static_cast<unsigned long long>(c.write_faults),
                static_cast<unsigned long long>(c.stale_reads), static_cast<unsigned long long>(c.expired),
                static_cast<unsigned long long>(c.verified));
    if (c.verified == 0 || c.expired == 0) {
        std::fprintf(stderr, "model: the compare path was not exercised\n");
        return 1;
    }
    return 0;
}

// Fills `pages` pages from `page` as a game fills a vertex ring: every byte.
void Fill(Region& r, std::size_t page, std::size_t pages, unsigned seed) {
    const std::size_t size = sp::PageSize();
    std::memset(r.guest + page * size, static_cast<int>(seed & 0xff), pages * size);
}

void Replay(bool readback) {
    std::mt19937 random(7);
    const std::size_t size = sp::PageSize();
    // Three rings (vertices, indices, uniforms), each with three frame chunks.
    struct Ring {
        Region region;
        std::size_t chunk;  // pages per frame chunk
        std::size_t used;   // pages written per submit (two submits a frame)
    };
    std::vector<Ring> rings;
    for (const auto& [chunk, used] : {std::pair<std::size_t, std::size_t>{256, 15},
                                      std::pair<std::size_t, std::size_t>{128, 6},
                                      std::pair<std::size_t, std::size_t>{128, 8}}) {
        // Rings are host-write-only: no page is GPU-writable.
        rings.push_back(Ring{Make(chunk * 3, std::vector<std::uint8_t>(chunk * 3, 0), random), chunk, used});
    }
    // 16 pages of mixed data: pages 4..11 belong to a buffer whose usage lets
    // the GPU write; the game touches pages 4 and 5 every frame.
    std::vector<std::uint8_t> gpu(16, 0);
    for (std::size_t p = 4; p < 12; ++p) {
        gpu[p] = 1;
    }
    Region mixed = Make(16, gpu, random);

    std::vector<Region*> all;
    for (auto& ring : rings) {
        all.push_back(&ring.region);
    }
    all.push_back(&mixed);

    // Two rounds to settle (every page starts stale), the third is measured.
    constexpr int kFrames = 302;  // 604 submits, about 5 s of Subway
    std::size_t pushed = 0;
    // Bytes the guest wrote: the floor for what a push has to copy.
    std::size_t written = 0;
    auto start = std::chrono::steady_clock::now();
    volatile std::uint8_t sink = 0;
    for (int frame = 0; frame < 3 * kFrames; ++frame) {
        if (frame == 2 * kFrames) {
            sp::TakeCounters();
            pushed = 0;
            written = 0;
            start = std::chrono::steady_clock::now();
        }
        for (int submit = 0; submit < 2; ++submit) {
            for (auto& ring : rings) {
                const std::size_t from = (frame % 3) * ring.chunk + submit * ring.used;
                // Not every frame uses exactly as much.
                const std::size_t pages = ring.used - (random() % 3 == 0 ? 1 : 0);
                Fill(ring.region, from, pages, static_cast<unsigned>(frame));
                written += pages * size;
            }
            sink = sink + static_cast<std::uint8_t>(mixed.guest[4 * size]);
            mixed.guest[5 * size + 64] = static_cast<std::byte>(frame);
            written += size;
            for (Region* r : all) {
                pushed += sp::Push(r->slot);
            }
            if (readback) {
                mixed.other[4 * size + 8] = static_cast<std::byte>(frame);
            }
            for (int wait = 0; wait < 2; ++wait) {
                for (Region* r : all) {
                    sp::Expire(r->slot);
                }
            }
        }
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    const sp::Counters c = sp::TakeCounters();
    std::printf("replay (%s): %d submits; %.1f MiB pushed of %.1f MiB written; %llu write faults (+%llu ahead), "
                "%llu stale reads (+%llu ahead), %llu expired, %llu verified, %llu mprotects; %.2f ms, %.1f us a "
                "submit\n",
                readback ? "GPU writes the mixed pages" : "GPU never writes the mixed pages", kFrames * 2,
                static_cast<double>(pushed) / (1024.0 * 1024.0), static_cast<double>(written) / (1024.0 * 1024.0),
                static_cast<unsigned long long>(c.write_faults), static_cast<unsigned long long>(c.write_ahead),
                static_cast<unsigned long long>(c.stale_reads), static_cast<unsigned long long>(c.read_ahead),
                static_cast<unsigned long long>(c.expired), static_cast<unsigned long long>(c.verified),
                static_cast<unsigned long long>(c.protects), ms, ms * 1000.0 / (kFrames * 2));
    for (Region* r : all) {
        Drop(*r);
    }
}

}  // namespace

int main() {
    if (Model() != 0) {
        return 1;
    }
    Replay(false);
    Replay(true);
    return 0;
}
