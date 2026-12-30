#include "log/logger.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <mutex>
#include <thread>

#ifdef _WIN32
#  include <windows.h>
#endif

namespace terila::log {

    namespace {

        std::atomic<Level>          g_min_level{ Level::Info };
        std::atomic<std::uint32_t>  g_scope_mask{ 0xFFFFFFFFu };
        std::atomic<Level>          g_exit_on_level{ Level::Fatal };
        std::atomic<bool>           g_exit_enabled{ true };
        std::atomic<bool>           g_color{ true };
        std::atomic<TimestampFormat> g_timestamp{ TimestampFormat::Millis };

        // One fully formatted line, kept apart so the writer thread never formats; the
        // timestamp and the console colours belong to the moment the line was logged.
        struct Entry {
            std::string line;
            std::string console_line;
        };

        // The console is one stream shared by the writer and by a caller writing a
        // critical line, so both take this before they touch it.
        std::mutex                  g_console_mutex;
        std::mutex                  g_file_mutex;
        std::ofstream               g_file;
        bool                        g_initialized = false;

        std::mutex                  g_queue_mutex;
        std::condition_variable     g_queue_cv;
        std::deque<Entry>           g_queue;
        std::size_t                 g_queue_capacity = 10000;
        std::atomic<std::size_t>    g_queue_depth{ 0 };
        std::atomic<std::size_t>    g_dropped{ 0 };

        std::thread                 g_writer;
        std::atomic<bool>           g_writer_running{ false };
        std::atomic<bool>           g_writer_stop{ false };
        std::atomic<bool>           g_writer_paused{ false };

#ifdef _WIN32
        bool                        g_win_ansi = false;
#endif

        char lower(char c) noexcept {
            return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
        }

        void enable_windows_ansi() {
#ifdef _WIN32

            SetConsoleOutputCP(CP_UTF8);
            SetConsoleCP(CP_UTF8);
            HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
            if (h == INVALID_HANDLE_VALUE) return;
            DWORD mode = 0;
            if (!GetConsoleMode(h, &mode)) return;
            if (SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING)) {
                g_win_ansi = true;
            }
#endif
        }

        std::string_view level_color(Level lvl) {
            switch (lvl) {
            case Level::Trace:    return "\033[90m";
            case Level::Debug:    return "\033[36m";
            case Level::Info:     return "\033[32m";
            case Level::Warn:     return "\033[33m";
            case Level::Error:    return "\033[31m";
            case Level::Critical: return "\033[1;35m";
            case Level::Fatal:    return "\033[1;31m";
            case Level::Off:      break;
            }
            return "\033[0m";
        }

        std::string format_timestamp(TimestampFormat fmt) {
            using namespace std::chrono;
            if (fmt == TimestampFormat::None) return {};

            auto now = system_clock::now();
            auto epoch = now.time_since_epoch();
            auto epoch_ms = duration_cast<milliseconds>(epoch);
            auto ms_part = epoch_ms % 1000;

            auto tp_sec = time_point_cast<seconds>(now);
            auto tp_ms = time_point_cast<milliseconds>(now);
            auto tp_us = time_point_cast<microseconds>(now);
            auto tp_ns = time_point_cast<nanoseconds>(now);

            switch (fmt) {
            case TimestampFormat::Seconds:
                return std::format("{:%H:%M:%S}", tp_sec);
            case TimestampFormat::Millis:
                return std::format("{:%H:%M:%S}.{:03}", tp_sec, ms_part.count());
            case TimestampFormat::Micros: {
                auto us_part = duration_cast<microseconds>(epoch) % 1000000;
                return std::format("{:%H:%M:%S}.{:06}", tp_sec, us_part.count());
            }
            case TimestampFormat::Nanos: {
                auto ns_part = duration_cast<nanoseconds>(epoch) % 1000000000;
                return std::format("{:%H:%M:%S}.{:09}", tp_sec, ns_part.count());
            }
            case TimestampFormat::Date:
                return std::format("{:%Y-%m-%d %H:%M:%S}.{:03}", tp_sec, ms_part.count());
            case TimestampFormat::Unix:
                return std::format("{}.{:03}", epoch_ms.count() / 1000, epoch_ms.count() % 1000);
            case TimestampFormat::None:
                return {};
            }
            return {};
        }

        // The two sinks of one line. Called from the writer thread and, for a line that may
        // not be deferred, from the caller. flush=false lets the writer batch a whole queue
        // pass into one flush per sink instead of one per line.
        void write_now(const Entry& entry, bool flush = true) {
            {
                std::lock_guard<std::mutex> lock(g_console_mutex);
                std::fwrite(entry.console_line.data(), 1, entry.console_line.size(), stdout);
                if (flush) {
                    // Flush every line so nothing is lost when the process is killed.
                    std::fflush(stdout);
                }
            }

            std::lock_guard<std::mutex> lock(g_file_mutex);
            if (g_file.is_open()) {
                g_file.write(entry.line.data(), static_cast<std::streamsize>(entry.line.size()));
                if (flush) {
                    g_file.flush();
                }
            }
        }

        void flush_sinks() {
            {
                std::lock_guard<std::mutex> lock(g_console_mutex);
                std::fflush(stdout);
            }
            std::lock_guard<std::mutex> lock(g_file_mutex);
            if (g_file.is_open()) {
                g_file.flush();
            }
        }

        void enqueue(Entry entry) {
            bool queued = false;
            {
                std::lock_guard<std::mutex> lock(g_queue_mutex);
                // A writer that stopped between the check in write() and this point leaves
                // nobody to drain the queue, so the line is written here instead of lost.
                if (g_writer_running.load()) {
                    // A full queue drops its oldest line: the newest lines are the ones that
                    // explain what the server is doing now, and a burst must never hold the
                    // thread that is serving players.
                    if (g_queue.size() >= g_queue_capacity) {
                        g_queue.pop_front();
                        g_dropped.fetch_add(1, std::memory_order_relaxed);
                    }
                    g_queue.push_back(std::move(entry));
                    g_queue_depth.store(g_queue.size(), std::memory_order_relaxed);
                    queued = true;
                }
            }

            if (queued) {
                g_queue_cv.notify_one();
                return;
            }
            write_now(entry);
        }

        void writer_loop() {
            std::unique_lock<std::mutex> lock(g_queue_mutex);
            for (;;) {
                g_queue_cv.wait(lock, [] {
                    return g_writer_stop.load() ||
                        (!g_writer_paused.load() && !g_queue.empty());
                });

                if (g_queue.empty()) {
                    if (g_writer_stop.load()) return;
                    continue;
                }

                // One batch per pass: the lock is released for the writes, so the threads
                // that log keep filling the queue while this thread touches the disk.
                std::deque<Entry> batch;
                batch.swap(g_queue);
                g_queue_depth.store(0, std::memory_order_relaxed);
                lock.unlock();

                for (const auto& entry : batch) {
                    write_now(entry, false);
                }
                // One flush per batch keeps the crash-safety guarantee without paying a
                // syscall per line.
                flush_sinks();

                lock.lock();
            }
        }

        // A program that exits without terila::log::shutdown still gets its queued lines,
        // and a joinable thread never reaches its destructor.
        struct WriterGuard {
            ~WriterGuard() {
                if (g_writer.joinable()) {
                    {
                        std::lock_guard<std::mutex> lock(g_queue_mutex);
                        g_writer_paused.store(false);
                        g_writer_stop.store(true);
                    }
                    g_queue_cv.notify_all();
                    g_writer.join();
                }
            }
        } g_writer_guard;

    } // namespace

    void init(const Config& cfg) {
        // A second init replaces the first one's writer instead of leaving two of them
        // appending to the same file.
        shutdown();

        g_min_level.store(cfg.min_level);
        g_scope_mask.store(cfg.scope_mask);
        g_exit_on_level.store(cfg.exit_on_level);
        g_exit_enabled.store(cfg.exit_enabled);
        g_timestamp.store(cfg.timestamp);
        g_color.store(cfg.color_enabled);

        if (cfg.color_enabled) enable_windows_ansi();

        {
            std::lock_guard<std::mutex> lock(g_file_mutex);
            if (g_file.is_open()) {
                g_file.close();
            }

            if (!cfg.file_path.empty()) {
                g_file.open(cfg.file_path, std::ios::out | std::ios::app);
                if (!g_file) {
                    std::fprintf(stderr, "[CRITICAL] [LOGGER] cannot open log file: %s — "
                        "console logging continues, the disk log is gone\n", cfg.file_path.c_str());
                }
            }
        }

        {
            std::lock_guard<std::mutex> lock(g_queue_mutex);
            g_queue.clear();
            g_queue_capacity = std::max<std::size_t>(1, cfg.queue_capacity);
            g_queue_depth.store(0, std::memory_order_relaxed);
            g_dropped.store(0, std::memory_order_relaxed);
        }

        g_initialized = true;
        g_writer_stop.store(false);
        g_writer_paused.store(false);
        g_writer = std::thread(writer_loop);
        g_writer_running.store(true);
    }

    void shutdown() {
        if (g_writer_running.exchange(false)) {
            {
                std::lock_guard<std::mutex> lock(g_queue_mutex);
                g_writer_paused.store(false);
                g_writer_stop.store(true);
            }
            g_queue_cv.notify_all();
            if (g_writer.joinable()) {
                g_writer.join();
            }
        }

        std::lock_guard<std::mutex> lock(g_file_mutex);
        if (g_file.is_open()) {
            g_file.flush();
            g_file.close();
        }
        g_initialized = false;
    }

    void set_level(Level lvl) {
        g_min_level.store(lvl);
    }

    void set_scope(Scope sc, bool enabled) {
        auto mask = g_scope_mask.load();
        const auto bit = 1u << static_cast<std::uint32_t>(sc);
        mask = enabled ? (mask | bit) : (mask & ~bit);
        g_scope_mask.store(mask);
    }

    void set_file(const std::string& path) {
        std::lock_guard<std::mutex> lock(g_file_mutex);
        if (g_file.is_open()) g_file.close();
        if (!path.empty()) {
            g_file.open(path, std::ios::out | std::ios::app);
        }
    }

    void set_color(bool enabled) {
        g_color.store(enabled);
        if (enabled) enable_windows_ansi();
    }

    bool is_enabled(Level lvl, Scope sc) noexcept {
        if (lvl < g_min_level.load(std::memory_order_relaxed)) return false;
        auto mask = g_scope_mask.load(std::memory_order_relaxed);
        return (mask & (1u << static_cast<std::uint32_t>(sc))) != 0;
    }

    void write(Level lvl, Scope sc, std::string_view msg) {
        if (!is_enabled(lvl, sc)) return;

        std::string ts = format_timestamp(g_timestamp.load());
        bool color = g_color.load();

        std::string level_part;
        level_part += '[';
        level_part += level_name(lvl);
        level_part += "] ";

        Entry entry;
        entry.line.reserve(ts.size() + msg.size() + 64);
        entry.line += '[';  entry.line += ts;                  entry.line += "] ";
        entry.line += level_part;
        entry.line += '[';  entry.line += scope_name(sc);      entry.line += "] ";
        entry.line += msg;
        entry.line += '\n';

        if (color) {
            entry.console_line.reserve(entry.line.size() + 16);
            entry.console_line += '[';  entry.console_line += ts;  entry.console_line += "] ";
            entry.console_line += level_color(lvl);
            entry.console_line += level_part;
            entry.console_line += "\033[0m";
            entry.console_line += '[';  entry.console_line += scope_name(sc);  entry.console_line += "] ";
            entry.console_line += msg;
            entry.console_line += '\n';
        }
        else {
            entry.console_line = entry.line;
        }

        const bool exit_trigger = g_exit_enabled.load() && lvl >= g_exit_on_level.load();

        // A line that ends the process, and every critical one, is written before the
        // caller returns: the queue may not survive the exit, and the last lines are the
        // ones a crash report is read for.
        if (exit_trigger || lvl >= Level::Critical || !g_writer_running.load()) {
            write_now(entry);
            if (exit_trigger) {
                std::exit(7);
            }
            return;
        }

        enqueue(std::move(entry));
    }

    void write_unexpected(std::string_view reason) noexcept {
        std::fprintf(stderr, "\n[UNEXPECTED] %.*s\n",
            static_cast<int>(reason.size()), reason.data());
        std::fflush(stderr);
        std::abort();
    }

    namespace detail {

        void set_writer_paused(bool paused) {
            g_writer_paused.store(paused);
            if (!paused) {
                g_queue_cv.notify_one();
            }
        }

        std::size_t pending_entries() noexcept {
            return g_queue_depth.load(std::memory_order_relaxed);
        }

        std::size_t dropped_entries() noexcept {
            return g_dropped.load(std::memory_order_relaxed);
        }

    } // namespace detail

} // namespace terila::log
