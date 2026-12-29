#ifndef GBE_DIAG_LOG_H
#define GBE_DIAG_LOG_H

#include <cstdarg>
#include <cstddef>
#include <cstdint>

namespace gbe {
namespace diag {

enum class Level : int {
    Off   = 0,
    Error = 1,
    Warn  = 2,
    Info  = 3,
    Debug = 4,
    Trace = 5,
};

// Fast atomic check before evaluating expensive arguments.
bool IsEnabled(Level level, const char *scope = nullptr) noexcept;

// Configure at runtime (optional; otherwise initialized lazily from env vars:
//   GBE_LOG        = off|0|error|warn|info|debug|trace|1  (default: off, or debug if GBE_LOG_PATH/GBE_TRACE_PACKETS is set)
//   GBE_LOG_PATH   = explicit log file path (default: gbe_gc_debug_<random_id>.log)
//   GBE_LOG_FILTER = comma-separated allowlist or '-SCOPE' denylist
// )
void SetLevel(Level level) noexcept;
Level GetLevel() noexcept;
const char *GetActiveLogPath() noexcept;
const char *GetLogRunId() noexcept;
void FormatDefaultLogFileName(const char *run_id, char *out_buf, size_t out_buf_size) noexcept;
void ResetForTesting() noexcept;
void Flush() noexcept;

// Core logging entry points (thread-safe, persistent file handle, cross-platform paths).
void LogV(Level level, const char *role, const void *instance, const char *scope, const char *fmt, va_list args) noexcept;
void Log(Level level, const char *scope, const char *fmt, ...) noexcept
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;
void LogInst(Level level, const char *role, const void *instance, const char *scope, const char *fmt, ...) noexcept
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 5, 6)))
#endif
    ;

// Structured hex preview helper for protocol diagnostics.
void FormatHexPreview(const void *data, size_t size, size_t max_bytes, char *out_buf, size_t out_buf_size) noexcept;

} // namespace diag
} // namespace gbe

#define GBE_DIAG_LOG(lvl, scope, fmt, ...) \
    do { \
        if (::gbe::diag::IsEnabled((lvl), (scope))) { \
            ::gbe::diag::Log((lvl), (scope), (fmt), ##__VA_ARGS__); \
        } \
    } while (0)

#define GBE_DIAG_INST(lvl, role, inst, scope, fmt, ...) \
    do { \
        if (::gbe::diag::IsEnabled((lvl), (scope))) { \
            ::gbe::diag::LogInst((lvl), (role), (inst), (scope), (fmt), ##__VA_ARGS__); \
        } \
    } while (0)

#define GBE_DIAG_ERROR(scope, fmt, ...) GBE_DIAG_LOG(::gbe::diag::Level::Error, (scope), (fmt), ##__VA_ARGS__)
#define GBE_DIAG_WARN(scope, fmt, ...)  GBE_DIAG_LOG(::gbe::diag::Level::Warn,  (scope), (fmt), ##__VA_ARGS__)
#define GBE_DIAG_INFO(scope, fmt, ...)  GBE_DIAG_LOG(::gbe::diag::Level::Info,  (scope), (fmt), ##__VA_ARGS__)
#define GBE_DIAG_DEBUG(scope, fmt, ...) GBE_DIAG_LOG(::gbe::diag::Level::Debug, (scope), (fmt), ##__VA_ARGS__)
#define GBE_DIAG_TRACE(scope, fmt, ...) GBE_DIAG_LOG(::gbe::diag::Level::Trace, (scope), (fmt), ##__VA_ARGS__)

#endif // GBE_DIAG_LOG_H
