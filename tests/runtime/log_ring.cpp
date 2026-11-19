// Throwback32 file, GPL-3.0-or-later; see LICENSE.
//
// `tb32-log-ring <directory>`
//
// The log's record ring under a flood. Eight threads write far more records
// than the writer thread can take, so the ring fills and records are dropped;
// once the flood is over and the writer has caught up, a record written then
// must still reach the file. A dropped record used to leave its ring position
// claimed but never committed, and the writer waited at that position for the
// rest of the process: from the first drop on, every record was dropped
// (run154's Angry Birds log ends 13 s before its exit, in drop notes only).
//
// Writes <directory>/log-ring/current.log. Exit status 0 when the record after
// the flood is in the file; 1 when it is not, or when no flood managed to make
// the writer drop anything (the run then proves nothing).
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "armbat/log.h"

namespace {

constexpr int kThreads = 8;
constexpr int kRecordsPerThread = 50000;
constexpr int kRounds = 5;

std::string ReadFile(const std::string& path) {
    std::ifstream file(path);
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

void Flood(int round) {
    std::vector<std::thread> threads;
    for (int index = 0; index < kThreads; ++index) {
        threads.emplace_back([round, index] {
            for (int record = 0; record < kRecordsPerThread; ++record) {
                ARMBAT_LOG_INFO("Flood", "round %d thread %d record %d", round, index, record);
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: tb32-log-ring <directory>\n");
        return 2;
    }
    const std::string directory = std::string(argv[1]) + "/log-ring";
    if (!armbat::LogStart(directory)) {
        std::fprintf(stderr, "FAIL: the log did not start in %s\n", directory.c_str());
        return 1;
    }
    // The file only: a logcat mirror on the host is stderr, and the flood
    // would be the whole output.
    armbat::LogSetLevels(armbat::LogLevel::Info, armbat::LogLevel::Off);
    const std::string path = armbat::LogFilePath();

    bool dropped = false;
    for (int round = 0; round < kRounds && !dropped; ++round) {
        Flood(round);
        // Up to two seconds for the writer to take what was committed.
        armbat::LogFlush();
        dropped = ReadFile(path).find("records the writer could not keep up with") != std::string::npos;
    }
    // The writer has caught up, so the ring has room: this record is not
    // one the flood can explain away.
    const auto marker_start = std::chrono::steady_clock::now();
    ARMBAT_LOG_INFO("Marker", "after the flood");
    armbat::LogFlush();
    const auto flush_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - marker_start)
                              .count();
    armbat::LogStop();

    const std::string text = ReadFile(path);
    const bool marker = text.find("after the flood") != std::string::npos;
    std::printf("log ring: %s, records dropped: %s, record after the flood: %s, its flush %lld ms\n",
                path.c_str(), dropped ? "yes" : "no", marker ? "written" : "missing",
                static_cast<long long>(flush_ms));
    if (!dropped) {
        std::printf("FAIL: no flood made the writer drop a record; nothing was tested\n");
        return 1;
    }
    if (!marker) {
        std::printf("FAIL: the record written after the flood never reached the file\n");
        return 1;
    }
    std::printf("PASS\n");
    return 0;
}
