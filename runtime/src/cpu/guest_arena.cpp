// Modified for Throwback32: MappedRanges(); the host page helper is HostPageSize so it does not hide the PageSize() member; guest pages are tracked at 4 KiB on every host page size; DeviceFacts logs the phone once; ShowFile and FindPastFile for shared views longer than their file.
#include "armbat/guest_arena.h"

#include <fcntl.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

#include "armbat/log.h"

namespace armbat {
namespace {

std::uint64_t HostPageSize() {
    static const std::uint64_t page_size = static_cast<std::uint64_t>(sysconf(_SC_PAGESIZE));
    return page_size;
}

constexpr std::uint64_t PageDown(std::uint64_t value, std::uint64_t page) { return value & ~(page - 1); }
constexpr std::uint64_t PageUp(std::uint64_t value, std::uint64_t page) {
    return (value + page - 1) & ~(page - 1);
}

// First bytes of a small kernel file, "" when it cannot be read.
std::string FirstLine(const char* path) {
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return {};
    }
    char text[64];
    const ssize_t length = ::read(fd, text, sizeof(text));
    ::close(fd);
    std::string line(text, length > 0 ? static_cast<std::size_t>(length) : 0);
    return line.substr(0, line.find('\n'));
}

// What differs between phones and matters here, once per process: a report
// from a phone nobody here has then says which kernel and cores it ran on, and
// names the two things that stop every game.
void DeviceFacts(const std::byte* base, std::uint64_t page_size) {
    // 32-bit bionic keeps 16 bits of a mutex owner's thread id
    // (bionic docs/32-bit-abi.md), so larger ids hang in pthread_mutex_lock.
    const long tid = ::syscall(SYS_gettid);
    const std::string pid_max = FirstLine("/proc/sys/kernel/pid_max");
    ARMBAT_LOG_INFO("Armbat", "device: page %llu, arena at %p, tid %ld, pid_max %s, hwcap 0x%lx hwcap2 0x%lx",
                    static_cast<unsigned long long>(page_size), static_cast<const void*>(base), tid,
                    pid_max.empty() ? "unreadable" : pid_max.c_str(), ::getauxval(AT_HWCAP),
                    ::getauxval(AT_HWCAP2));
    if (tid > 0xffff || std::strtol(pid_max.c_str(), nullptr, 10) > 0x10000) {
        ARMBAT_LOG_WARN("Armbat",
                        "device: thread ids can pass 65535 here (tid %ld, pid_max %s); a guest thread with "
                        "such an id hangs in its first recursive or error-checking mutex",
                        tid, pid_max.empty() ? "unreadable" : pid_max.c_str());
    }
    // The JIT writes and runs its code in one mapping.
    void* const code = ::mmap(nullptr, static_cast<std::size_t>(page_size), PROT_READ | PROT_WRITE | PROT_EXEC,
                              MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED) {
        ARMBAT_LOG_ERROR("Armbat",
                         "device: writable and executable memory refused (%s): the JIT cannot run here",
                         std::strerror(errno));
    } else {
        ::munmap(code, static_cast<std::size_t>(page_size));
    }
#if defined(__aarch64__)
    // PR_SVE_GET_VL, PR_SME_GET_VL: bytes in the low 16 bits, negative without
    // the extension. PR_GET_TAGGED_ADDR_CTRL: bits 1 and 2 are memory tagging
    // with synchronous and asynchronous faults.
    const int sve = ::prctl(51, 0, 0, 0, 0);
    const int sme = ::prctl(64, 0, 0, 0, 0);
    const int tagging = ::prctl(56, 0, 0, 0, 0);
    std::string cores;
    for (int cpu = 0; cpu < 16; ++cpu) {
        char path[96];
        std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/regs/identification/midr_el1", cpu);
        const std::string midr = FirstLine(path);
        std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpu_capacity", cpu);
        const std::string capacity = FirstLine(path);
        if (midr.empty() && capacity.empty()) {
            break;
        }
        const unsigned long id = std::strtoul(midr.c_str(), nullptr, 16);
        char core[48];
        std::snprintf(core, sizeof(core), " %02lx/%03lx@%s", (id >> 24) & 0xff, (id >> 4) & 0xfff,
                      capacity.empty() ? "?" : capacity.c_str());
        cores += core;
    }
    ARMBAT_LOG_INFO("Armbat", "device: sve %d bytes, sme %d bytes, tagged addresses %d%s, cores (maker/part@capacity)%s",
                    sve < 0 ? 0 : sve & 0xffff, sme < 0 ? 0 : sme & 0xffff, tagging,
                    tagging > 0 && (tagging & 6) != 0 ? " (memory tagging on)" : "",
                    cores.empty() ? " unreadable" : cores.c_str());
#endif
}

}  // namespace

GuestArena::GuestArena(std::uint64_t size, std::uint64_t host_page_size)
    : size_(size), page_size_(host_page_size != 0 ? host_page_size : HostPageSize()) {
    void* p = mmap(nullptr, static_cast<std::size_t>(size), PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
        error_ = strerror(errno);
        ARMBAT_LOG_ERROR("Armbat", "device: no %llu MiB of address space for the guest: %s",
                         static_cast<unsigned long long>(size >> 20), error_);
        return;
    }
    base_ = static_cast<std::byte*>(p);
    // One byte per guest page, all clear: nothing is committed yet.
    pages_ = std::make_unique<std::atomic<std::uint8_t>[]>(
        static_cast<std::size_t>(size_ / kGuestPageSize));
    for (std::size_t i = 0; i < size_ / kGuestPageSize; ++i) {
        pages_[i].store(0, std::memory_order_relaxed);
    }
    error_ = nullptr;
    static std::once_flag told;
    std::call_once(told, DeviceFacts, base_, page_size_);
}

GuestArena::~GuestArena() {
    if (base_ != nullptr) {
        munmap(base_, static_cast<std::size_t>(size_));
    }
}

bool GuestArena::AnyPageMapped(std::uint64_t start, std::uint64_t end) const {
    for (std::uint64_t index = start / kGuestPageSize; index < end / kGuestPageSize; ++index) {
        if ((pages_[index].load(std::memory_order_relaxed) & kMapped) != 0) {
            return true;
        }
    }
    return false;
}

bool GuestArena::Map(std::uint32_t addr, std::uint64_t len) {
    if (!Ok() || len == 0) {
        return false;
    }

    const std::uint64_t start = PageDown(addr, kGuestPageSize);
    const std::uint64_t end = PageUp(static_cast<std::uint64_t>(addr) + len, kGuestPageSize);
    if (end > size_) {
        return false;
    }

    std::unique_lock host_lock(host_page_mutex_, std::defer_lock);
    if (page_size_ > kGuestPageSize) {
        host_lock.lock();
    }
    const std::uint64_t open_start = PageDown(start, page_size_);
    const std::uint64_t open_end = std::min(PageUp(end, page_size_), size_);
    if (mprotect(base_ + open_start, static_cast<std::size_t>(open_end - open_start),
                 PROT_READ | PROT_WRITE) != 0) {
        return false;
    }
    // Announced after the protection changed: a reader that sees a page as
    // mapped must be able to touch it.
    for (std::uint64_t index = start / kGuestPageSize; index < end / kGuestPageSize; ++index) {
        const std::uint8_t file = pages_[index].load(std::memory_order_relaxed) & kFile;
        pages_[index].store(file | kMapped | kUsed, std::memory_order_release);
    }
    // The rest of the opened host pages can be written by guest code too.
    for (std::uint64_t index = open_start / kGuestPageSize; index < start / kGuestPageSize; ++index) {
        pages_[index].fetch_or(kUsed, std::memory_order_relaxed);
    }
    for (std::uint64_t index = end / kGuestPageSize; index < open_end / kGuestPageSize; ++index) {
        pages_[index].fetch_or(kUsed, std::memory_order_relaxed);
    }
    {
        const std::unique_lock lock(ranges_mutex_);
        // Ranges almost always arrive in increasing order (an image is mapped
        // front to back), so the common case is an append or an extension of the
        // last range. Sorting every range on every map made a loader's many
        // small mappings quadratic.
        const std::uint64_t last_end =
            mapped_.empty() ? 0 : mapped_.back().first + mapped_.back().second;
        if (mapped_.empty() || start > last_end) {
            mapped_.emplace_back(start, end - start);
        } else if (start >= mapped_.back().first) {
            if (end > last_end) {
                mapped_.back().second = end - mapped_.back().first;
            }
        } else {
            mapped_.emplace_back(start, end - start);
            Normalize();
        }
    }
    return true;
}

bool GuestArena::Unmap(std::uint32_t addr, std::uint64_t len) {
    if (!Ok() || len == 0) {
        return false;
    }

    const std::uint64_t start = PageDown(addr, kGuestPageSize);
    const std::uint64_t end = PageUp(static_cast<std::uint64_t>(addr) + len, kGuestPageSize);
    if (end > size_) {
        return false;
    }

    std::unique_lock host_lock(host_page_mutex_, std::defer_lock);
    if (page_size_ > kGuestPageSize) {
        host_lock.lock();
    }
    // Withdrawn before the protection changes, so no reader is told a page is
    // usable while it is already PROT_NONE.
    for (std::uint64_t index = start / kGuestPageSize; index < end / kGuestPageSize; ++index) {
        if (const std::uint8_t old = pages_[index].load(std::memory_order_relaxed); old != 0) {
            pages_[index].store((old & kFile) | kUsed, std::memory_order_release);
        }
    }
    // The host pages at either end stay open while a guest page outside the
    // range still lives in them.
    std::uint64_t close_start = PageDown(start, page_size_);
    std::uint64_t close_end = std::min(PageUp(end, page_size_), size_);
    if (AnyPageMapped(close_start, start)) {
        close_start += page_size_;
    }
    if (AnyPageMapped(end, close_end)) {
        close_end = PageDown(end, page_size_);
    }
    if (close_start < close_end &&
        mprotect(base_ + close_start, static_cast<std::size_t>(close_end - close_start), PROT_NONE) != 0) {
        return false;
    }

    std::vector<std::pair<std::uint64_t, std::uint64_t>> kept;
    {
        const std::unique_lock lock(ranges_mutex_);
        kept.reserve(mapped_.size() + 1);
        for (const auto& [range_start, range_len] : mapped_) {
            const std::uint64_t range_end = range_start + range_len;
            if (range_end <= start || range_start >= end) {
                kept.emplace_back(range_start, range_len);
                continue;
            }
            if (range_start < start) {
                kept.emplace_back(range_start, start - range_start);
            }
            if (range_end > end) {
                kept.emplace_back(end, range_end - end);
            }
        }
        mapped_.swap(kept);
    }
    return true;
}

std::pair<std::uint64_t, std::uint64_t> GuestArena::UsedPages(std::uint64_t start, std::uint64_t end) const {
    std::uint64_t first = start / kGuestPageSize;
    std::uint64_t last = end / kGuestPageSize;
    while (first < last && (pages_[first].load(std::memory_order_relaxed) & kUsed) == 0) {
        ++first;
    }
    if (first == last) {
        return {0, 0};
    }
    while ((pages_[last - 1].load(std::memory_order_relaxed) & kUsed) == 0) {
        --last;
    }
    return {first * kGuestPageSize, last * kGuestPageSize};
}

bool GuestArena::GiveBack(std::uint64_t start, std::uint64_t end, bool replaced) {
    std::unique_lock host_lock(host_page_mutex_, std::defer_lock);
    if (page_size_ > kGuestPageSize) {
        host_lock.lock();
    }
    // The pages are PROT_NONE by now, so no late write of the guest can land
    // between the kernel's zeroes and the marks. Only a host page of several
    // guest pages can have been opened again by another thread.
    if ((page_size_ > kGuestPageSize && AnyPageMapped(start, end)) ||
        (!replaced && ::madvise(base_ + start, static_cast<std::size_t>(end - start), MADV_DONTNEED) != 0)) {
        return false;
    }
    for (std::uint64_t index = start / kGuestPageSize; index < end / kGuestPageSize; ++index) {
        pages_[index].store(0, std::memory_order_relaxed);
    }
    return true;
}

void GuestArena::ShowFile(std::uint64_t start, std::uint64_t end, bool file) {
    for (std::uint64_t index = start / kGuestPageSize; index < end / kGuestPageSize; ++index) {
        if (file) {
            pages_[index].fetch_or(kFile, std::memory_order_relaxed);
        } else {
            pages_[index].fetch_and(static_cast<std::uint8_t>(~kFile), std::memory_order_relaxed);
        }
    }
}

bool GuestArena::FindPastFile(std::uint32_t addr, std::uint32_t len, std::uint32_t* at) const {
    const int before = errno;
    bool past = false;
    const std::uint64_t end = static_cast<std::uint64_t>(addr) + len;
    for (std::uint64_t point = addr; point < end && !past;
         point = PageDown(point, kGuestPageSize) + kGuestPageSize) {
        if ((pages_[point / kGuestPageSize].load(std::memory_order_relaxed) & kFile) == 0) {
            continue;
        }
        // The kernel's own copy of a byte: EFAULT where a load here is SIGBUS.
        // Any other failure says nothing about the page.
        char byte = 0;
        const iovec here{&byte, 1};
        const iovec there{base_ + point, 1};
        if (::process_vm_readv(::getpid(), &here, 1, &there, 1, 0) < 0 && errno == EFAULT) {
            past = true;
            if (at != nullptr) {
                *at = static_cast<std::uint32_t>(point);
            }
        }
    }
    errno = before;
    return past;
}

std::uint64_t GuestArena::MappedEnd(std::uint32_t addr) const {
    const std::uint64_t point = addr;
    if (point >= size_) {
        return 0;
    }
    const std::shared_lock lock(ranges_mutex_);
    auto range = std::upper_bound(mapped_.begin(), mapped_.end(), point,
                                  [](std::uint64_t value,
                                     const std::pair<std::uint64_t, std::uint64_t>& candidate) {
                                      return value < candidate.first;
                                  });
    if (range == mapped_.begin()) {
        return 0;
    }
    --range;
    const std::uint64_t end = range->first + range->second;
    return point < end ? end : 0;
}

void GuestArena::Normalize() {
    if (mapped_.size() < 2) {
        return;
    }

    std::sort(mapped_.begin(), mapped_.end());
    std::vector<std::pair<std::uint64_t, std::uint64_t>> merged;
    merged.reserve(mapped_.size());
    for (const auto& [start, length] : mapped_) {
        if (!merged.empty() && start <= merged.back().first + merged.back().second) {
            const std::uint64_t end = start + length;
            const std::uint64_t merged_end = merged.back().first + merged.back().second;
            if (end > merged_end) {
                merged.back().second = end - merged.back().first;
            }
        } else {
            merged.emplace_back(start, length);
        }
    }
    mapped_.swap(merged);
}

std::vector<std::pair<std::uint64_t, std::uint64_t>> GuestArena::MappedRanges() const {
    const std::shared_lock lock(ranges_mutex_);
    return mapped_;
}

}  // namespace armbat
