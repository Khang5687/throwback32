// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// The runtime's log (runtime/src/runtime/log.cpp). Its file is a FIFO that this
// test reads or leaves full, so the writer thread is held up on purpose and not
// by luck. Each case is a process of its own: a log starts once.
//   - every record comes out whole, in order, and the newest ones read back
//     from memory are the same lines;
//   - records dropped while the disk stood still are counted, and the log goes
//     on after that (c9685e3: a dropped record left a hole the writer waited
//     at for ever);
//   - a start keeps the last four files of its own name and touches no other
//     (b8888fe: two processes shifted each other's).
#include "property.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <poll.h>
#include <pthread.h>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "armbat/log.h"

namespace {

using armbat::LogLevel;

std::string g_folder;

// What `body` returns, run in a child process.
std::string InChild(const std::function<std::string()>& body) {
    int ends[2];
    if (::pipe(ends) != 0) {
        return "no pipe";
    }
    const pid_t child = ::fork();
    if (child == 0) {
        ::close(ends[0]);
        const std::string broke = body();
        (void)!::write(ends[1], broke.data(), std::min<std::size_t>(broke.size(), 4000));
        ::_exit(0);
    }
    ::close(ends[1]);
    std::string broke;
    char part[4096];
    for (ssize_t got; (got = ::read(ends[0], part, sizeof part)) > 0;) {
        broke.append(part, static_cast<std::size_t>(got));
    }
    ::close(ends[0]);
    int status = 0;
    ::waitpid(child, &status, 0);
    return WIFEXITED(status) ? broke : "the process died of signal " + std::to_string(WTERMSIG(status));
}

// Reads the FIFO while the gate is open.
class Reader {
public:
    explicit Reader(int fd) : fd_(fd), thread_([this] { Loop(); }) {}
    ~Reader() {
        gate_ = true;
        stop_ = true;
        thread_.join();
    }
    void Gate(bool open) { gate_ = open; }
    // The whole lines read once one of them contains `mark`; false after ten seconds.
    bool WaitFor(const std::string& mark) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        std::size_t from = 0;
        while (std::chrono::steady_clock::now() < end) {
            {
                const std::lock_guard lock(mutex_);
                const std::size_t at = text_.find(mark, from);
                if (at != std::string::npos && text_.find('\n', at) != std::string::npos) {
                    return true;
                }
                from = text_.size() > mark.size() ? text_.size() - mark.size() : 0;
            }
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        return false;
    }
    std::vector<std::string> Lines() {
        const std::lock_guard lock(mutex_);
        std::vector<std::string> lines;
        std::istringstream in(text_);
        for (std::string line; std::getline(in, line);) {
            lines.push_back(line);
        }
        return lines;
    }

private:
    void Loop() {
        char part[65536];
        while (!stop_) {
            pollfd ready{fd_, POLLIN, 0};
            if (!gate_ || ::poll(&ready, 1, 1) <= 0) {
                if (!gate_) {
                    std::this_thread::sleep_for(std::chrono::microseconds(200));
                }
                continue;
            }
            const ssize_t got = ::read(fd_, part, sizeof part);
            if (got > 0) {
                const std::lock_guard lock(mutex_);
                text_.append(part, static_cast<std::size_t>(got));
            }
        }
    }
    int fd_;
    std::atomic<bool> gate_{true};
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    std::string text_;
    std::thread thread_;
};

// The log on a FIFO of its own.
struct FifoLog {
    std::string folder;
    int fd = -1;
    FifoLog() {
        folder = g_folder + "/" + std::to_string(::getpid());
        std::filesystem::create_directories(folder);
        const std::string path = folder + "/ring.log";
        ::mkfifo(path.c_str(), 0600);
        fd = ::open(path.c_str(), O_RDWR | O_NONBLOCK);
        ::fcntl(fd, F_SETPIPE_SZ, 4096);
        armbat::LogStart(folder, "ring");
        armbat::LogSetLevels(LogLevel::Info, LogLevel::Off);
    }
    ~FifoLog() { std::filesystem::remove_all(folder); }
};

std::string AnyText(prop::Random& random, std::uint32_t most) {
    const std::uint32_t kind = random.Below(8);
    const std::uint32_t length = kind == 0 ? 0 : kind == 1 ? 890 + random.Below(12) : random.Below(most);
    std::string text(length, ' ');
    for (char& c : text) {
        c = static_cast<char>(32 + random.Below(224));
    }
    return text;
}

// A line as the log has it, after its 24 characters of time.
std::string Line(char level, const std::string& tag, const std::string& thread, const std::string& text) {
    const auto pad = [](std::string word, std::size_t limit, std::size_t width) {
        word.resize(std::min(word.size(), limit));
        word.resize(std::max(word.size(), width), ' ');
        return word;
    };
    return std::string(1, level) + "/" + pad(tag, 15, 10) + " tid=" + pad(std::to_string(::gettid()), 10, 5) + " " +
           pad(thread, 15, 10) + " " + text.substr(0, 895);
}

std::string* g_sunk = nullptr;

std::vector<std::string> LastLines(std::uint32_t count) {
    std::string text;
    g_sunk = &text;
    armbat::LogLastLines(count, [](const char* line, std::size_t length) { g_sunk->append(line, length); });
    std::vector<std::string> lines;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        lines.push_back(line);
    }
    return lines;
}

// The clock the log reads. time() is some milliseconds behind it, so a record
// made right after a full second would come from the future.
time_t Now() {
    timespec now{};
    ::clock_gettime(CLOCK_REALTIME, &now);
    return now.tv_sec;
}

// The time in front of a line lies between two clock readings.
bool TimeIsRight(const std::string& line, time_t from, time_t to) {
    tm local{};
    int millis = 0;
    if (std::sscanf(line.c_str(), "%4d-%2d-%2d %2d:%2d:%2d.%3d ", &local.tm_year, &local.tm_mon, &local.tm_mday,
                    &local.tm_hour, &local.tm_min, &local.tm_sec, &millis) != 7) {
        return false;
    }
    local.tm_year -= 1900;
    local.tm_mon -= 1;
    local.tm_isdst = -1;
    const time_t at = ::mktime(&local);
    return at >= from && at <= to;
}

std::string Records(prop::Random& random) {
    FifoLog log;
    Reader reader(log.fd);
    const time_t from = Now();
    std::string name = random.Chance(20) ? "" : AnyText(random, 16).substr(0, random.Below(16));
    if (name.empty()) {
        name = "T";
    }
    std::string broke;
    std::vector<std::string> expected;
    std::thread([&] {
        ::pthread_setname_np(::pthread_self(), name.c_str());
        const int batches = 1 + static_cast<int>(random.Below(4));
        for (int batch = 0; batch < batches && broke.empty(); ++batch) {
            // Never a whole ring ahead of the writer: nothing is dropped.
            const std::size_t enough = expected.size() + (random.Chance(30) ? 700 : 20) + random.Below(100);
            while (expected.size() < enough) {
                static const std::vector<const char*> kTags = {"Armbat", "a", "", "JniBridgeWithAName", "fifteen-letters", nullptr};
                const char* const tag = random.Pick(kTags);
                const auto level = static_cast<LogLevel>(random.Below(5));
                const char letter = "VDIWE"[static_cast<int>(level)];
                const std::string shown = tag == nullptr ? "-" : tag;
                const bool kept = level >= LogLevel::Info;
                std::string text = AnyText(random, 60);
                if (random.Chance(70)) {
                    armbat::LogWrite(level, tag, "%s", text.c_str());
                    if (kept) {
                        expected.push_back(Line(letter, shown, name, text));
                    }
                    continue;
                }
                // Text of several lines, some longer than a record.
                std::vector<std::string> pieces;
                const std::uint32_t lines = 1 + random.Below(4);
                text.clear();
                for (std::uint32_t i = 0; i < lines; ++i) {
                    std::string line = AnyText(random, random.Chance(10) ? 3000 : 60);
                    text += line + (i + 1 < lines || random.Chance(50) ? random.Chance(20) ? "\r\n" : "\n" : "");
                    for (std::size_t at = 0; at < line.size(); at += 895) {
                        pieces.push_back(line.substr(at, 895));
                    }
                }
                armbat::LogText(level, tag, text);
                for (const std::string& piece : pieces) {
                    if (kept) {
                        expected.push_back(Line(letter, shown, name, piece));
                    }
                }
            }
            const std::string mark = "mark " + std::to_string(batch) + " of " + std::to_string(::getpid());
            armbat::LogWrite(LogLevel::Error, "M", "%s", mark.c_str());
            expected.push_back(Line('E', "M", name, mark));
            const std::uint32_t asked = random.Chance(50) ? random.Below(40) : random.Below(1500);
            const std::vector<std::string> last = LastLines(asked);
            const std::size_t want = std::min<std::size_t>({asked, expected.size(), 1024});
            if (last.size() != want) {
                broke = "the last " + std::to_string(asked) + " lines of " + std::to_string(expected.size()) + " are " +
                        std::to_string(last.size());
            }
            for (std::size_t i = 0; i < want && broke.empty(); ++i) {
                if (last[i].size() < 24 || last[i].substr(24) != expected[expected.size() - want + i]) {
                    broke = "line " + std::to_string(i) + " of the last " + std::to_string(want) + " is \"" + last[i] +
                            "\", not \"" + expected[expected.size() - want + i] + "\"";
                }
            }
            if (broke.empty() && !reader.WaitFor(mark)) {
                broke = "a record never reached the file";
            }
        }
    }).join();
    if (!broke.empty()) {
        return broke;
    }
    const time_t to = Now();
    const std::vector<std::string> lines = reader.Lines();
    const std::size_t header = 3;
    if (lines.size() != header + expected.size()) {
        return "the file has " + std::to_string(lines.size() - header) + " records of " + std::to_string(expected.size());
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        if (lines[header + i].size() < 24 || lines[header + i].substr(24) != expected[i]) {
            return "record " + std::to_string(i) + " is \"" + lines[header + i] + "\", not \"" + expected[i] + "\"";
        }
        if (!TimeIsRight(lines[header + i], from, to)) {
            return "record " + std::to_string(i) + " has the wrong time: " + lines[header + i].substr(0, 24);
        }
    }
    return "";
}

// More records than the ring holds while the file takes none.
std::string Flood(prop::Random& random) {
    FifoLog log;
    Reader reader(log.fd);
    reader.Gate(false);
    const int threads = 1 + static_cast<int>(random.Below(3));
    const std::uint32_t each = (1600 + random.Below(1200)) / static_cast<std::uint32_t>(threads);
    const std::string filler(80 + random.Below(60), 'x');
    std::vector<std::thread> writers;
    for (int thread = 0; thread < threads; ++thread) {
        writers.emplace_back([&, thread] {
            for (std::uint32_t i = 0; i < each; ++i) {
                armbat::LogWrite(LogLevel::Info, "Flood", "<%d %u %s>", thread, i, filler.c_str());
            }
        });
    }
    for (std::thread& writer : writers) {
        writer.join();
    }
    // Each thread's records stay in their order, whole, wherever they are read.
    const auto check = [&](const std::vector<std::string>& lines, std::uint32_t* found, std::uint32_t* dropped) -> std::string {
        std::vector<long> last(static_cast<std::size_t>(threads), -1);
        for (const std::string& line : lines) {
            unsigned lost = 0;
            if (std::sscanf(line.c_str(), "log: dropped %u records", &lost) == 1) {
                *dropped += lost;
                continue;
            }
            const std::size_t at = line.find(" <");
            int thread = 0;
            unsigned number = 0;
            if (line.find("I/Flood ") != 24 || at == std::string::npos ||
                std::sscanf(line.c_str() + at, " <%d %u ", &thread, &number) != 2 || thread < 0 || thread >= threads ||
                line.substr(line.size() - filler.size() - 2) != " " + filler + ">") {
                return "a broken line: \"" + line + "\"";
            }
            if (static_cast<long>(number) <= last[static_cast<std::size_t>(thread)]) {
                return "record " + std::to_string(number) + " comes after record " +
                       std::to_string(last[static_cast<std::size_t>(thread)]);
            }
            last[static_cast<std::size_t>(thread)] = number;
            ++*found;
        }
        return "";
    };
    std::uint32_t found = 0;
    std::uint32_t dropped = 0;
    if (const std::string broke = check(LastLines(300), &found, &dropped); !broke.empty()) {
        return "read back while the file stands still: " + broke;
    }
    if (found != 300) {
        return "read back " + std::to_string(found) + " of the last 300 records";
    }
    reader.Gate(true);
    // There is room again: a record now is written, not dropped.
    std::uint32_t extra = 0;
    const std::string mark = "after the flood";
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (bool seen = false; !seen;) {
        ++extra;
        armbat::LogWrite(LogLevel::Info, "Mark", "%s", mark.c_str());
        armbat::LogFlush();
        for (const std::string& line : reader.Lines()) {
            seen = seen || line.find(mark) != std::string::npos;
        }
        if (!seen && std::chrono::steady_clock::now() > end) {
            return "nothing is logged any more after " + std::to_string(each * static_cast<std::uint32_t>(threads)) +
                   " records in one go";
        }
    }
    const std::string end_mark = "the very last";
    armbat::LogWrite(LogLevel::Info, "Mark", "%s", end_mark.c_str());
    if (!reader.WaitFor(end_mark)) {
        return "a record after the flood never came";
    }
    std::vector<std::string> lines;
    std::uint32_t marks = 0;
    const std::vector<std::string> all = reader.Lines();
    for (std::size_t i = 3; i < all.size(); ++i) {
        if (all[i].find("I/Mark ") == 24) {
            marks += all[i].find(mark) != std::string::npos ? 1 : 0;
        } else {
            lines.push_back(all[i]);
        }
    }
    found = dropped = 0;
    if (const std::string broke = check(lines, &found, &dropped); !broke.empty()) {
        return broke;
    }
    const std::uint32_t written = each * static_cast<std::uint32_t>(threads) + extra;
    if (dropped == 0) {
        return "nothing was dropped: this proves nothing";
    }
    if (found + marks + dropped != written) {
        return std::to_string(written) + " records, " + std::to_string(found + marks) + " in the file and " +
               std::to_string(dropped) + " counted as dropped";
    }
    return "";
}

// The files of earlier runs.
std::string Files(prop::Random& random) {
    const std::string folder = g_folder + "/files" + std::to_string(::getpid());
    std::filesystem::create_directories(folder);
    static const std::vector<std::string> kStems = {"current", "slot1", "slot2"};
    const std::string stem = random.Pick(kStems);
    std::map<std::string, std::string> model;
    for (const std::string& name : kStems) {
        for (int i = 0; i <= 4; ++i) {
            if (random.Chance(60)) {
                const std::string file = name + (i == 0 ? "" : "." + std::to_string(i)) + ".log";
                model[file] = random.Chance(15) ? "" : file + " of run " + std::to_string(random.Below(1000)) + "\n";
                std::ofstream(folder + "/" + file) << model[file];
            }
        }
    }
    armbat::LogStart(folder, stem);
    armbat::LogSetLevels(LogLevel::Info, LogLevel::Off);
    armbat::LogWrite(LogLevel::Info, "Mark", "this run");
    armbat::LogStop();
    const std::string now = stem + ".log";
    if (model.count(now) != 0 && !model[now].empty()) {
        model.erase(stem + ".4.log");
        for (int i = 3; i >= 0; --i) {
            const auto from = model.find(i == 0 ? now : stem + "." + std::to_string(i) + ".log");
            if (from != model.end()) {
                model[stem + "." + std::to_string(i + 1) + ".log"] = from->second;
                model.erase(from);
            }
        }
    }
    std::string broke;
    for (const auto& entry : std::filesystem::directory_iterator(folder)) {
        const std::string file = entry.path().filename();
        std::ostringstream text;
        text << std::ifstream(entry.path()).rdbuf();
        if (file == now) {
            if (text.str().find(" this run\n") == std::string::npos) {
                broke = "this run's record is not in " + file;
            }
        } else if (model.count(file) == 0) {
            broke = "there is a " + file + " that nobody wrote";
        } else if (model[file] != text.str()) {
            broke = file + " holds \"" + text.str() + "\", not \"" + model[file] + "\"";
        }
        model.erase(file);
    }
    model.erase(now);
    if (broke.empty() && !model.empty()) {
        broke = model.begin()->first + " is gone";
    }
    std::filesystem::remove_all(folder);
    return broke.empty() ? "" : "a log named " + stem + ": " + broke;
}

}  // namespace

int main(int argc, char** argv) {
    g_folder = std::string(argc > 1 ? argv[1] : "/tmp") + "/threads_log." + std::to_string(::getpid());
    prop::Check("log records come out whole and in order", 50,
                [](prop::Random& random) { return InChild([&] { return Records(random); }); });
    prop::Check("the log goes on after a flood", 8,
                [](prop::Random& random) { return InChild([&] { return Flood(random); }); });
    prop::Check("a start keeps the earlier logs", 60,
                [](prop::Random& random) { return InChild([&] { return Files(random); }); });
    std::filesystem::remove_all(g_folder);
    return prop::Finish();
}
