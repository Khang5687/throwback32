/* Throwback32 file, GPL-3.0-or-later; see LICENSE.
 *
 * The loader of the commit the speed work started from (4ffb9d8), beside today's
 * in one program: start_loader.cpp and that commit's Dynarmic are compiled with
 * their namespace Dynarmic renamed, and this is all the bench sees of them.
 */

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace start_loader {

/// The guest's memory, and which of its pages are there.
void SetGuest(std::uint8_t* arena, const std::vector<std::atomic<std::uint8_t>>& pages);

/// Blocks translated so far.
std::uint64_t Translated();

/// The blocks all threads of one launch share, with their saved file.
class Store {
public:
    virtual ~Store() = default;
    struct Block {
        std::uint32_t end_pc;
        std::uint32_t code_bytes;
    };
    /// What the file holds for a block; nothing when it was never saved.
    virtual std::optional<Block> Saved(std::uint64_t descriptor) const = 0;
};
std::shared_ptr<Store> Open(const std::string& file);

/// One guest thread's translator.
class Thread {
public:
    virtual ~Thread() = default;
    /// Asks for each block; `entries` gets where its code is.
    virtual void GetAll(std::span<const std::uint64_t> trace, std::vector<std::byte*>& entries) = 0;
    /// The guest flushes its code there.
    virtual void Flush(std::uint32_t at, std::uint32_t size) = 0;
};
std::unique_ptr<Thread> NewThread(const std::shared_ptr<Store>& store);

}  // namespace start_loader
