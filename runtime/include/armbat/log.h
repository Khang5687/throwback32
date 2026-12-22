// Modified for Throwback32: LogSwitch reads developer switches from <log directory>/switches; LogStart takes the file's stem; LogLastLines hands a fatal signal handler the newest records.
#pragma once

#include <cstdarg>
#include <cstdint>
#include <string>
#include <string_view>

namespace armbat {

// How loud a record is. The numbers match the Java side (ArmbatLog.kt) and the
// logger's own filter, so nothing has to translate between them.
enum class LogLevel : int {
    Trace = 0,
    Debug = 1,
    Info = 2,
    Warn = 3,
    Error = 4,
    Off = 5,
};

// Starts the asynchronous logger.
//
// A record is formatted on the calling thread and handed to a fixed-size
// lock-free queue; a writer thread drains it into `directory/<stem>.log` and
// mirrors it to logcat. Nothing blocks on the disk, and nothing allocates for
// the file: a call costs a timestamp and a vsnprintf.
//
// The directory is created when missing; `ARMBAT_LOG_DIR` is used when the
// caller passes an empty string. The stem is "current" unless a second process
// of the container (a guest service slot) logs beside the main one. Returns
// false when the file cannot be opened, in which case records still reach
// logcat, exactly as before.
bool LogStart(const std::string& directory, const std::string& stem = "current");

// Stops the writer thread after draining what is queued.
void LogStop();

// Both filters are independent on purpose: the file keeps everything worth
// reading later while logcat stays quiet enough to be usable over adb.
void LogSetLevels(LogLevel file, LogLevel logcat);
LogLevel LogFileLevel();
bool LogRunning();
std::string LogDirectory();
std::string LogFilePath();

// A developer switch by its property name (debug.armbat.*): the file
// <log directory>/switches/<name> -- its first word, or "1" when it is empty --
// else the system property, else "". The file is for runs that may not set
// system properties; it is read after LogStart, when the directory is known.
std::string LogSwitch(const char* name);

// The folder LogSwitch reads `switches` in, for a process that writes no log file (the root module's, where
// logcat has everything). LogStart sets it too.
void LogSwitchesFrom(const std::string& directory);

// One record. `format` follows printf; a record that does not fit is truncated.
void LogWrite(LogLevel level, const char* tag, const char* format, ...)
    __attribute__((format(printf, 3, 4)));
void LogWriteV(LogLevel level, const char* tag, const char* format, va_list args);

// Already-rendered text, typically a guest's stdout. Embedded newlines become
// separate records so one guest line stays one log line, and a line longer than
// a record is split instead of lost.
void LogText(LogLevel level, const char* tag, std::string_view text);

// Blocks until everything queued so far is in the file. Used right after a
// fault report: the process may not live long enough for the writer to catch up.
void LogFlush();

// Last-resort path for a fatal signal handler: async-signal-safe, no
// allocation, may be called from any thread.
void LogPanic(const char* text);

// Gives `sink` the newest records still in memory, oldest first, at most
// `lines` of them and as the file has them (newline included). Written records
// stay in the ring until a new one needs the slot, so this is the end of the
// log whether or not the writer thread got to it. Async-signal-safe as long as
// `sink` is.
void LogLastLines(std::uint32_t lines, void (*sink)(const char* line, std::size_t length));

// Android priorities, for the shims that receive them from the guest.
LogLevel LogLevelFromAndroid(int priority);

// Same as LogWrite, but takes an Android priority. Used where the priority is
// a value from the guest rather than a constant in this code.
void LogWriteAndroid(int priority, const char* tag, const char* format, ...)
    __attribute__((format(printf, 3, 4)));

}  // namespace armbat

// The names the container's code uses. A tag names the subsystem, so a reader
// can follow one part of the runtime without inverting a filter.
#define ARMBAT_LOG_VERBOSE(tag, ...) \
    ::armbat::LogWrite(::armbat::LogLevel::Trace, tag, __VA_ARGS__)
#define ARMBAT_LOG_DEBUG(tag, ...) \
    ::armbat::LogWrite(::armbat::LogLevel::Debug, tag, __VA_ARGS__)
#define ARMBAT_LOG_INFO(tag, ...) \
    ::armbat::LogWrite(::armbat::LogLevel::Info, tag, __VA_ARGS__)
#define ARMBAT_LOG_WARN(tag, ...) \
    ::armbat::LogWrite(::armbat::LogLevel::Warn, tag, __VA_ARGS__)
#define ARMBAT_LOG_ERROR(tag, ...) \
    ::armbat::LogWrite(::armbat::LogLevel::Error, tag, __VA_ARGS__)
#define ARMBAT_LOG_FATAL(tag, ...) \
    ::armbat::LogWrite(::armbat::LogLevel::Error, tag, __VA_ARGS__)

#define ARMBAT_LOG_TEXT(level, tag, text) ::armbat::LogText(level, tag, text)
