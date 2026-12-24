#if defined(_WIN32) && !defined(__WINDOWS__)
#define __WINDOWS__ 1
#endif

#include "patches/binary_patch_engine.h"
#include "diag/gbe_diag_log.h"
#include "steam/isteamnetworkingutils.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cerrno>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#ifdef __WINDOWS__
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <dlfcn.h>
#include <sys/mman.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#else
#include <link.h>
#include <elf.h>
#endif
#endif

namespace gbe {
namespace patches {

uint8_t *FindPatternInSpan(uint8_t *base, size_t size, const uint8_t *pattern, const char *mask, size_t pattern_len) noexcept {
    if (!base || !pattern || !mask || pattern_len == 0 || size < pattern_len)
        return nullptr;

    const size_t limit = size - pattern_len;
    for (size_t i = 0; i <= limit; ++i) {
        bool matched = true;
        for (size_t j = 0; j < pattern_len; ++j) {
            if (mask[j] == 'x' && base[i + j] != pattern[j]) {
                matched = false;
                break;
            }
        }
        if (matched)
            return base + i;
    }
    return nullptr;
}

size_t CountPatternInSpan(const uint8_t *base, size_t size, const uint8_t *pattern, const char *mask, size_t pattern_len) noexcept {
    if (!base || !pattern || !mask || pattern_len == 0 || size < pattern_len)
        return 0;

    size_t count = 0;
    const size_t limit = size - pattern_len;
    for (size_t i = 0; i <= limit; ++i) {
        bool matched = true;
        for (size_t j = 0; j < pattern_len; ++j) {
            if (mask[j] == 'x' && base[i + j] != pattern[j]) {
                matched = false;
                break;
            }
        }
        if (matched)
            ++count;
    }
    return count;
}

uint8_t *FindUniquePatternInSpans(
    const std::vector<MemorySpan> &spans,
    const uint8_t *pattern,
    const char *mask,
    size_t pattern_len,
    size_t *total_matches_out) noexcept {
    size_t total_matches = 0;
    uint8_t *first_match = nullptr;
    for (const MemorySpan &span : spans) {
        const size_t matches = CountPatternInSpan(span.base, span.size, pattern, mask, pattern_len);
        if (matches > 0 && !first_match) {
            first_match = FindPatternInSpan(span.base, span.size, pattern, mask, pattern_len);
        }
        total_matches += matches;
    }
    if (total_matches_out)
        *total_matches_out = total_matches;
    return (total_matches == 1) ? first_match : nullptr;
}

bool PatchBytesSafe(uint8_t *address, const uint8_t *expected_old, const uint8_t *replacement, size_t count) noexcept {
    if (!address || !replacement || count == 0)
        return false;

    if (expected_old) {
        for (size_t i = 0; i < count; ++i) {
            if (address[i] != expected_old[i]) {
                GBE_DIAG_WARN("PATCH", "Byte mismatch at %p + 0x%zX: expected 0x%02X, found 0x%02X",
                              static_cast<void *>(address), i, expected_old[i], address[i]);
                return false;
            }
        }
    }

#ifdef __WINDOWS__
    DWORD old_protect = 0;
    if (!VirtualProtect(address, count, PAGE_EXECUTE_READWRITE, &old_protect)) {
        GBE_DIAG_ERROR("PATCH", "VirtualProtect failed at %p: error=%lu", static_cast<void *>(address), GetLastError());
        return false;
    }
    std::memcpy(address, replacement, count);
    FlushInstructionCache(GetCurrentProcess(), address, count);
    VirtualProtect(address, count, old_protect, &old_protect);
    GBE_DIAG_INFO("PATCH", "Patched %zu byte(s) at %p", count, static_cast<void *>(address));
    return true;
#else
    const long page_size_raw = sysconf(_SC_PAGESIZE);
    if (page_size_raw <= 0) {
        GBE_DIAG_ERROR("PATCH", "sysconf(_SC_PAGESIZE) failed");
        return false;
    }
    const size_t page_size = static_cast<size_t>(page_size_raw);
    const uintptr_t addr_val = reinterpret_cast<uintptr_t>(address);
    const uintptr_t page_start = addr_val & ~(page_size - 1);
    const size_t page_span = ((addr_val - page_start + count + page_size - 1) / page_size) * page_size;

    if (mprotect(reinterpret_cast<void *>(page_start), page_span, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        GBE_DIAG_ERROR("PATCH", "mprotect(RWX) failed at %p: errno=%d", reinterpret_cast<void *>(page_start), errno);
        return false;
    }
    std::memcpy(address, replacement, count);
#if defined(__GNUC__) || defined(__clang__)
    __builtin___clear_cache(reinterpret_cast<char *>(address), reinterpret_cast<char *>(address + count));
#endif
    mprotect(reinterpret_cast<void *>(page_start), page_span, PROT_READ | PROT_EXEC);
    GBE_DIAG_INFO("PATCH", "Patched %zu byte(s) at %p", count, static_cast<void *>(address));
    return true;
#endif
}

bool PatchByteSafe(uint8_t *address, uint8_t expected_old, uint8_t replacement) noexcept {
    return PatchBytesSafe(address, &expected_old, &replacement, 1);
}

bool QueryLoadedModuleSpans(
    const char *const *candidate_names,
    std::vector<MemorySpan> &exec_spans_out,
    std::vector<MemorySpan> &readable_spans_out,
    const char **matched_name_out,
    std::string *matched_path_out) noexcept {
    exec_spans_out.clear();
    readable_spans_out.clear();
    if (matched_name_out)
        *matched_name_out = nullptr;
    if (matched_path_out)
        matched_path_out->clear();
    if (!candidate_names)
        return false;

#ifdef __WINDOWS__
    for (size_t idx = 0; candidate_names[idx]; ++idx) {
        HMODULE mod = GetModuleHandleA(candidate_names[idx]);
        if (!mod)
            continue;

        MODULEINFO mod_info{};
        if (!GetModuleInformation(GetCurrentProcess(), mod, &mod_info, sizeof(mod_info)))
            continue;

        auto *base = static_cast<uint8_t *>(mod_info.lpBaseOfDll);
        const size_t image_size = mod_info.SizeOfImage;
        if (!base || image_size < sizeof(IMAGE_DOS_HEADER))
            continue;

        const auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
        if (dos->e_magic == IMAGE_DOS_SIGNATURE &&
            dos->e_lfanew > 0 &&
            static_cast<size_t>(dos->e_lfanew) + sizeof(IMAGE_NT_HEADERS) <= image_size) {
            const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
            if (nt->Signature == IMAGE_NT_SIGNATURE) {
                const IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt);
                const WORD num_sec = nt->FileHeader.NumberOfSections;
                for (WORD s = 0; s < num_sec; ++s) {
                    const size_t rva = sec[s].VirtualAddress;
                    const size_t vsize = sec[s].Misc.VirtualSize ? sec[s].Misc.VirtualSize : sec[s].SizeOfRawData;
                    if (vsize == 0 || rva >= image_size)
                        continue;
                    const size_t clamped = (rva + vsize > image_size) ? (image_size - rva) : vsize;
                    const DWORD ch = sec[s].Characteristics;
                    if ((ch & IMAGE_SCN_MEM_READ) != 0) {
                        readable_spans_out.push_back(MemorySpan{base + rva, clamped});
                    }
                    if ((ch & IMAGE_SCN_MEM_EXECUTE) != 0 && (ch & IMAGE_SCN_MEM_READ) != 0) {
                        exec_spans_out.push_back(MemorySpan{base + rva, clamped});
                    }
                }
            }
        }

        if (exec_spans_out.empty()) {
            exec_spans_out.push_back(MemorySpan{base, image_size});
        }
        if (readable_spans_out.empty()) {
            readable_spans_out.push_back(MemorySpan{base, image_size});
        }
        if (matched_name_out)
            *matched_name_out = candidate_names[idx];
        if (matched_path_out)
            *matched_path_out = candidate_names[idx];
        return true;
    }
    return false;
#elif defined(__APPLE__)
    const uint32_t img_count = _dyld_image_count();
    for (size_t idx = 0; candidate_names[idx]; ++idx) {
        const char *wanted = candidate_names[idx];
        for (uint32_t i = 0; i < img_count; ++i) {
            const char *img_name = _dyld_get_image_name(i);
            if (!img_name || !std::strstr(img_name, wanted))
                continue;
            const auto *hdr = reinterpret_cast<const struct mach_header_64 *>(_dyld_get_image_header(i));
            if (!hdr || hdr->magic != MH_MAGIC_64)
                continue;
            const intptr_t slide = _dyld_get_image_vmaddr_slide(i);
            const auto *cmd = reinterpret_cast<const struct load_command *>(hdr + 1);
            for (uint32_t c = 0; c < hdr->ncmds; ++c) {
                if (cmd->cmd == LC_SEGMENT_64) {
                    const auto *seg = reinterpret_cast<const struct segment_command_64 *>(cmd);
                    if (seg->vmsize > 0 && (seg->initprot & VM_PROT_READ) != 0) {
                        auto *seg_base = reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(seg->vmaddr) + slide);
                        readable_spans_out.push_back(MemorySpan{seg_base, static_cast<size_t>(seg->vmsize)});
                        if ((seg->initprot & VM_PROT_EXECUTE) != 0) {
                            exec_spans_out.push_back(MemorySpan{seg_base, static_cast<size_t>(seg->vmsize)});
                        }
                    }
                }
                cmd = reinterpret_cast<const struct load_command *>(reinterpret_cast<const uint8_t *>(cmd) + cmd->cmdsize);
            }
            if (!exec_spans_out.empty()) {
                if (matched_name_out)
                    *matched_name_out = wanted;
                if (matched_path_out)
                    *matched_path_out = img_name;
                return true;
            }
        }
    }
    return false;
#else
    struct PhdrLookupCtx {
        const char *const *candidates;
        std::vector<MemorySpan> *exec_spans;
        std::vector<MemorySpan> *readable_spans;
        const char *matched;
        std::string matched_full_path;
    } ctx{candidate_names, &exec_spans_out, &readable_spans_out, nullptr, {}};

    const int rc = dl_iterate_phdr(
        [](struct dl_phdr_info *info, size_t, void *user_data) -> int {
            auto *c = static_cast<PhdrLookupCtx *>(user_data);
            if (!info->dlpi_name || !*info->dlpi_name)
                return 0;

            const char *slash = std::strrchr(info->dlpi_name, '/');
            const char *base_name = slash ? (slash + 1) : info->dlpi_name;

            const char *hit = nullptr;
            for (size_t i = 0; c->candidates[i]; ++i) {
                if (std::strcmp(base_name, c->candidates[i]) == 0 ||
                    std::strstr(base_name, c->candidates[i]) != nullptr) {
                    hit = c->candidates[i];
                    break;
                }
            }
            if (!hit)
                return 0;

            for (int k = 0; k < info->dlpi_phnum; ++k) {
                const auto &ph = info->dlpi_phdr[k];
                if (ph.p_type != PT_LOAD || ph.p_memsz == 0)
                    continue;
                if ((ph.p_flags & PF_R) == 0)
                    continue;

                auto *seg_base = reinterpret_cast<uint8_t *>(info->dlpi_addr + ph.p_vaddr);
                const size_t seg_size = static_cast<size_t>(ph.p_memsz);
                c->readable_spans->push_back(MemorySpan{seg_base, seg_size});
                if ((ph.p_flags & PF_X) != 0) {
                    c->exec_spans->push_back(MemorySpan{seg_base, seg_size});
                }
            }

            if (!c->exec_spans->empty()) {
                c->matched = hit;
                c->matched_full_path = info->dlpi_name;
                return 1;
            }
            c->readable_spans->clear();
            return 0;
        },
        &ctx);

    if (rc != 0 && ctx.matched) {
        if (matched_name_out)
            *matched_name_out = ctx.matched;
        if (matched_path_out)
            *matched_path_out = ctx.matched_full_path;
        return true;
    }
    return false;
#endif
}

namespace {

struct PatternSpec {
    uint8_t pattern[16];
    const char *mask;
    size_t len;
    size_t patch_offset;
    uint8_t old_byte;
    uint8_t new_byte;
    const char *desc;
};

bool ApplyNetworkingSocketsPatch(const std::vector<MemorySpan> &exec_spans, const std::vector<MemorySpan> &readable_spans) noexcept {
    static const PatternSpec kPatterns[] = {
        {{0x84, 0xDB, 0x75, 0x11, 0x48, 0x8B, 0x40, 0x20}, "xxxxxxxx", 8, 2, 0x75, 0x74, "TEST BL,BL + JNZ 0x11"},
        {{0x84, 0xDB, 0x75, 0x00, 0x48, 0x8B, 0x40, 0x20}, "xxx?xxxx", 8, 2, 0x75, 0x74, "TEST BL,BL + JNZ ?"},
        {{0x84, 0x00, 0x75, 0x00, 0x48, 0x8B, 0x40, 0x20}, "x?x?xxxx", 8, 2, 0x75, 0x74, "TEST ?,? + JNZ ?"},
        {{0x84, 0xDB, 0x74, 0x00, 0x48, 0x8B, 0x40, 0x20}, "xxx?xxxx", 8, 2, 0x74, 0x75, "TEST BL,BL + JZ ?"},
        {{0x84, 0x00, 0x74, 0x00, 0x48, 0x8B, 0x40, 0x20}, "x?x?xxxx", 8, 2, 0x74, 0x75, "TEST ?,? + JZ ?"},
        {{0x84, 0xDB, 0x0F, 0x85}, "xxxx", 4, 3, 0x85, 0x84, "TEST BL,BL + JNZ near"},
        {{0x84, 0xDB, 0x0F, 0x84}, "xxxx", 4, 3, 0x84, 0x85, "TEST BL,BL + JZ near"},
#ifndef __WINDOWS__
        {{0x84, 0xC0, 0x75, 0x00, 0x48, 0x8B, 0x40, 0x20}, "xxx?xxxx", 8, 2, 0x75, 0x74, "Unix TEST AL,AL + JNZ ?"},
        {{0x84, 0xC9, 0x75, 0x00, 0x48, 0x8B, 0x40, 0x20}, "xxx?xxxx", 8, 2, 0x75, 0x74, "Unix TEST CL,CL + JNZ ?"},
#endif
    };

    for (size_t i = 0; i < sizeof(kPatterns) / sizeof(kPatterns[0]); ++i) {
        const PatternSpec &p = kPatterns[i];
        size_t matches = 0;
        uint8_t *addr = FindUniquePatternInSpans(exec_spans, p.pattern, p.mask, p.len, &matches);
        GBE_DIAG_DEBUG("PATCH_NETSOCK", "Pattern #%zu (%s): matches=%zu", i + 1, p.desc, matches);
        if (matches == 1 && addr) {
            if (addr[p.patch_offset] == p.new_byte) {
                GBE_DIAG_INFO("PATCH_NETSOCK", "Already patched (%s) at %p", p.desc, static_cast<void *>(addr));
                return true;
            }
            if (PatchByteSafe(addr + p.patch_offset, p.old_byte, p.new_byte)) {
                GBE_DIAG_INFO("PATCH_NETSOCK", "Applied (%s) at %p", p.desc, static_cast<void *>(addr));
                return true;
            }
            return false;
        }
    }

    // String + config struct xref fallback within mapped readable/executable spans only.
    constexpr const char kTargetStr[] = "IP_AllowWithoutAuth";
    constexpr size_t kStrLen = sizeof(kTargetStr); // includes null terminator
    uintptr_t str_addr = 0;
    for (const MemorySpan &span : readable_spans) {
        if (span.size < kStrLen) continue;
        for (size_t i = 0; i <= span.size - kStrLen; ++i) {
            if (std::memcmp(span.base + i, kTargetStr, kStrLen) == 0) {
                str_addr = reinterpret_cast<uintptr_t>(span.base + i);
                break;
            }
        }
        if (str_addr != 0) break;
    }
    if (str_addr == 0) {
        GBE_DIAG_WARN("PATCH_NETSOCK", "Fallback failed: string '%s' not found", kTargetStr);
        return false;
    }

    int config_id = -1;
    for (const MemorySpan &span : readable_spans) {
        if (span.size < 0x08 + sizeof(uintptr_t)) continue;
        for (size_t i = 0x08; i <= span.size - sizeof(uintptr_t); ++i) {
            uintptr_t ptr_val = 0;
            std::memcpy(&ptr_val, span.base + i, sizeof(ptr_val));
            if (ptr_val == str_addr) {
                int candidate_id = 0;
                std::memcpy(&candidate_id, span.base + i - 0x08, sizeof(candidate_id));
                if (candidate_id > 0 && candidate_id < 256) {
                    config_id = candidate_id;
                    break;
                }
            }
        }
        if (config_id > 0) break;
    }
    if (config_id < 0) {
        GBE_DIAG_WARN("PATCH_NETSOCK", "Fallback failed: config struct xref not found");
        return false;
    }

    for (const MemorySpan &span : exec_spans) {
        if (span.size < 8) continue;
        for (size_t i = 0; i <= span.size - 8; ++i) {
            if (span.base[i] != 0x84) continue;
            const uint8_t jmp = span.base[i + 2];
            if (jmp != 0x75 && jmp != 0x74) continue;
            if (span.base[i + 4] != 0x48 || span.base[i + 5] != 0x8B ||
                span.base[i + 6] != 0x40 || span.base[i + 7] != 0x20) continue;

            const size_t back_limit = (i > 200) ? 200 : i;
            bool has_id_ref = false;
            for (size_t back = 1; back <= back_limit; ++back) {
                if (span.base[i - back] == static_cast<uint8_t>(config_id)) {
                    has_id_ref = true;
                    break;
                }
            }
            if (!has_id_ref) continue;

            const uint8_t replacement = (jmp == 0x75) ? 0x74 : 0x75;
            if (PatchByteSafe(span.base + i + 2, jmp, replacement)) {
                GBE_DIAG_INFO("PATCH_NETSOCK", "Applied string-xref fallback patch (configId=0x%02X) at %p",
                              config_id, static_cast<void *>(span.base + i));
                return true;
            }
            return false;
        }
    }

    GBE_DIAG_DEBUG("PATCH_NETSOCK", "No binary pattern match for console net_option visibility (API config handles LAN auth)");
    return false;
}

ISteamNetworkingUtils *ResolveValveSteamNetworkingUtils(const char *module_name, const std::string &module_path) noexcept {
    using FnSteamNetworkingUtilsLibV4 = ISteamNetworkingUtils *(*)();
    FnSteamNetworkingUtilsLibV4 fn = nullptr;

#ifdef __WINDOWS__
    (void)module_path;
    if (module_name) {
        if (HMODULE mod = GetModuleHandleA(module_name)) {
            fn = reinterpret_cast<FnSteamNetworkingUtilsLibV4>(GetProcAddress(mod, "SteamNetworkingUtils_LibV4"));
        }
    }
#else
    (void)module_name;
    void *handle = nullptr;
    if (!module_path.empty()) {
        handle = dlopen(module_path.c_str(), RTLD_LAZY | RTLD_NOLOAD);
    }
    if (handle) {
        fn = reinterpret_cast<FnSteamNetworkingUtilsLibV4>(dlsym(handle, "SteamNetworkingUtils_LibV4"));
        dlclose(handle);
    }
    if (!fn) {
        fn = reinterpret_cast<FnSteamNetworkingUtilsLibV4>(dlsym(RTLD_DEFAULT, "SteamNetworkingUtils_LibV4"));
    }
#endif

    return fn ? fn() : nullptr;
}

int32 ReadValveNetworkingConfigInt32(ISteamNetworkingUtils *utils, ESteamNetworkingConfigValue cfg) noexcept {
    if (!utils)
        return -1;
    int32 val = -1;
    size_t sz = sizeof(val);
    ESteamNetworkingConfigDataType dt{};
    const auto rc = utils->GetConfigValue(cfg, k_ESteamNetworkingConfig_Global, 0, &dt, &val, &sz);
    return (rc == k_ESteamNetworkingGetConfigValue_BadValue || rc == k_ESteamNetworkingGetConfigValue_BufferTooSmall) ? -1 : val;
}

bool ApplyValveStandaloneNetworkingConfig(
    const char *module_name,
    const std::string &module_path,
    ISteamNetworkingUtils **out_utils) noexcept {
    if (out_utils)
        *out_utils = nullptr;

    ISteamNetworkingUtils *utils = ResolveValveSteamNetworkingUtils(module_name, module_path);
    if (!utils) {
        GBE_DIAG_WARN("PATCH_NETSOCK", "SteamNetworkingUtils_LibV4 export not found in %s", module_name ? module_name : "module");
        return false;
    }

    const int32 prev_ip = ReadValveNetworkingConfigInt32(utils, k_ESteamNetworkingConfig_IP_AllowWithoutAuth);
    const int32 prev_lo = ReadValveNetworkingConfigInt32(utils, k_ESteamNetworkingConfig_IPLocalHost_AllowWithoutAuth);

    int32 allow_val = 1;
    const bool ok_ip = utils->SetConfigValue(
        k_ESteamNetworkingConfig_IP_AllowWithoutAuth,
        k_ESteamNetworkingConfig_Global, 0,
        k_ESteamNetworkingConfig_Int32, &allow_val);
    const bool ok_lo = utils->SetConfigValue(
        k_ESteamNetworkingConfig_IPLocalHost_AllowWithoutAuth,
        k_ESteamNetworkingConfig_Global, 0,
        k_ESteamNetworkingConfig_Int32, &allow_val);

    const int32 after_ip = ReadValveNetworkingConfigInt32(utils, k_ESteamNetworkingConfig_IP_AllowWithoutAuth);
    const int32 after_lo = ReadValveNetworkingConfigInt32(utils, k_ESteamNetworkingConfig_IPLocalHost_AllowWithoutAuth);

    GBE_DIAG_INFO(
        "PATCH_NETSOCK",
        "SteamNetworkingUtils_LibV4(%p) SetConfigValue: IP_AllowWithoutAuth %d->%d (ok=%d), IPLocalHost_AllowWithoutAuth %d->%d (ok=%d)",
        static_cast<void *>(utils), prev_ip, after_ip, ok_ip ? 1 : 0, prev_lo, after_lo, ok_lo ? 1 : 0);

    if (out_utils)
        *out_utils = utils;
    return ok_ip && after_ip == 1;
}

bool ApplyDotaVacSecureFlagPatch(const std::vector<MemorySpan> &exec_spans) noexcept {
    // 1. Exact: 85 C0 74 26 C6 05 ?? ?? ?? ?? 01 33 C0 83 F8 01
    static const uint8_t kExact[]  = {0x85, 0xC0, 0x74, 0x26, 0xC6, 0x05, 0, 0, 0, 0, 0x01, 0x33, 0xC0, 0x83, 0xF8, 0x01};
    static const uint8_t kFlex[]   = {0x85, 0xC0, 0x74, 0x00, 0xC6, 0x05, 0, 0, 0, 0, 0x01, 0x33, 0xC0, 0x83, 0xF8, 0x01};
    static const uint8_t kLongJe[] = {0x85, 0xC0, 0x0F, 0x84, 0, 0, 0, 0, 0xC6, 0x05, 0, 0, 0, 0, 0x01, 0x33, 0xC0, 0x83, 0xF8, 0x01};

    for (const MemorySpan &span : exec_spans) {
        if (uint8_t *hit = FindPatternInSpan(span.base, span.size, kExact, "xxxxxx????xxxxxx", sizeof(kExact))) {
            return PatchByteSafe(hit + 10, 0x01, 0x00);
        }
    }
    for (const MemorySpan &span : exec_spans) {
        if (uint8_t *hit = FindPatternInSpan(span.base, span.size, kFlex, "xxx?xx????xxxxxx", sizeof(kFlex))) {
            return PatchByteSafe(hit + 10, 0x01, 0x00);
        }
    }
    for (const MemorySpan &span : exec_spans) {
        if (uint8_t *hit = FindPatternInSpan(span.base, span.size, kLongJe, "xxxx????xx????xxxxxx", sizeof(kLongJe))) {
            return PatchByteSafe(hit + 14, 0x01, 0x00);
        }
    }

    GBE_DIAG_WARN("PATCH_VAC", "No matching VAC secure flag pattern found in client module");
    return false;
}

bool ApplyDotaHltvRelayPatch(const std::vector<MemorySpan> &exec_spans) noexcept {
    static const uint8_t kFullTail[] = {
        0x44, 0x3B, 0xC0, 0x74, 0x04, 0x32, 0xC0, 0xEB,
        0x13, 0x48, 0x8D, 0x54, 0x24, 0x40, 0x48, 0x8B,
        0xCB, 0xFF, 0x15, 0x00, 0x00, 0x00, 0x00, 0x85,
        0xC0, 0x0F, 0x94, 0xC0
    };
    static const uint8_t kOldTail[] = {0x0F, 0x94, 0xC0};
    static const uint8_t kNewTail[] = {0xB0, 0x01, 0x90};

    size_t matches = 0;
    if (uint8_t *addr = FindUniquePatternInSpans(exec_spans, kFullTail, "xxxxxxxxxxxxxxxxxxx????xxxxx", sizeof(kFullTail), &matches)) {
        if (addr[3] == 0x74 && !PatchByteSafe(addr + 3, 0x74, 0xEB))
            return false;
        if (std::memcmp(addr + 25, kNewTail, sizeof(kNewTail)) == 0)
            return true;
        return PatchBytesSafe(addr + 25, kOldTail, kNewTail, sizeof(kOldTail));
    }

    // Short-tail fallback within executable segments only.
    static const uint8_t kShort[] = {0x44, 0x3B, 0xC0, 0x74, 0x04, 0x32, 0xC0, 0xEB, 0x13};
    size_t short_matches = 0;
    for (const MemorySpan &span : exec_spans) {
        short_matches += CountPatternInSpan(span.base, span.size, kShort, "xxxxxxxxx", sizeof(kShort));
    }
    if (short_matches < 1 || short_matches > 8) {
        GBE_DIAG_WARN("PATCH_HLTV", "No matching HLTV relay validation tail (short_matches=%zu)", short_matches);
        return false;
    }

    for (const MemorySpan &span : exec_spans) {
        if (span.size < 48) continue;
        for (size_t i = 0; i + 48 < span.size; ++i) {
            if (std::memcmp(span.base + i, kShort, sizeof(kShort)) != 0)
                continue;
            for (size_t off = 16; off <= 40; ++off) {
                if (span.base[i + off] == 0x85 && span.base[i + off + 1] == 0xC0 &&
                    span.base[i + off + 2] == 0x0F && span.base[i + off + 3] == 0x94 && span.base[i + off + 4] == 0xC0) {
                    if (span.base[i + 3] == 0x74 && !PatchByteSafe(span.base + i + 3, 0x74, 0xEB))
                        return false;
                    if (std::memcmp(span.base + i + off + 2, kNewTail, sizeof(kNewTail)) == 0)
                        return true;
                    return PatchBytesSafe(span.base + i + off + 2, kOldTail, kNewTail, sizeof(kOldTail));
                }
            }
        }
    }

    GBE_DIAG_WARN("PATCH_HLTV", "Fallback pattern did not match in engine2 executable sections");
    return false;
}

class PatchCoordinator {
public:
    void Schedule(uint32_t app_id) noexcept {
        std::lock_guard<std::mutex> lock(mtx_);
        if (started_)
            return;
        started_ = true;
        stop_requested_ = false;
        app_id_ = app_id;

        try {
            worker_ = std::thread([this]() { WorkerLoop(); });
        } catch (...) {
            started_ = false;
            GBE_DIAG_ERROR("PATCH", "Failed to spawn runtime patch worker thread");
        }
    }

    void Shutdown(bool process_terminating) noexcept {
        std::thread to_join;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            stop_requested_ = true;
            cv_.notify_all();
            if (!process_terminating && worker_.joinable()) {
                to_join = std::move(worker_);
            } else if (process_terminating && worker_.joinable()) {
                // On Win32 process exit (lpvReserved != nullptr), threads are already terminated by OS;
                // joining under loader lock would deadlock, so detach safely.
                worker_.detach();
            }
        }
        if (to_join.joinable()) {
            to_join.join();
        }
    }

    ~PatchCoordinator() {
        Shutdown(false);
    }

private:
    void WorkerLoop() noexcept {
        // Valve Source 2 / SteamNetworkingSockets games: Dota 2 (570), CS:GO/CS2 (730), or unknown (0).
        const bool enable_dota_patches = (app_id_ == 0 || app_id_ == 570);
        bool netsock_done = false;
        bool vac_done = !enable_dota_patches;
        bool hltv_done = !enable_dota_patches;

        GBE_DIAG_INFO("PATCH", "Patch supervisor started (app_id=%u, dota_patches=%d)", app_id_, enable_dota_patches ? 1 : 0);

        static const char *const kNetSockNames[] = {
#ifdef __WINDOWS__
            "steamnetworkingsockets.dll", "steamnetworkingsockets64.dll", nullptr
#elif defined(__APPLE__)
            "libsteamnetworkingsockets.dylib", "steamnetworkingsockets.dylib", nullptr
#else
            "libsteamnetworkingsockets.so", "steamnetworkingsockets.so", nullptr
#endif
        };

        static const char *const kClientNames[] = {
#ifdef __WINDOWS__
            "client.dll", nullptr
#elif defined(__APPLE__)
            "libclient.dylib", "client.dylib", nullptr
#else
            "libclient.so", "client.so", nullptr
#endif
        };

        static const char *const kEngine2Names[] = {
#ifdef __WINDOWS__
            "engine2.dll", nullptr
#elif defined(__APPLE__)
            "libengine2.dylib", "engine2.dylib", nullptr
#else
            "libengine2.so", "engine2.so", nullptr
#endif
        };

        std::vector<MemorySpan> exec_spans;
        std::vector<MemorySpan> readable_spans;
        ISteamNetworkingUtils *valve_net_utils = nullptr;
        bool netsock_post_init_verified = false;

        // Poll up to 1200 * 100ms = 120s (netsock gives up after 300 * 100ms = 30s).
        for (int tick = 0; tick < 1200; ++tick) {
            if (!netsock_done && tick < 300) {
                const char *matched = nullptr;
                std::string matched_path;
                if (QueryLoadedModuleSpans(kNetSockNames, exec_spans, readable_spans, &matched, &matched_path)) {
                    GBE_DIAG_INFO("PATCH_NETSOCK", "Found %s (exec_spans=%zu, readable_spans=%zu)",
                                  matched, exec_spans.size(), readable_spans.size());
                    ApplyValveStandaloneNetworkingConfig(matched, matched_path, &valve_net_utils);
                    ApplyNetworkingSocketsPatch(exec_spans, readable_spans);
                    netsock_done = true;
                } else if (tick == 299) {
                    GBE_DIAG_INFO("PATCH_NETSOCK", "steamnetworkingsockets not loaded within 30s; skipping");
                    netsock_done = true;
                    netsock_post_init_verified = true;
                }
            } else if (netsock_done && !netsock_post_init_verified) {
                if (!valve_net_utils) {
                    netsock_post_init_verified = true;
                } else {
                    const int32 cur_ip = ReadValveNetworkingConfigInt32(valve_net_utils, k_ESteamNetworkingConfig_IP_AllowWithoutAuth);
                    if (cur_ip != 1) {
                        int32 allow_val = 1;
                        const bool re_ok = valve_net_utils->SetConfigValue(
                            k_ESteamNetworkingConfig_IP_AllowWithoutAuth,
                            k_ESteamNetworkingConfig_Global, 0,
                            k_ESteamNetworkingConfig_Int32, &allow_val);
                        const int32 after_re = ReadValveNetworkingConfigInt32(valve_net_utils, k_ESteamNetworkingConfig_IP_AllowWithoutAuth);
                        GBE_DIAG_INFO("PATCH_NETSOCK", "Re-enforced IP_AllowWithoutAuth at tick=%d: %d->%d (ok=%d)",
                                      tick, cur_ip, after_re, re_ok ? 1 : 0);
                    }
                    if (tick >= 200) {
                        const int32 final_ip = ReadValveNetworkingConfigInt32(valve_net_utils, k_ESteamNetworkingConfig_IP_AllowWithoutAuth);
                        const int32 final_lo = ReadValveNetworkingConfigInt32(valve_net_utils, k_ESteamNetworkingConfig_IPLocalHost_AllowWithoutAuth);
                        GBE_DIAG_INFO("PATCH_NETSOCK", "Post-engine-init verify (+20s): IP_AllowWithoutAuth=%d, IPLocalHost_AllowWithoutAuth=%d",
                                      final_ip, final_lo);
                        netsock_post_init_verified = true;
                    }
                }
            }

            if (!vac_done) {
                const char *matched = nullptr;
                if (QueryLoadedModuleSpans(kClientNames, exec_spans, readable_spans, &matched)) {
                    GBE_DIAG_INFO("PATCH_VAC", "Found %s (exec_spans=%zu)", matched, exec_spans.size());
                    ApplyDotaVacSecureFlagPatch(exec_spans);
                    vac_done = true;
                }
            }

            if (!hltv_done) {
                const char *matched = nullptr;
                if (QueryLoadedModuleSpans(kEngine2Names, exec_spans, readable_spans, &matched)) {
                    GBE_DIAG_INFO("PATCH_HLTV", "Found %s (exec_spans=%zu)", matched, exec_spans.size());
                    ApplyDotaHltvRelayPatch(exec_spans);
                    hltv_done = true;
                }
            }

            if (netsock_done && netsock_post_init_verified && vac_done && hltv_done) {
                GBE_DIAG_INFO("PATCH", "All scheduled runtime patches finished at tick=%d", tick);
                return;
            }

            std::unique_lock<std::mutex> lock(mtx_);
            if (cv_.wait_for(lock, std::chrono::milliseconds(100), [this]() { return stop_requested_; })) {
                GBE_DIAG_DEBUG("PATCH", "Patch supervisor stopped cleanly on shutdown");
                return;
            }
        }

        GBE_DIAG_INFO("PATCH", "Patch supervisor timed out after 120s (netsock=%d vac=%d hltv=%d)",
                      netsock_done ? 1 : 0, vac_done ? 1 : 0, hltv_done ? 1 : 0);
    }

    std::mutex mtx_;
    std::condition_variable cv_;
    std::thread worker_;
    uint32_t app_id_{0};
    bool started_{false};
    bool stop_requested_{false};
};

PatchCoordinator &GetCoordinator() noexcept {
    static PatchCoordinator coord;
    return coord;
}

} // namespace

void ScheduleRuntimePatches(uint32_t app_id) noexcept {
    if (const char *disable = std::getenv("GBE_DISABLE_PATCHES");
        disable && (std::strcmp(disable, "1") == 0 || std::strcmp(disable, "true") == 0)) {
        GBE_DIAG_INFO("PATCH", "Runtime binary patches disabled via GBE_DISABLE_PATCHES");
        return;
    }
    GetCoordinator().Schedule(app_id);
}

void ShutdownRuntimePatches(bool process_terminating) noexcept {
    GetCoordinator().Shutdown(process_terminating);
}

} // namespace patches
} // namespace gbe
