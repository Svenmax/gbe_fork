#if defined(_WIN32) && !defined(__WINDOWS__)
#define __WINDOWS__ 1
#endif

#include "patches/binary_patch_engine.h"
#include "diag/gbe_diag_log.h"
#include "game_profiles/app_profile_policy.h"
#include "steam/isteamnetworkingutils.h"

#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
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

namespace {

#ifndef __WINDOWS__
int QueryOriginalPosixPageProt(uintptr_t page_start) noexcept {
#ifdef __linux__
    FILE *maps = std::fopen("/proc/self/maps", "r");
    if (maps) {
        char line[512];
        while (std::fgets(line, sizeof(line), maps)) {
            unsigned long long start = 0, end = 0;
            char perms[8]{};
            if (std::sscanf(line, "%llx-%llx %7s", &start, &end, perms) == 3) {
                if (page_start >= static_cast<uintptr_t>(start) && page_start < static_cast<uintptr_t>(end)) {
                    int prot = 0;
                    if (perms[0] == 'r') prot |= PROT_READ;
                    if (perms[1] == 'w') prot |= PROT_WRITE;
                    if (perms[2] == 'x') prot |= PROT_EXEC;
                    std::fclose(maps);
                    return prot != 0 ? prot : (PROT_READ | PROT_EXEC);
                }
            }
        }
        std::fclose(maps);
    }
#endif
    return PROT_READ | PROT_EXEC;
}
#endif

bool AsciiEqualsIgnoreCaseN(const char *a, const char *b, size_t n) noexcept {
    for (size_t i = 0; i < n; ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

} // namespace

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

bool MatchesModuleCandidateName(const char *module_path_or_name, const char *candidate) noexcept {
    if (!module_path_or_name || !*module_path_or_name || !candidate || !*candidate)
        return false;

    const char *base_name = module_path_or_name;
    for (const char *p = module_path_or_name; *p != '\0'; ++p) {
        if (*p == '/' || *p == '\\')
            base_name = p + 1;
    }
    if (*base_name == '\0')
        return false;

    const size_t base_len = std::strlen(base_name);
    const size_t cand_len = std::strlen(candidate);
    if (base_len < cand_len)
        return false;

#ifdef __WINDOWS__
    if (!AsciiEqualsIgnoreCaseN(base_name, candidate, cand_len))
        return false;
#else
    if (std::strncmp(base_name, candidate, cand_len) != 0)
        return false;
#endif

    if (base_len == cand_len)
        return true;

    // Allow versioned SONAME suffixes such as "libc.so.6" matching candidate "libc.so",
    // while strictly rejecting prefix collisions like "steamclient.so" vs "client.so".
    if (base_name[cand_len] != '.')
        return false;
    for (size_t i = cand_len + 1u; i < base_len; ++i) {
        const char ch = base_name[i];
        if ((ch < '0' || ch > '9') && ch != '.')
            return false;
    }
    return (cand_len + 1u) < base_len;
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
    DWORD dummy_protect = 0;
    (void)VirtualProtect(address, count, old_protect, &dummy_protect);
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
    const int orig_prot = QueryOriginalPosixPageProt(page_start);

    if (mprotect(reinterpret_cast<void *>(page_start), page_span, orig_prot | PROT_READ | PROT_WRITE) != 0) {
        GBE_DIAG_ERROR("PATCH", "mprotect(+RW) failed at %p: errno=%d", reinterpret_cast<void *>(page_start), errno);
        return false;
    }
    std::memcpy(address, replacement, count);
#if defined(__GNUC__) || defined(__clang__)
    __builtin___clear_cache(reinterpret_cast<char *>(address), reinterpret_cast<char *>(address + count));
#endif
    if (mprotect(reinterpret_cast<void *>(page_start), page_span, orig_prot) != 0) {
        GBE_DIAG_WARN("PATCH", "mprotect(restore=0x%x) failed at %p: errno=%d",
                      orig_prot, reinterpret_cast<void *>(page_start), errno);
    }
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
            static_cast<size_t>(dos->e_lfanew) <= image_size - sizeof(IMAGE_NT_HEADERS)) {
            const auto *nt = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + dos->e_lfanew);
            if (nt->Signature == IMAGE_NT_SIGNATURE) {
                const size_t sec_table_off =
                    static_cast<size_t>(dos->e_lfanew) +
                    FIELD_OFFSET(IMAGE_NT_HEADERS, OptionalHeader) +
                    static_cast<size_t>(nt->FileHeader.SizeOfOptionalHeader);
                const WORD num_sec = nt->FileHeader.NumberOfSections;
                if (sec_table_off <= image_size &&
                    static_cast<size_t>(num_sec) <= (image_size - sec_table_off) / sizeof(IMAGE_SECTION_HEADER)) {
                    const auto *sec = reinterpret_cast<const IMAGE_SECTION_HEADER *>(base + sec_table_off);
                    for (WORD s = 0; s < num_sec; ++s) {
                        const size_t rva = sec[s].VirtualAddress;
                        const size_t vsize = sec[s].Misc.VirtualSize ? sec[s].Misc.VirtualSize : sec[s].SizeOfRawData;
                        if (vsize == 0 || rva >= image_size)
                            continue;
                        const size_t max_rem = image_size - rva;
                        const size_t clamped = (vsize > max_rem) ? max_rem : vsize;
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
        }

        // Safe fallback using VirtualQuery over committed pages only (never scanning unmapped holes or guard pages).
        if (exec_spans_out.empty() || readable_spans_out.empty()) {
            const bool need_exec = exec_spans_out.empty();
            const bool need_read = readable_spans_out.empty();
            size_t off = 0;
            while (off < image_size) {
                MEMORY_BASIC_INFORMATION mbi{};
                if (VirtualQuery(base + off, &mbi, sizeof(mbi)) == 0 || mbi.RegionSize == 0)
                    break;
                auto *reg_base = static_cast<uint8_t *>(mbi.BaseAddress);
                const size_t reg_off = (reg_base > base) ? static_cast<size_t>(reg_base - base) : 0u;
                const size_t reg_end = reg_off + mbi.RegionSize;
                if (mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) == 0) {
                    const DWORD p = mbi.Protect & 0xFFu;
                    const bool is_exec_read =
                        (p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE || p == PAGE_EXECUTE_WRITECOPY);
                    const bool is_read =
                        is_exec_read || (p == PAGE_READONLY || p == PAGE_READWRITE || p == PAGE_WRITECOPY);
                    const size_t span_begin = (reg_off > off) ? reg_off : off;
                    const size_t span_end = (reg_end < image_size) ? reg_end : image_size;
                    if (span_end > span_begin) {
                        if (need_read && is_read)
                            readable_spans_out.push_back(MemorySpan{base + span_begin, span_end - span_begin});
                        if (need_exec && is_exec_read)
                            exec_spans_out.push_back(MemorySpan{base + span_begin, span_end - span_begin});
                    }
                }
                if (reg_end <= off)
                    break;
                off = reg_end;
            }
        }

        if (exec_spans_out.empty()) {
            readable_spans_out.clear();
            continue;
        }
        if (matched_name_out)
            *matched_name_out = candidate_names[idx];
        if (matched_path_out) {
            char mod_path_buf[MAX_PATH]{};
            const DWORD path_len = GetModuleFileNameA(mod, mod_path_buf, MAX_PATH);
            *matched_path_out = (path_len > 0 && path_len < MAX_PATH) ? mod_path_buf : candidate_names[idx];
        }
        return true;
    }
    return false;
#elif defined(__APPLE__)
    const uint32_t img_count = _dyld_image_count();
    for (size_t idx = 0; candidate_names[idx]; ++idx) {
        const char *wanted = candidate_names[idx];
        for (uint32_t i = 0; i < img_count; ++i) {
            const char *img_name = _dyld_get_image_name(i);
            if (!MatchesModuleCandidateName(img_name, wanted))
                continue;
            const auto *hdr = reinterpret_cast<const struct mach_header_64 *>(_dyld_get_image_header(i));
            if (!hdr || hdr->magic != MH_MAGIC_64)
                continue;
            const intptr_t slide = _dyld_get_image_vmaddr_slide(i);
            const auto *cmds_begin = reinterpret_cast<const uint8_t *>(hdr + 1);
            const auto *cmds_end = cmds_begin + hdr->sizeofcmds;
            const uint8_t *cmd_ptr = cmds_begin;
            for (uint32_t c = 0; c < hdr->ncmds; ++c) {
                if (static_cast<size_t>(cmds_end - cmd_ptr) < sizeof(struct load_command))
                    break;
                const auto *cmd = reinterpret_cast<const struct load_command *>(cmd_ptr);
                if (cmd->cmdsize < sizeof(struct load_command) ||
                    cmd->cmdsize > static_cast<size_t>(cmds_end - cmd_ptr)) {
                    break;
                }
                if (cmd->cmd == LC_SEGMENT_64 && cmd->cmdsize >= sizeof(struct segment_command_64)) {
                    const auto *seg = reinterpret_cast<const struct segment_command_64 *>(cmd);
                    if (seg->vmsize > 0 && (seg->initprot & VM_PROT_READ) != 0) {
                        auto *seg_base = reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(seg->vmaddr) + slide);
                        readable_spans_out.push_back(MemorySpan{seg_base, static_cast<size_t>(seg->vmsize)});
                        if ((seg->initprot & VM_PROT_EXECUTE) != 0) {
                            exec_spans_out.push_back(MemorySpan{seg_base, static_cast<size_t>(seg->vmsize)});
                        }
                    }
                }
                cmd_ptr += cmd->cmdsize;
            }
            if (!exec_spans_out.empty()) {
                if (matched_name_out)
                    *matched_name_out = wanted;
                if (matched_path_out)
                    *matched_path_out = img_name;
                return true;
            }
            readable_spans_out.clear();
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

            const char *hit = nullptr;
            for (size_t i = 0; c->candidates[i]; ++i) {
                if (MatchesModuleCandidateName(info->dlpi_name, c->candidates[i])) {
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

bool HasConfigIdImmediateInstruction(const uint8_t *code_begin, size_t window_len, uint8_t id_byte) noexcept {
    const uint8_t id32[4] = {id_byte, 0u, 0u, 0u};
    for (size_t k = 0; k < window_len; ++k) {
        // CMP r/m, imm8 (80/83 F8..FF <id>)
        if (k + 2 < window_len &&
            (code_begin[k] == 0x83u || code_begin[k] == 0x80u) &&
            (code_begin[k + 1] >= 0xF8u) &&
            code_begin[k + 2] == id_byte) {
            return true;
        }
        // MOV ECX/EDX/R8D, imm32 (B8..BF <id 0 0 0>) or CMP EAX, imm32 (3D <id 0 0 0>)
        if (k + 4 < window_len &&
            ((code_begin[k] >= 0xB8u && code_begin[k] <= 0xBFu) || code_begin[k] == 0x3Du) &&
            std::memcmp(code_begin + k + 1, id32, 4) == 0) {
            return true;
        }
    }
    return false;
}

bool ApplyNetworkingSocketsPatch(const std::vector<MemorySpan> &exec_spans, const std::vector<MemorySpan> &readable_spans) noexcept {
    static const PatternSpec kPatterns[] = {
        {{0x84, 0xDB, 0x75, 0x11, 0x48, 0x8B, 0x40, 0x20}, "xxxxxxxx", 8, 2, 0x75, 0x74, "TEST BL,BL + JNZ 0x11"},
        {{0x84, 0xDB, 0x75, 0x00, 0x48, 0x8B, 0x40, 0x20}, "xxx?xxxx", 8, 2, 0x75, 0x74, "TEST BL,BL + JNZ ?"},
        {{0x84, 0x00, 0x75, 0x00, 0x48, 0x8B, 0x40, 0x20}, "x?x?xxxx", 8, 2, 0x75, 0x74, "TEST ?,? + JNZ ?"},
        {{0x84, 0xDB, 0x74, 0x00, 0x48, 0x8B, 0x40, 0x20}, "xxx?xxxx", 8, 2, 0x74, 0x75, "TEST BL,BL + JZ ?"},
        {{0x84, 0x00, 0x74, 0x00, 0x48, 0x8B, 0x40, 0x20}, "x?x?xxxx", 8, 2, 0x74, 0x75, "TEST ?,? + JZ ?"},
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

    // String + config struct xref fallback within mapped readable/executable spans only (strict unique match required).
    constexpr const char kTargetStr[] = "IP_AllowWithoutAuth";
    constexpr size_t kStrLen = sizeof(kTargetStr);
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
        GBE_DIAG_DEBUG("PATCH_NETSOCK", "Fallback skipped: string '%s' not found", kTargetStr);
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
        GBE_DIAG_DEBUG("PATCH_NETSOCK", "Fallback skipped: config struct xref not found");
        return false;
    }

    uint8_t *unique_hit = nullptr;
    size_t candidate_count = 0;
    for (const MemorySpan &span : exec_spans) {
        if (span.size < 8) continue;
        for (size_t i = 0; i <= span.size - 8; ++i) {
            if (span.base[i] != 0x84) continue;
            const uint8_t jmp = span.base[i + 2];
            if (jmp != 0x75 && jmp != 0x74) continue;
            if (span.base[i + 4] != 0x48 || span.base[i + 5] != 0x8B ||
                span.base[i + 6] != 0x40 || span.base[i + 7] != 0x20) continue;

            const size_t back_limit = (i > 128) ? 128 : i;
            if (!HasConfigIdImmediateInstruction(span.base + (i - back_limit), back_limit, static_cast<uint8_t>(config_id)))
                continue;

            unique_hit = span.base + i;
            ++candidate_count;
        }
    }

    if (candidate_count == 1 && unique_hit) {
        const uint8_t jmp = unique_hit[2];
        const uint8_t replacement = (jmp == 0x75) ? 0x74 : 0x75;
        if (PatchByteSafe(unique_hit + 2, jmp, replacement)) {
            GBE_DIAG_INFO("PATCH_NETSOCK", "Applied unique string-xref fallback patch (configId=0x%02X) at %p",
                          config_id, static_cast<void *>(unique_hit));
            return true;
        }
    }

    GBE_DIAG_DEBUG("PATCH_NETSOCK", "No unique binary pattern match for console net_option visibility (candidates=%zu; API config handles LAN auth)",
                   candidate_count);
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
    static const uint8_t kExact[]         = {0x85, 0xC0, 0x74, 0x26, 0xC6, 0x05, 0, 0, 0, 0, 0x01, 0x33, 0xC0, 0x83, 0xF8, 0x01};
    static const uint8_t kExactPatched[]  = {0x85, 0xC0, 0x74, 0x26, 0xC6, 0x05, 0, 0, 0, 0, 0x00, 0x33, 0xC0, 0x83, 0xF8, 0x01};
    static const uint8_t kFlex[]          = {0x85, 0xC0, 0x74, 0x00, 0xC6, 0x05, 0, 0, 0, 0, 0x01, 0x33, 0xC0, 0x83, 0xF8, 0x01};
    static const uint8_t kLongJe[]        = {0x85, 0xC0, 0x0F, 0x84, 0, 0, 0, 0, 0xC6, 0x05, 0, 0, 0, 0, 0x01, 0x33, 0xC0, 0x83, 0xF8, 0x01};

    size_t matches = 0;
    if (FindUniquePatternInSpans(exec_spans, kExactPatched, "xxxxxx????xxxxxx", sizeof(kExactPatched), &matches)) {
        GBE_DIAG_INFO("PATCH_VAC", "VAC secure flag already patched in client module");
        return true;
    }
    if (uint8_t *hit = FindUniquePatternInSpans(exec_spans, kExact, "xxxxxx????xxxxxx", sizeof(kExact), &matches)) {
        return PatchByteSafe(hit + 10, 0x01, 0x00);
    }
    if (uint8_t *hit = FindUniquePatternInSpans(exec_spans, kFlex, "xxx?xx????xxxxxx", sizeof(kFlex), &matches)) {
        return PatchByteSafe(hit + 10, 0x01, 0x00);
    }
    if (uint8_t *hit = FindUniquePatternInSpans(exec_spans, kLongJe, "xxxx????xx????xxxxxx", sizeof(kLongJe), &matches)) {
        return PatchByteSafe(hit + 14, 0x01, 0x00);
    }

    GBE_DIAG_WARN("PATCH_VAC", "No unique VAC secure flag pattern found in client module (last_matches=%zu)", matches);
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

    static const uint8_t kShort[] = {0x44, 0x3B, 0xC0, 0x74, 0x04, 0x32, 0xC0, 0xEB, 0x13};
    uint8_t *unique_base = nullptr;
    size_t unique_tail_off = 0;
    size_t candidate_count = 0;
    for (const MemorySpan &span : exec_spans) {
        if (span.size < 48) continue;
        for (size_t i = 0; i + 48 <= span.size; ++i) {
            if (std::memcmp(span.base + i, kShort, sizeof(kShort)) != 0)
                continue;
            for (size_t off = 16; off <= 40; ++off) {
                if (span.base[i + off] == 0x85 && span.base[i + off + 1] == 0xC0 &&
                    span.base[i + off + 2] == 0x0F && span.base[i + off + 3] == 0x94 && span.base[i + off + 4] == 0xC0) {
                    unique_base = span.base + i;
                    unique_tail_off = off + 2;
                    ++candidate_count;
                    break;
                }
            }
        }
    }

    if (candidate_count == 1 && unique_base) {
        if (unique_base[3] == 0x74 && !PatchByteSafe(unique_base + 3, 0x74, 0xEB))
            return false;
        if (std::memcmp(unique_base + unique_tail_off, kNewTail, sizeof(kNewTail)) == 0)
            return true;
        return PatchBytesSafe(unique_base + unique_tail_off, kOldTail, kNewTail, sizeof(kOldTail));
    }

    GBE_DIAG_WARN("PATCH_HLTV", "No unique HLTV relay validation tail in engine2 executable sections (candidates=%zu)", candidate_count);
    return false;
}

class PatchCoordinator {
public:
    void Schedule(uint32_t app_id, bool enable_netsock, bool enable_dota) noexcept {
        if (!enable_netsock && !enable_dota)
            return;

        std::thread stale_worker;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            if (started_ && !worker_finished_.load(std::memory_order_acquire)) {
                // Allow dynamic upgrade (e.g. setAppID(570) after an earlier netsock-only schedule).
                if (enable_netsock) enable_netsock_ = true;
                if (enable_dota) enable_dota_ = true;
                if (app_id != 0) app_id_ = app_id;
                return;
            }
            if (worker_.joinable()) {
                stale_worker = std::move(worker_);
            }
        }
        if (stale_worker.joinable()) {
            stale_worker.join();
        }

        std::lock_guard<std::mutex> lock(mtx_);
        if (started_ && !worker_finished_.load(std::memory_order_acquire))
            return;
        started_ = true;
        stop_requested_ = false;
        worker_finished_.store(false, std::memory_order_relaxed);
        app_id_ = app_id;
        enable_netsock_ = enable_netsock;
        enable_dota_ = enable_dota;

        try {
            worker_ = std::thread([this]() { WorkerEntry(); });
        } catch (...) {
            started_ = false;
            worker_finished_.store(true, std::memory_order_relaxed);
            GBE_DIAG_ERROR("PATCH", "Failed to spawn runtime patch worker thread");
        }
    }

    void Shutdown(bool avoid_thread_join) noexcept {
        std::thread to_join;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            stop_requested_ = true;
            cv_.notify_all();
            if (!avoid_thread_join && worker_.joinable()) {
                to_join = std::move(worker_);
                started_ = false;
            } else if (avoid_thread_join && worker_.joinable()) {
                // Never call std::thread::join() while holding the Windows Loader Lock (DllMain).
                worker_.detach();
                started_ = false;
            } else {
                started_ = false;
            }
        }
        if (to_join.joinable()) {
            to_join.join();
        }
    }

private:
    void WorkerEntry() noexcept {
#ifdef __WINDOWS__
        // Pin our own DLL module while the worker executes so a detached FreeLibrary unload
        // cannot unmap our code pages before WorkerLoop returns.
        HMODULE pinned_self = nullptr;
        const BOOL pinned = GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
            reinterpret_cast<LPCWSTR>(&MatchesModuleCandidateName),
            &pinned_self);
#endif
        WorkerLoop();
        worker_finished_.store(true, std::memory_order_release);
#ifdef __WINDOWS__
        if (pinned && pinned_self) {
            bool is_detached = false;
            {
                std::lock_guard<std::mutex> lock(mtx_);
                is_detached = !worker_.joinable();
            }
            if (is_detached) {
                FreeLibraryAndExitThread(pinned_self, 0);
            }
            FreeLibrary(pinned_self);
        }
#endif
    }

    void WorkerLoop() noexcept {
        bool netsock_done = false;
        bool vac_done = false;
        bool hltv_done = false;
        uint32_t cur_app_id = 0;
        {
            std::lock_guard<std::mutex> lock(mtx_);
            cur_app_id = app_id_;
            netsock_done = !enable_netsock_;
            vac_done = !enable_dota_;
            hltv_done = !enable_dota_;
        }

        GBE_DIAG_INFO("PATCH", "Patch supervisor started (app_id=%u, netsock=%d, dota_patches=%d)",
                      cur_app_id, netsock_done ? 0 : 1, vac_done ? 0 : 1);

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
        bool netsock_post_init_verified = netsock_done;

        for (int tick = 0; tick < 1200; ++tick) {
            {
                std::lock_guard<std::mutex> lock(mtx_);
                if (stop_requested_) {
                    GBE_DIAG_DEBUG("PATCH", "Patch supervisor stopped cleanly on shutdown");
                    return;
                }
                if (enable_dota_ && cur_app_id != app_id_) {
                    cur_app_id = app_id_;
                }
            }

            if (!netsock_done && tick < 300) {
                const char *matched = nullptr;
                std::string matched_path;
                if (QueryLoadedModuleSpans(kNetSockNames, exec_spans, readable_spans, &matched, &matched_path)) {
                    GBE_DIAG_INFO("PATCH_NETSOCK", "Found %s path='%s' (exec_spans=%zu, readable_spans=%zu)",
                                  matched, matched_path.c_str(), exec_spans.size(), readable_spans.size());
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
                std::string matched_path;
                if (QueryLoadedModuleSpans(kClientNames, exec_spans, readable_spans, &matched, &matched_path)) {
                    GBE_DIAG_INFO("PATCH_VAC", "Found %s path='%s' (exec_spans=%zu)", matched, matched_path.c_str(), exec_spans.size());
                    ApplyDotaVacSecureFlagPatch(exec_spans);
                    vac_done = true;
                }
            }

            if (!hltv_done) {
                const char *matched = nullptr;
                std::string matched_path;
                if (QueryLoadedModuleSpans(kEngine2Names, exec_spans, readable_spans, &matched, &matched_path)) {
                    GBE_DIAG_INFO("PATCH_HLTV", "Found %s path='%s' (exec_spans=%zu)", matched, matched_path.c_str(), exec_spans.size());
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
    std::atomic<bool> worker_finished_{true};
    uint32_t app_id_{0};
    bool enable_netsock_{false};
    bool enable_dota_{false};
    bool started_{false};
    bool stop_requested_{false};
};

// Intentional leaky singleton: guarantees CppRuntimeTrick / RegularRuntimeCleanup / DllMain
// shutdown calls never lock an already-destroyed std::mutex during __cxa_finalize.
PatchCoordinator &GetCoordinator() noexcept {
    static PatchCoordinator *coord = new PatchCoordinator();
    return *coord;
}

} // namespace

void ScheduleRuntimePatches(uint32_t app_id) noexcept {
    if (const char *disable = std::getenv("GBE_DISABLE_PATCHES");
        disable && (std::strcmp(disable, "1") == 0 || std::strcmp(disable, "true") == 0)) {
        GBE_DIAG_INFO("PATCH", "Runtime binary patches disabled via GBE_DISABLE_PATCHES");
        return;
    }

    const profiles::AppRuntimePolicy policy = profiles::GetAppRuntimePolicy(app_id);
    bool enable_netsock = policy.enable_netsock_lan_patch;
    if (!enable_netsock) {
        if (const char *force_ns = std::getenv("GBE_FORCE_NETSOCK_PATCH");
            force_ns && (std::strcmp(force_ns, "1") == 0 || std::strcmp(force_ns, "true") == 0)) {
            enable_netsock = true;
        }
    }
    const bool enable_dota = policy.enable_dota_binary_patches;
    if (!enable_netsock && !enable_dota)
        return;

    GetCoordinator().Schedule(app_id, enable_netsock, enable_dota);
}

void ShutdownRuntimePatches(bool avoid_thread_join) noexcept {
    GetCoordinator().Shutdown(avoid_thread_join);
}

} // namespace patches
} // namespace gbe
