#ifndef GBE_BINARY_PATCH_ENGINE_H
#define GBE_BINARY_PATCH_ENGINE_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace gbe {
namespace patches {

struct MemorySpan {
    uint8_t *base{nullptr};
    size_t size{0};
};

// Pure memory pattern helpers (unit-testable on arbitrary buffers without OS module loading).
uint8_t *FindPatternInSpan(uint8_t *base, size_t size, const uint8_t *pattern, const char *mask, size_t pattern_len) noexcept;
size_t CountPatternInSpan(const uint8_t *base, size_t size, const uint8_t *pattern, const char *mask, size_t pattern_len) noexcept;
uint8_t *FindUniquePatternInSpans(const std::vector<MemorySpan> &spans, const uint8_t *pattern, const char *mask, size_t pattern_len, size_t *total_matches_out = nullptr) noexcept;

// Exact basename / versioned-SONAME matcher (e.g. "libc.so" matches "/lib/libc.so.6",
// while "client.so" NEVER false-matches "/path/steamclient.so").
bool MatchesModuleCandidateName(const char *module_path_or_name, const char *candidate) noexcept;

// Query readable executable code sections (.text / ELF PT_LOAD PF_R|PF_X) and full readable module spans
// for an already-loaded shared library without touching unmapped pages or guard holes.
bool QueryLoadedModuleSpans(
    const char *const *candidate_names,
    std::vector<MemorySpan> &exec_spans_out,
    std::vector<MemorySpan> &readable_spans_out,
    const char **matched_name_out = nullptr,
    std::string *matched_path_out = nullptr) noexcept;

// Safe cross-platform code patching (VirtualProtect / mprotect + instruction cache flush).
bool PatchBytesSafe(uint8_t *address, const uint8_t *expected_old, const uint8_t *replacement, size_t count) noexcept;
bool PatchByteSafe(uint8_t *address, uint8_t expected_old, uint8_t replacement) noexcept;

// Idempotent, Loader-Lock-safe runtime patch scheduler (call from SteamAPI/SteamClient init or setAppID, NEVER from DllMain).
// Dispatches based on AppRuntimePolicy (Dota 2 570, CS:GO/CS2 730) without spawning background threads for unrelated games.
void ScheduleRuntimePatches(uint32_t app_id) noexcept;

// Cleanly stop background polling worker.
// Set avoid_thread_join=true whenever called under Windows DllMain / Loader Lock to prevent loader deadlocks.
void ShutdownRuntimePatches(bool avoid_thread_join = false) noexcept;

} // namespace patches
} // namespace gbe

#endif // GBE_BINARY_PATCH_ENGINE_H
