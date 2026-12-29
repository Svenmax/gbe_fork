#if defined(_WIN32) && !defined(__WINDOWS__)
#define __WINDOWS__ 1
#endif

#include "diag/gbe_diag_log.h"

#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef __WINDOWS__
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <unistd.h>
#include <sys/syscall.h>
#endif

namespace gbe {
namespace diag {

namespace {

struct ScopeRule {
    std::string pattern;
    bool exclude{};
};

struct LoggerState {
    std::mutex mtx;
    std::atomic<int> max_level{static_cast<int>(Level::Off)};
    std::atomic<bool> initialized{false};
    std::atomic<bool> has_scope_rules{false};
    FILE *file{nullptr};
    std::string active_path;
    std::string run_id;
    std::string cached_log_path_env;
    std::string cached_filter_env;
    std::vector<ScopeRule> allow_rules;
    std::vector<ScopeRule> deny_rules;
    std::chrono::steady_clock::time_point start_time{std::chrono::steady_clock::now()};
};

void FlushAtExit() noexcept {
    Flush();
}

// Intentional leaky singleton: prevents Static Destruction Order Fiasco (SIOF) when background
// worker threads or late C++ static destructors log during process shutdown / __cxa_finalize.
LoggerState &GetState() noexcept {
    static LoggerState *state = []() {
        auto *s = new LoggerState();
        std::atexit(&FlushAtExit);
        return s;
    }();
    return *state;
}

bool EqualsIgnoreCase(const char *a, const char *b) noexcept {
    if (!a || !b) return false;
    while (*a && *b) {
        if (std::tolower(static_cast<unsigned char>(*a)) !=
            std::tolower(static_cast<unsigned char>(*b))) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

bool IsEnvFlagEnabled(const char *val) noexcept {
    if (!val || !*val) return false;
    return EqualsIgnoreCase(val, "1") || EqualsIgnoreCase(val, "true") || EqualsIgnoreCase(val, "on");
}

Level ParseLevelString(const char *val, Level fallback) noexcept {
    if (!val || !*val) return fallback;
    if (EqualsIgnoreCase(val, "0") || EqualsIgnoreCase(val, "off") || EqualsIgnoreCase(val, "false") || EqualsIgnoreCase(val, "none"))
        return Level::Off;
    if (EqualsIgnoreCase(val, "error") || EqualsIgnoreCase(val, "err"))
        return Level::Error;
    if (EqualsIgnoreCase(val, "warn") || EqualsIgnoreCase(val, "warning"))
        return Level::Warn;
    if (EqualsIgnoreCase(val, "info"))
        return Level::Info;
    if (EqualsIgnoreCase(val, "1") || EqualsIgnoreCase(val, "on") || EqualsIgnoreCase(val, "true") || EqualsIgnoreCase(val, "debug"))
        return Level::Debug;
    if (EqualsIgnoreCase(val, "2") || EqualsIgnoreCase(val, "trace") || EqualsIgnoreCase(val, "all"))
        return Level::Trace;
    return fallback;
}

const char *LevelTag(Level level) noexcept {
    switch (level) {
        case Level::Error: return "ERR";
        case Level::Warn:  return "WRN";
        case Level::Info:  return "INF";
        case Level::Debug: return "DBG";
        case Level::Trace: return "TRC";
        default:           return "OFF";
    }
}

uint64_t CurrentThreadShortId() noexcept {
#ifdef __WINDOWS__
    return static_cast<uint64_t>(GetCurrentThreadId());
#elif defined(__linux__)
    return static_cast<uint64_t>(syscall(SYS_gettid));
#else
    return static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()) & 0xFFFFF);
#endif
}

uint64_t CurrentProcessId() noexcept {
#ifdef __WINDOWS__
    return static_cast<uint64_t>(GetCurrentProcessId());
#else
    return static_cast<uint64_t>(getpid());
#endif
}

uint64_t SplitMix64(uint64_t x) noexcept {
    x += 0x9E3779B97F4A7C15ULL;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ULL;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBULL;
    return x ^ (x >> 31);
}

uint32_t GenerateRunNumber(const void *salt_ptr) noexcept {
    static std::atomic<uint64_t> s_seq{0};
    const uint64_t t_steady = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const uint64_t t_sys = static_cast<uint64_t>(
        std::chrono::system_clock::now().time_since_epoch().count());
    const uint64_t pid = CurrentProcessId();
    const uint64_t tid = CurrentThreadShortId();
    const uint64_t addr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(salt_ptr));
    const uint64_t seq = s_seq.fetch_add(1, std::memory_order_relaxed) + 1ULL;

    uint64_t mix = SplitMix64(t_steady ^ SplitMix64(t_sys));
    mix = SplitMix64(mix ^ (pid << 16) ^ tid);
    mix = SplitMix64(mix ^ addr ^ (seq * 0xD6E8FEB86659FD93ULL));
    return static_cast<uint32_t>(10000000ULL + (mix % 90000000ULL));
}

void EnsureRunIdLocked(LoggerState &st) {
    if (!st.run_id.empty())
        return;
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%08u", GenerateRunNumber(&st));
    st.run_id = buf;
}

void ParseFilterRulesLocked(LoggerState &st, const std::string &raw) {
    st.allow_rules.clear();
    st.deny_rules.clear();

    // Default noise suppression matching legacy behavior unless Trace is enabled or explicit filter set.
    if (raw.empty()) {
        if (st.max_level.load(std::memory_order_relaxed) < static_cast<int>(Level::Trace)) {
            const char *default_noisy[] = {
                "GC_POLL", "GC_SEND", "GC_SEND_DOTA", "GC_CONFIG", "GC_INIT",
                "CREATE_INTERFACE", "NETSOCK_CTOR", "STEAM_USER_BLOGGEDON",
                "STEAM_USER_LOGONSTATE", "STEAM_USER_BCONNECTED"
            };
            for (const char *s : default_noisy) {
                st.deny_rules.push_back(ScopeRule{s, true});
            }
            st.has_scope_rules.store(true, std::memory_order_release);
        } else {
            st.has_scope_rules.store(false, std::memory_order_release);
        }
        return;
    }

    size_t pos = 0;
    while (pos < raw.size()) {
        size_t comma = raw.find(',', pos);
        std::string token = (comma == std::string::npos) ? raw.substr(pos) : raw.substr(pos, comma - pos);
        pos = (comma == std::string::npos) ? raw.size() : comma + 1;

        while (!token.empty() && std::isspace(static_cast<unsigned char>(token.front())))
            token.erase(token.begin());
        while (!token.empty() && std::isspace(static_cast<unsigned char>(token.back())))
            token.pop_back();
        if (token.empty()) continue;

        if (token == "*") {
            st.allow_rules.clear();
            st.deny_rules.clear();
            st.has_scope_rules.store(false, std::memory_order_release);
            return;
        }

        if (token[0] == '-' || token[0] == '!') {
            token.erase(token.begin());
            if (!token.empty())
                st.deny_rules.push_back(ScopeRule{token, true});
        } else {
            st.allow_rules.push_back(ScopeRule{token, false});
        }
    }

    st.has_scope_rules.store(!st.allow_rules.empty() || !st.deny_rules.empty(), std::memory_order_release);
}

bool CheckScopeAllowedLocked(const LoggerState &st, const char *scope) noexcept;

void OpenLogFileLocked(LoggerState &st) {
    if (st.file) return;

    EnsureRunIdLocked(st);
    char default_name_buf[64]{};
    std::snprintf(default_name_buf, sizeof(default_name_buf), "gbe_gc_debug_%s.log", st.run_id.c_str());
    const std::string default_filename(default_name_buf);

    std::vector<std::string> candidates;
    if (!st.cached_log_path_env.empty()) {
        candidates.emplace_back(st.cached_log_path_env);
    }

#ifdef __WINDOWS__
    candidates.emplace_back("C:\\Users\\Public\\" + default_filename);
    candidates.emplace_back(default_filename);
#else
    if (const char *xdg = std::getenv("XDG_RUNTIME_DIR"); xdg && *xdg) {
        candidates.emplace_back(std::string(xdg) + "/" + default_filename);
    }
    candidates.emplace_back("/tmp/" + default_filename);
    candidates.emplace_back(default_filename);
#endif

    for (const std::string &path : candidates) {
        FILE *f = std::fopen(path.c_str(), "a");
        if (f) {
#ifndef __WINDOWS__
            std::setvbuf(f, nullptr, _IOLBF, 4096);
#endif
            st.file = f;
            st.active_path = path;
            if (static_cast<int>(Level::Info) <= st.max_level.load(std::memory_order_relaxed) &&
                CheckScopeAllowedLocked(st, "DIAG_INIT")) {
                const double elapsed_sec = std::chrono::duration<double>(
                    std::chrono::steady_clock::now() - st.start_time).count();
                std::fprintf(
                    f,
                    "[+%09.3fs][p:%llu][t:%llu][INF][DIAG_INIT] log_opened run_id=%s pid=%llu path=%s\n",
                    elapsed_sec,
                    static_cast<unsigned long long>(CurrentProcessId()),
                    static_cast<unsigned long long>(CurrentThreadShortId()),
                    st.run_id.c_str(),
                    static_cast<unsigned long long>(CurrentProcessId()),
                    st.active_path.c_str());
#ifdef __WINDOWS__
                std::fflush(f);
#endif
            }
            return;
        }
    }
}

void InitializeFromEnvLocked(LoggerState &st) {
    EnsureRunIdLocked(st);
    const char *raw_log = std::getenv("GBE_LOG");
    const char *raw_path = std::getenv("GBE_LOG_PATH");
    const char *raw_filter = std::getenv("GBE_LOG_FILTER");
    const char *raw_trace_pkts = std::getenv("GBE_TRACE_PACKETS");

    st.cached_log_path_env = (raw_path && *raw_path) ? raw_path : "";
    st.cached_filter_env = (raw_filter && *raw_filter) ? raw_filter : "";

    // Opt-in by default: stay Off in normal gameplay unless GBE_LOG, GBE_LOG_PATH, or GBE_TRACE_PACKETS is set.
    const Level default_level =
        (!st.cached_log_path_env.empty() || IsEnvFlagEnabled(raw_trace_pkts)) ? Level::Debug : Level::Off;
    const Level env_level = ParseLevelString(raw_log, default_level);

    st.max_level.store(static_cast<int>(env_level), std::memory_order_relaxed);
    ParseFilterRulesLocked(st, st.cached_filter_env);
    if (env_level != Level::Off) {
        OpenLogFileLocked(st);
    }
    st.initialized.store(true, std::memory_order_release);
}

void EnsureInitialized() noexcept {
    LoggerState &st = GetState();
    if (st.initialized.load(std::memory_order_acquire))
        return;

    std::lock_guard<std::mutex> lock(st.mtx);
    if (st.initialized.load(std::memory_order_relaxed))
        return;
    InitializeFromEnvLocked(st);
}

bool MatchesPattern(const std::string &pattern, const char *scope) noexcept {
    if (!scope) return false;
    if (!pattern.empty() && pattern.back() == '*') {
        return std::strncmp(scope, pattern.c_str(), pattern.size() - 1) == 0;
    }
    return std::strcmp(scope, pattern.c_str()) == 0;
}

bool CheckScopeAllowedLocked(const LoggerState &st, const char *scope) noexcept {
    const char *s = scope ? scope : "GBE";
    for (const auto &rule : st.deny_rules) {
        if (MatchesPattern(rule.pattern, s))
            return false;
    }
    if (st.allow_rules.empty())
        return true;
    for (const auto &rule : st.allow_rules) {
        if (MatchesPattern(rule.pattern, s))
            return true;
    }
    return false;
}

} // namespace

bool IsEnabled(Level level, const char *scope) noexcept {
    EnsureInitialized();
    LoggerState &st = GetState();
    if (level == Level::Off || static_cast<int>(level) > st.max_level.load(std::memory_order_relaxed))
        return false;
    if (!st.has_scope_rules.load(std::memory_order_acquire))
        return true;

    std::lock_guard<std::mutex> lock(st.mtx);
    return CheckScopeAllowedLocked(st, scope);
}

void SetLevel(Level level) noexcept {
    EnsureInitialized();
    LoggerState &st = GetState();
    std::lock_guard<std::mutex> lock(st.mtx);
    st.max_level.store(static_cast<int>(level), std::memory_order_relaxed);
    // Refresh cached env only when explicitly reconfiguring level (e.g., unit tests updating env vars).
    if (const char *raw_path = std::getenv("GBE_LOG_PATH")) {
        const std::string new_path = *raw_path ? raw_path : "";
        if (new_path != st.cached_log_path_env) {
            if (st.file) {
                std::fflush(st.file);
                std::fclose(st.file);
                st.file = nullptr;
            }
            st.active_path.clear();
            st.cached_log_path_env = new_path;
        }
    }
    if (const char *raw_filter = std::getenv("GBE_LOG_FILTER")) {
        st.cached_filter_env = *raw_filter ? raw_filter : "";
    }
    ParseFilterRulesLocked(st, st.cached_filter_env);
    if (level != Level::Off && !st.file) {
        OpenLogFileLocked(st);
    }
}

Level GetLevel() noexcept {
    EnsureInitialized();
    return static_cast<Level>(GetState().max_level.load(std::memory_order_relaxed));
}

const char *GetActiveLogPath() noexcept {
    EnsureInitialized();
    LoggerState &st = GetState();
    thread_local std::string tls_active_path;
    {
        std::lock_guard<std::mutex> lock(st.mtx);
        tls_active_path = st.active_path;
    }
    return tls_active_path.c_str();
}

const char *GetLogRunId() noexcept {
    EnsureInitialized();
    LoggerState &st = GetState();
    thread_local std::string tls_run_id;
    {
        std::lock_guard<std::mutex> lock(st.mtx);
        tls_run_id = st.run_id;
    }
    return tls_run_id.c_str();
}

void FormatDefaultLogFileName(const char *run_id, char *out_buf, size_t out_buf_size) noexcept {
    if (!out_buf || out_buf_size == 0)
        return;
    const char *effective_id = (run_id && *run_id) ? run_id : GetLogRunId();
    if (effective_id && *effective_id) {
        std::snprintf(out_buf, out_buf_size, "gbe_gc_debug_%s.log", effective_id);
    } else {
        std::snprintf(out_buf, out_buf_size, "gbe_gc_debug.log");
    }
}

void ResetForTesting() noexcept {
    LoggerState &st = GetState();
    std::lock_guard<std::mutex> lock(st.mtx);
    if (st.file) {
        std::fflush(st.file);
        std::fclose(st.file);
        st.file = nullptr;
    }
    st.active_path.clear();
    st.run_id.clear();
    st.cached_log_path_env.clear();
    st.cached_filter_env.clear();
    st.allow_rules.clear();
    st.deny_rules.clear();
    st.has_scope_rules.store(false, std::memory_order_relaxed);
    st.max_level.store(static_cast<int>(Level::Off), std::memory_order_relaxed);
    st.start_time = std::chrono::steady_clock::now();
    st.initialized.store(false, std::memory_order_release);
}

void Flush() noexcept {
    LoggerState &st = GetState();
    if (!st.initialized.load(std::memory_order_acquire))
        return;
    std::lock_guard<std::mutex> lock(st.mtx);
    if (st.file)
        std::fflush(st.file);
}

void LogV(Level level, const char *role, const void *instance, const char *scope, const char *fmt, va_list args) noexcept {
    EnsureInitialized();
    LoggerState &st = GetState();
    if (level == Level::Off || static_cast<int>(level) > st.max_level.load(std::memory_order_relaxed))
        return;

    const auto now = std::chrono::steady_clock::now();
    const double elapsed_sec = std::chrono::duration<double>(now - st.start_time).count();
    const uint64_t pid = CurrentProcessId();
    const uint64_t tid = CurrentThreadShortId();
    const char *safe_scope = (scope && *scope) ? scope : "GBE";

    char line_buf[2048];
    int prefix_len = 0;
    if (role && *role) {
        if (instance) {
            prefix_len = std::snprintf(
                line_buf, sizeof(line_buf), "[+%09.3fs][p:%llu][t:%llu][%s][%s:%p][%s] ",
                elapsed_sec, static_cast<unsigned long long>(pid),
                static_cast<unsigned long long>(tid),
                LevelTag(level), role, instance, safe_scope);
        } else {
            prefix_len = std::snprintf(
                line_buf, sizeof(line_buf), "[+%09.3fs][p:%llu][t:%llu][%s][%s][%s] ",
                elapsed_sec, static_cast<unsigned long long>(pid),
                static_cast<unsigned long long>(tid),
                LevelTag(level), role, safe_scope);
        }
    } else {
        prefix_len = std::snprintf(
            line_buf, sizeof(line_buf), "[+%09.3fs][p:%llu][t:%llu][%s][%s] ",
            elapsed_sec, static_cast<unsigned long long>(pid),
            static_cast<unsigned long long>(tid),
            LevelTag(level), safe_scope);
    }
    if (prefix_len < 0)
        prefix_len = 0;
    if (static_cast<size_t>(prefix_len) >= sizeof(line_buf) - 2u)
        prefix_len = static_cast<int>(sizeof(line_buf) - 2u);

    std::string heap_line;
    const char *out_ptr = line_buf;
    size_t out_len = static_cast<size_t>(prefix_len);

    if (fmt) {
        va_list args_copy;
        va_copy(args_copy, args);
        const size_t avail = sizeof(line_buf) - static_cast<size_t>(prefix_len) - 1u;
        const int msg_len = std::vsnprintf(line_buf + prefix_len, avail, fmt, args);
        if (msg_len >= 0 && static_cast<size_t>(msg_len) < avail) {
            out_len = static_cast<size_t>(prefix_len + msg_len);
            line_buf[out_len++] = '\n';
            va_end(args_copy);
        } else if (msg_len > 0) {
            const size_t total = static_cast<size_t>(prefix_len) + static_cast<size_t>(msg_len) + 1u;
            heap_line.resize(total);
            std::memcpy(heap_line.data(), line_buf, static_cast<size_t>(prefix_len));
            std::vsnprintf(heap_line.data() + prefix_len, static_cast<size_t>(msg_len) + 1u, fmt, args_copy);
            heap_line[total - 1u] = '\n';
            out_ptr = heap_line.data();
            out_len = total;
            va_end(args_copy);
        } else {
            line_buf[out_len++] = '\n';
            va_end(args_copy);
        }
    } else {
        line_buf[out_len++] = '\n';
    }

    std::lock_guard<std::mutex> lock(st.mtx);
    if (!CheckScopeAllowedLocked(st, safe_scope))
        return;
    if (!st.file) {
        OpenLogFileLocked(st);
        if (!st.file)
            return;
    }

    (void)std::fwrite(out_ptr, 1u, out_len, st.file);
#ifdef __WINDOWS__
    // Windows UCRT treats _IOLBF as 4KB _IOFBF; flush immediately so crash diagnostics are never lost.
    std::fflush(st.file);
#else
    if (static_cast<int>(level) <= static_cast<int>(Level::Warn)) {
        std::fflush(st.file);
    }
#endif
}

void Log(Level level, const char *scope, const char *fmt, ...) noexcept {
    va_list args;
    va_start(args, fmt);
    LogV(level, nullptr, nullptr, scope, fmt, args);
    va_end(args);
}

void LogInst(Level level, const char *role, const void *instance, const char *scope, const char *fmt, ...) noexcept {
    va_list args;
    va_start(args, fmt);
    LogV(level, role, instance, scope, fmt, args);
    va_end(args);
}

void FormatHexPreview(const void *data, size_t size, size_t max_bytes, char *out_buf, size_t out_buf_size) noexcept {
    if (!out_buf || out_buf_size == 0)
        return;
    out_buf[0] = '\0';
    if (!data || size == 0 || max_bytes == 0)
        return;

    const auto *bytes = static_cast<const uint8_t *>(data);
    const size_t limit = (size < max_bytes) ? size : max_bytes;
    size_t pos = 0;
    for (size_t i = 0; i < limit && pos + 4 < out_buf_size; ++i) {
        const int written = std::snprintf(out_buf + pos, out_buf_size - pos, "%s%02X", (i == 0 ? "" : " "), bytes[i]);
        if (written <= 0) break;
        pos += static_cast<size_t>(written);
    }
    if (size > limit && pos + 6 < out_buf_size) {
        std::snprintf(out_buf + pos, out_buf_size - pos, " ...");
    }
}

} // namespace diag
} // namespace gbe
