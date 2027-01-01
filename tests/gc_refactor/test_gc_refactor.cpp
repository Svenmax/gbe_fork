#include "diag/gbe_diag_log.h"
#include "diag/gc_packet_recorder.h"
#include "gc_common/gc_wire_envelope.h"
#include "gc_common/gc_message_router.h"
#include "gc_common/gc_message_queue.h"
#include "gc_common/vpk_vdf_reader.h"
#include "dota2/econ_unlock_items.h"
#include "dota2/dota_session_hub.h"
#include "dota2/econ_item_persistence_policy.h"
#include "dll/gbe_dota_reconnect_shared.h"
#include "dll/lan_ip_filter.h"
#include "patches/binary_patch_engine.h"
#include "game_profiles/app_profile_policy.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32) && !defined(__WINDOWS__)
#define __WINDOWS__ 1
#endif

#ifdef __linux__
#include <sys/mman.h>
#include <unistd.h>
#endif

// Stub required by dota2/econ_unlock_items.cpp when linked standalone outside libsteam_api.
std::string get_full_program_path() {
    return "./";
}

namespace {

int g_failures = 0;

#define CHECK_TRUE(expr) \
    do { \
        if (!(expr)) { \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, #expr); \
            ++g_failures; \
        } \
    } while (0)

#define CHECK_EQ(a, b) \
    do { \
        const auto _va = (a); \
        const auto _vb = (b); \
        if (!(_va == _vb)) { \
            std::fprintf(stderr, "[FAIL] %s:%d: %s != %s\n", __FILE__, __LINE__, #a, #b); \
            ++g_failures; \
        } \
    } while (0)

void TestDiagLogger() {
    // 0. Opt-in default: when GBE_LOG, GBE_LOG_PATH, and GBE_TRACE_PACKETS are all unset,
    //    default level is Off and no log file is created on disk.
#ifdef __WINDOWS__
    _putenv_s("GBE_LOG_PATH", "");
    _putenv_s("GBE_LOG", "");
    _putenv_s("GBE_LOG_FILTER", "");
    _putenv_s("GBE_TRACE_PACKETS", "");
#else
    unsetenv("GBE_LOG_PATH");
    unsetenv("GBE_LOG");
    unsetenv("GBE_LOG_FILTER");
    unsetenv("GBE_TRACE_PACKETS");
#endif
    gbe::diag::ResetForTesting();
    CHECK_EQ(static_cast<int>(gbe::diag::GetLevel()), static_cast<int>(gbe::diag::Level::Off));
    CHECK_TRUE(!gbe::diag::IsEnabled(gbe::diag::Level::Error, "ANY_SCOPE"));
    GBE_DIAG_ERROR("ANY_SCOPE", "must_not_create_file_when_off");
    CHECK_EQ(std::string(gbe::diag::GetActiveLogPath()), std::string());

    // 1. Default path without GBE_LOG_PATH appends a unique 8-digit per-run random suffix
#ifdef __WINDOWS__
    _putenv_s("GBE_LOG_PATH", "");
    _putenv_s("GBE_LOG", "debug");
    _putenv_s("GBE_LOG_FILTER", "");
#else
    unsetenv("GBE_LOG_PATH");
    setenv("GBE_LOG", "debug", 1);
    unsetenv("GBE_LOG_FILTER");
#endif
    gbe::diag::ResetForTesting();
    // GC_POLL is suppressed by default at Debug level, but enabled at Trace level
    CHECK_TRUE(!gbe::diag::IsEnabled(gbe::diag::Level::Debug, "GC_POLL"));
    gbe::diag::SetLevel(gbe::diag::Level::Trace);
    CHECK_TRUE(gbe::diag::IsEnabled(gbe::diag::Level::Trace, "GC_POLL"));
    gbe::diag::SetLevel(gbe::diag::Level::Debug);

    const std::string run_id_1(gbe::diag::GetLogRunId());
    const std::string active_path_1(gbe::diag::GetActiveLogPath());
    CHECK_EQ(run_id_1.size(), static_cast<size_t>(8));
    for (char c : run_id_1) {
        CHECK_TRUE(c >= '0' && c <= '9');
    }
    char expected_name_1[64]{};
    gbe::diag::FormatDefaultLogFileName(run_id_1.c_str(), expected_name_1, sizeof(expected_name_1));
    CHECK_EQ(std::string(expected_name_1), "gbe_gc_debug_" + run_id_1 + ".log");
    CHECK_TRUE(active_path_1.find(expected_name_1) != std::string::npos);

    GBE_DIAG_INFO("RUN1_SCOPE", "first_run_marker");
    gbe::diag::Flush();
    {
        std::ifstream in1(active_path_1);
        std::string content1((std::istreambuf_iterator<char>(in1)), std::istreambuf_iterator<char>());
        CHECK_TRUE(content1.find("[DIAG_INIT] log_opened run_id=" + run_id_1) != std::string::npos);
        CHECK_TRUE(content1.find("[RUN1_SCOPE] first_run_marker") != std::string::npos);
    }

    // Second run generates a distinct random suffix and separate file
    gbe::diag::ResetForTesting();
    const std::string run_id_2(gbe::diag::GetLogRunId());
    const std::string active_path_2(gbe::diag::GetActiveLogPath());
    CHECK_EQ(run_id_2.size(), static_cast<size_t>(8));
    CHECK_TRUE(run_id_1 != run_id_2);
    CHECK_TRUE(active_path_1 != active_path_2);
    gbe::diag::ResetForTesting();
    std::remove(active_path_1.c_str());
    std::remove(active_path_2.c_str());

    // 2. Explicit GBE_LOG_PATH override auto-enables Debug even when GBE_LOG is unset, plus scope filter rules
#ifdef __WINDOWS__
    const char *log_path = "test_gbe_diag_tmp.log";
    _putenv_s("GBE_LOG_PATH", log_path);
    _putenv_s("GBE_LOG", "");
    _putenv_s("GBE_LOG_FILTER", "-SUPPRESSED_SCOPE");
#else
    const char *log_path = "/tmp/test_gbe_diag_tmp.log";
    std::remove(log_path);
    setenv("GBE_LOG_PATH", log_path, 1);
    unsetenv("GBE_LOG");
    setenv("GBE_LOG_FILTER", "-SUPPRESSED_SCOPE", 1);
#endif
    gbe::diag::ResetForTesting();
    CHECK_EQ(static_cast<int>(gbe::diag::GetLevel()), static_cast<int>(gbe::diag::Level::Debug));
    CHECK_TRUE(gbe::diag::IsEnabled(gbe::diag::Level::Info, "TEST_SCOPE"));
    CHECK_TRUE(!gbe::diag::IsEnabled(gbe::diag::Level::Debug, "SUPPRESSED_SCOPE"));
    CHECK_TRUE(!gbe::diag::IsEnabled(gbe::diag::Level::Trace, "TEST_SCOPE"));

    GBE_DIAG_INST(gbe::diag::Level::Info, "CLIENT_GC", reinterpret_cast<const void *>(0x1234), "TEST_SCOPE", "hello %d", 42);
    GBE_DIAG_DEBUG("SUPPRESSED_SCOPE", "should_not_appear");

    // Verify symbolic EMsg lookup (strictly isolated by AppID!) & GC Packet Flight Recorder
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(570u, 7038u)), std::string("k_EMsgGCPracticeLobbyCreate"));
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(570u, 4513u)), std::string("k_EMsgGCLobbyInviteResponse"));
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(570u, 2569u)), std::string("k_EMsgClientToGCEquipItems"));
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(570u, 7034u)), std::string("k_EMsgGCConnectedPlayers"));
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(730u, 9110u)), std::string("k_EMsgGCCStrike15_v2_MatchmakingGC2ClientHello"));
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(730u, 7038u)), std::string("UNKNOWN_EMSG"));
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(440u, 7038u)), std::string("UNKNOWN_EMSG"));
    gbe::diag::SetPacketRecorderEnabled(true);
    const uint8_t sample_pkt[] = {0x08, 0x01};
    gbe::diag::RecordGcPacket(gbe::diag::PacketDir::SendToGc, false, reinterpret_cast<const void *>(0x1234),
                              570u, 7038u | 0x80000000u, false, true, 0x99ULL, sample_pkt, sizeof(sample_pkt));
    gbe::diag::SetPacketRecorderEnabled(false);

    gbe::diag::Flush();

    std::ifstream in(log_path);
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK_TRUE(content.find("][p:") != std::string::npos);
    CHECK_TRUE(content.find("][t:") != std::string::npos);
    CHECK_TRUE(content.find("[CLIENT_GC:") != std::string::npos);
    CHECK_TRUE(content.find("[TEST_SCOPE] hello 42") != std::string::npos);
    CHECK_TRUE(content.find("[GC_PKT_TAP] TX->GC app=570 emsg=7038(k_EMsgGCPracticeLobbyCreate)") != std::string::npos);
    CHECK_TRUE(content.find("should_not_appear") == std::string::npos);
    in.close();
    std::remove(log_path);
#ifdef __WINDOWS__
    _putenv_s("GBE_LOG_PATH", "");
    _putenv_s("GBE_LOG_FILTER", "");
#else
    unsetenv("GBE_LOG_PATH");
    unsetenv("GBE_LOG_FILTER");
#endif
    gbe::diag::ResetForTesting();
}

void TestGcWireDirectAndWrappedRoundtrip() {
    using namespace gbe::gc;

    // 1. Direct frame roundtrip (e.g., 4512 InviteToLobby with source job)
    std::string req_body;
    AppendProtoFixed64(req_body, 1u, 76561198012345678ULL);
    AppendProtoVarInt(req_body, 2u, 6120u);

    std::string direct_frame;
    AppendFixed32LE(direct_frame, 4512u | kProtoMask);
    std::string direct_hdr;
    AppendProtoFixed64(direct_hdr, 10u, 0xABCDEF0123456789ULL); // job_id_source (field 10)
    AppendFixed32LE(direct_frame, static_cast<uint32_t>(direct_hdr.size()));
    direct_frame.append(direct_hdr);
    direct_frame.append(req_body);

    GcDecodedPacket decoded_direct{};
    CHECK_TRUE(DecodeDirectGcPacket(570u, 76561198000000001ULL, 4512u | kProtoMask,
                                    direct_frame.data(), static_cast<uint32_t>(direct_frame.size()), decoded_direct));
    CHECK_TRUE(decoded_direct.valid);
    CHECK_TRUE(!decoded_direct.delivery.wrapped);
    CHECK_EQ(decoded_direct.inner_emsg, 4512u);
    CHECK_TRUE(decoded_direct.has_source_job);
    CHECK_EQ(decoded_direct.source_job_id, 0xABCDEF0123456789ULL);
    CHECK_EQ(decoded_direct.body, req_body);

    // 2. Wrapped 5452 (ClientToGC) -> DecodeWrappedClientToGcPacket -> BuildOutboundGcReply (5453 ClientFromGC)
    // Verifies both Dota 2 (570) and CS:GO (730) compatibility!
    for (uint32_t test_app_id : {570u, 730u}) {
        std::string outer_hdr;
        AppendProtoFixed64(outer_hdr, 1u, 76561198000000001ULL);
        AppendProtoVarInt(outer_hdr, 2u, 0x13579u); // client_sessionid

        std::string outer_body;
        AppendProtoVarInt(outer_body, 1u, test_app_id);
        AppendProtoVarInt(outer_body, 2u, 4513u | kProtoMask);
        // Inner frame for 4513 (LobbyInviteResponse — previously unreachable in legacy wrapped whitelist!)
        std::string inner_4513;
        AppendFixed32LE(inner_4513, 4513u | kProtoMask);
        AppendFixed32LE(inner_4513, static_cast<uint32_t>(direct_hdr.size()));
        inner_4513.append(direct_hdr);
        inner_4513.append("invite_accept_payload");
        AppendProtoString(outer_body, 3u, inner_4513);

        std::string wrapped_5452;
        AppendFixed32LE(wrapped_5452, kEMsgClientToGC | kProtoMask);
        AppendFixed32LE(wrapped_5452, static_cast<uint32_t>(outer_hdr.size()));
        wrapped_5452.append(outer_hdr);
        wrapped_5452.append(outer_body);

        GcDecodedPacket decoded_wrapped{};
        CHECK_TRUE(DecodeWrappedClientToGcPacket(test_app_id, 76561198000000001ULL,
                                                 wrapped_5452.data(), static_cast<uint32_t>(wrapped_5452.size()), decoded_wrapped));
        CHECK_TRUE(decoded_wrapped.valid);
        CHECK_TRUE(decoded_wrapped.delivery.wrapped);
        CHECK_EQ(decoded_wrapped.delivery.app_id, test_app_id);
        CHECK_EQ(decoded_wrapped.inner_emsg, 4513u);
        CHECK_TRUE(decoded_wrapped.has_source_job);
        CHECK_EQ(decoded_wrapped.source_job_id, 0xABCDEF0123456789ULL);
        CHECK_EQ(decoded_wrapped.body, std::string("invite_accept_payload"));

        uint32_t out_msg_type = 0;
        std::string out_payload;
        CHECK_TRUE(BuildOutboundGcReply(decoded_wrapped.delivery, 4502u, true, decoded_wrapped.source_job_id,
                                        "reply_ok", out_msg_type, out_payload));
        CHECK_EQ(out_msg_type, (kEMsgClientFromGC | kProtoMask));
        CHECK_TRUE(out_payload.size() > 24u);
    }
}

void TestGcMessageRouterGuards() {
    using namespace gbe::gc;

    struct DummyCtx {
        uint32_t last_emsg{0};
        int call_count{0};
    };

    GcMessageRouter<DummyCtx> router;
    CHECK_TRUE(router.Register(4512u, "InviteToLobby", [](DummyCtx &c, const GcDecodedPacket &p) {
        c.last_emsg = p.inner_emsg;
        ++c.call_count;
        return true;
    }));
    CHECK_TRUE(router.Register(4513u, "LobbyInviteResponse", [](DummyCtx &c, const GcDecodedPacket &p) {
        c.last_emsg = p.inner_emsg;
        ++c.call_count;
        return true;
    }));
    CHECK_TRUE(router.Register(1087u, "AddSocketDirectOnly", [](DummyCtx &c, const GcDecodedPacket &p) {
        c.last_emsg = p.inner_emsg;
        ++c.call_count;
        return true;
    }, /*allow_direct=*/true, /*allow_wrapped=*/false));

    // Duplicate registration for 4512 must be rejected!
    CHECK_TRUE(!router.Register(4512u | kProtoMask, "DuplicateShadowHandler", [](DummyCtx &, const GcDecodedPacket &) {
        return false;
    }));

    DummyCtx ctx{};
    GcDecodedPacket pkt{};
    pkt.valid = true;
    pkt.inner_emsg = 4512u;
    pkt.delivery = GcDeliveryContext::Wrapped(570u, 1ULL, "\x01");
    CHECK_TRUE(router.Dispatch(ctx, pkt));
    CHECK_EQ(ctx.last_emsg, 4512u);
    CHECK_EQ(ctx.call_count, 1);

    // Direct-only route must reject wrapped packet without falling through to any other route!
    pkt.inner_emsg = 1087u;
    CHECK_TRUE(!router.Dispatch(ctx, pkt));
    CHECK_EQ(ctx.call_count, 1);

    // Unregistered EMsg must return false (prevents legacy 7047 blind fallthrough bug).
    pkt.inner_emsg = 99999u;
    CHECK_TRUE(!router.Dispatch(ctx, pkt));
    CHECK_EQ(ctx.call_count, 1);
}

void TestVpkAndVdfItemExtraction() {
    const std::string sample_vdf = R"VDF(
    // Valve KeyValues test schema
    "items_game"
    {
        "attributes"
        {
            "400"
            {
                "name" "unlock_style_1"
            }
        }
        "prefabs"
        {
            "arcana_wearable"
            {
                "prefab" "wearable"
            }
        }
        "items"
        {
            "101"
            {
                "name" "Blade of Testing"
                "prefab" "arcana_wearable"
                "styles"
                {
                    "0" { "name" "Style0" }
                    "1"
                    {
                        "name" "Style1"
                        "unlock" { "type" "gem" }
                    }
                }
            }
            "202"
            {
                "name" "Test Treasure"
                "prefab" "treasure_chest"
                "static_attributes"
                {
                    "treasure loot list" "treasure_list_alpha"
                }
            }
            "999"
            {
                "name" "Excluded Tournament Ticket"
                "prefab" "ticket league"
                "player_loadout" "1"
            }
        }
        "loot_lists"
        {
            "treasure_list_alpha"
            {
                "Blade of Testing" "1"
            }
        }
    }
    )VDF";

    gbe::vdf::Node root;
    CHECK_TRUE(gbe::vdf::ParseText(sample_vdf, root));

    const GBE_DotaStyleUnlockInfo unlock_info = GBE_FindStyleUnlockAttributes(root);
    CHECK_TRUE(unlock_info.found);
    CHECK_EQ(unlock_info.attr_def_index[1], 400u);

    GBE_DotaStyleDiag diag{};
    const std::vector<GBE_DotaItemDef> defs = GBE_ExtractDotaItemDefs(root, &diag);
    CHECK_EQ(defs.size(), static_cast<size_t>(2)); // 101 + 202 included; 999 excluded by league/ticket blacklist!
    CHECK_EQ(defs[0].def_index, 101u);
    CHECK_EQ(defs[0].num_styles, static_cast<uint8_t>(2));
    CHECK_EQ(defs[0].locked_styles_mask, (1u << 1));

    const GBE_DotaLootListData loot = GBE_ExtractLootListData(root);
    CHECK_EQ(loot.name_to_def.at("Blade of Testing"), 101u);
    CHECK_EQ(loot.treasure_to_loot_list.at(202u), std::string("treasure_list_alpha"));
    CHECK_EQ(loot.loot_lists.at("treasure_list_alpha").size(), static_cast<size_t>(1));

    // Also test minimal inline VPK v2 archive extraction (archive_index = 0x7FFF embedded after tree).
#ifdef __WINDOWS__
    const std::string vpk_path = "test_pak01_dir.vpk";
#else
    const std::string vpk_path = "/tmp/test_pak01_dir.vpk";
#endif
    std::string tree;
    auto push_cstr = [&](const char *s) { tree.append(s, std::strlen(s) + 1); };
    push_cstr("txt");
    push_cstr("scripts/items");
    push_cstr("items_game");
    const uint32_t crc = 0;
    const uint16_t preload = 0;
    const uint16_t archive_idx = 0x7FFFu;
    const uint32_t offset = 0;
    const uint32_t length = static_cast<uint32_t>(sample_vdf.size());
    const uint16_t term = 0xFFFFu;
    tree.append(reinterpret_cast<const char *>(&crc), 4);
    tree.append(reinterpret_cast<const char *>(&preload), 2);
    tree.append(reinterpret_cast<const char *>(&archive_idx), 2);
    tree.append(reinterpret_cast<const char *>(&offset), 4);
    tree.append(reinterpret_cast<const char *>(&length), 4);
    tree.append(reinterpret_cast<const char *>(&term), 2);
    push_cstr(""); // end files
    push_cstr(""); // end paths
    push_cstr(""); // end extensions

    {
        std::ofstream out(vpk_path, std::ios::binary);
        const uint32_t hdr[7] = {0x55AA1234u, 2u, static_cast<uint32_t>(tree.size()),
                                 static_cast<uint32_t>(sample_vdf.size()), 0u, 0u, 0u};
        out.write(reinterpret_cast<const char *>(hdr), sizeof(hdr));
        out.write(tree.data(), static_cast<std::streamsize>(tree.size()));
        out.write(sample_vdf.data(), static_cast<std::streamsize>(sample_vdf.size()));
    }

    std::string extracted;
    CHECK_TRUE(gbe::vpk::ExtractFileFromVpk(vpk_path, "txt", "scripts/items", "items_game", extracted));
    CHECK_EQ(extracted, sample_vdf);
    std::remove(vpk_path.c_str());
}

void TestBinaryPatchSpansAndProfiles() {
    // Disjoint executable spans (simulating separate ELF PT_LOAD PF_X segments without touching guard pages).
    uint8_t seg1[32]{};
    uint8_t seg2[32]{0x10, 0x20, 0x84, 0xDB, 0x75, 0x11, 0x48, 0x8B, 0x40, 0x20, 0x90};
    std::vector<gbe::patches::MemorySpan> spans = {
        {seg1, sizeof(seg1)},
        {seg2, sizeof(seg2)},
    };
    const uint8_t pat[] = {0x84, 0x00, 0x75, 0x00, 0x48, 0x8B, 0x40, 0x20};
    size_t total_matches = 0;
    uint8_t *hit = gbe::patches::FindUniquePatternInSpans(spans, pat, "x?x?xxxx", sizeof(pat), &total_matches);
    CHECK_EQ(total_matches, static_cast<size_t>(1));
    CHECK_TRUE(hit == seg2 + 2);

    // Verify module basename & versioned SONAME matcher (must NEVER match substring collisions like steamclient.so vs client.so!).
    CHECK_TRUE(!gbe::patches::MatchesModuleCandidateName("/usr/lib/steamclient.so", "client.so"));
    CHECK_TRUE(!gbe::patches::MatchesModuleCandidateName("C:\\Steam\\steamclient64.dll", "client.dll"));
    CHECK_TRUE(!gbe::patches::MatchesModuleCandidateName("C:\\Steam\\steamclient.dll", "client.dll"));
    CHECK_TRUE(gbe::patches::MatchesModuleCandidateName("/game/dota/bin/linuxsteamrt64/libclient.so", "libclient.so"));
    CHECK_TRUE(gbe::patches::MatchesModuleCandidateName("/lib/x86_64-linux-gnu/libc.so.6", "libc.so"));
    CHECK_TRUE(gbe::patches::MatchesModuleCandidateName("libc.so.6.1", "libc.so"));
    CHECK_TRUE(!gbe::patches::MatchesModuleCandidateName("/lib/libfoo.so.bak", "libfoo.so"));

#ifdef __linux__
    // Verify ELF PT_LOAD PF_R|PF_X discovery finds libc without bogus 100MB spans.
    static const char *const kLibcCandidates[] = {"libc.so", nullptr};
    std::vector<gbe::patches::MemorySpan> exec_spans;
    std::vector<gbe::patches::MemorySpan> read_spans;
    const char *matched = nullptr;
    CHECK_TRUE(gbe::patches::QueryLoadedModuleSpans(kLibcCandidates, exec_spans, read_spans, &matched));
    CHECK_TRUE(!exec_spans.empty());
    CHECK_TRUE(exec_spans[0].size > 0 && exec_spans[0].size < 50 * 1024 * 1024);

    // Verify PatchBytesSafe preserves original page PROT_WRITE permissions from /proc/self/maps
    // instead of blindly restoring PROT_READ | PROT_EXEC (which would fault on subsequent writes!).
    const long page_sz = ::sysconf(_SC_PAGESIZE);
    if (page_sz > 0) {
        void *rw_page = ::mmap(nullptr, static_cast<size_t>(page_sz), PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        CHECK_TRUE(rw_page != MAP_FAILED);
        if (rw_page != MAP_FAILED) {
            auto *bytes = static_cast<uint8_t *>(rw_page);
            bytes[0] = 0x74;
            bytes[1] = 0x10;
            const uint8_t expected_old[2] = {0x74, 0x10};
            const uint8_t replacement[2] = {0x90, 0x90};
            CHECK_TRUE(gbe::patches::PatchBytesSafe(bytes, expected_old, replacement, sizeof(replacement)));
            CHECK_EQ(bytes[0], static_cast<uint8_t>(0x90));
            CHECK_EQ(bytes[1], static_cast<uint8_t>(0x90));
            // Must STILL be writable without SIGSEGV!
            bytes[2] = 0xCC;
            CHECK_EQ(bytes[2], static_cast<uint8_t>(0xCC));
            ::munmap(rw_page, static_cast<size_t>(page_sz));
        }
    }
#endif

    // Verify AppID runtime policies for unknown (0), Dota 2 (570), CS:GO (730), and generic games (480).
    const auto zero_pol = gbe::profiles::GetAppRuntimePolicy(0u);
    CHECK_TRUE(!zero_pol.force_client_logged_on);
    CHECK_TRUE(!zero_pol.enable_netsock_lan_patch);
    CHECK_TRUE(!zero_pol.enable_dota_binary_patches);

    const auto dota_pol = gbe::profiles::GetAppRuntimePolicy(570u);
    CHECK_TRUE(dota_pol.force_client_logged_on);
    CHECK_TRUE(dota_pol.suppress_auth_ticket_cancel_broadcast);
    CHECK_TRUE(dota_pol.intercept_p2p_rendezvous_for_lan);
    CHECK_TRUE(dota_pol.enable_netsock_lan_patch);
    CHECK_TRUE(dota_pol.enable_dota_binary_patches);

    const auto csgo_pol = gbe::profiles::GetAppRuntimePolicy(730u);
    CHECK_TRUE(csgo_pol.force_client_logged_on);
    CHECK_TRUE(!csgo_pol.suppress_auth_ticket_cancel_broadcast);
    CHECK_TRUE(csgo_pol.enable_netsock_lan_patch);
    CHECK_TRUE(!csgo_pol.enable_dota_binary_patches);

    const auto classic = gbe::profiles::GetAppRuntimePolicy(4465480u);
    CHECK_EQ(classic.app_id, 4465480u);
    CHECK_TRUE(classic.force_client_logged_on && !classic.enable_dota_binary_patches);
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(4465480u, 9110u)), std::string("k_EMsgGCCStrike15_v2_MatchmakingGC2ClientHello"));
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(730u, 1059u)), std::string("k_EMsgGCAdjustItemEquippedState"));
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(4465480u, 1092u)), std::string("k_EMsgGCCasketItemAdd"));
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(730u, 9194u)), std::string("k_EMsgGCCStrike15_v2_ClientGCRankUpdate"));

    const auto spacewar_pol = gbe::profiles::GetAppRuntimePolicy(480u);
    CHECK_TRUE(!spacewar_pol.force_client_logged_on);
    CHECK_TRUE(!spacewar_pol.intercept_p2p_rendezvous_for_lan);
    CHECK_TRUE(!spacewar_pol.enable_netsock_lan_patch);
    CHECK_TRUE(!spacewar_pol.enable_dota_binary_patches);
}

void TestDotaSessionHubFsmAndReconnect() {
    auto &hub = gbe::dota::GetDotaSessionHub();
    hub.ResetAllForTests();

    GBE_DotaReconnectContext rctx{};
    CHECK_TRUE(!GBE_GetDotaReconnectContext(&rctx));

    // 1. Server GC publishes active in-game lobby (state=2, game_state=2)
    GBE_SharedDotaLobbyState srv{};
    srv.active = true;
    srv.lobby_id = 29822498642855090ULL;
    srv.state = 2u;
    srv.game_state = 2u;
    srv.server_id = 0x0140C18FCA587C01ULL;
    srv.connect = "192.168.1.10:27015";
    srv.owner_steam_id = 76561198000000001ULL;
    hub.PublishSharedLobby(srv, "test_server_ingame", /*is_server=*/true, nullptr);

    // Reconnect context must now be valid!
    CHECK_TRUE(GBE_GetDotaReconnectContext(&rctx));
    CHECK_EQ(rctx.server_id, 0x0140C18FCA587C01ULL);
    CHECK_EQ(rctx.game_state, 2u);
    CHECK_EQ(std::string(rctx.connect), std::string("192.168.1.10:27015"));

    // 2. Client GC publishing stale state=0/game_state=0 for SAME lobby_id must NOT regress Server GC state!
    GBE_SharedDotaLobbyState cli = srv;
    cli.state = 0u;
    cli.game_state = 0u;
    cli.server_id = 0ULL;
    hub.PublishSharedLobby(cli, "test_client_stale", /*is_server=*/false, nullptr);
    CHECK_EQ(hub.SnapshotLobby().state, 2u);
    CHECK_EQ(hub.SnapshotLobby().game_state, 2u);
    CHECK_EQ(hub.SnapshotLobby().server_id, 0x0140C18FCA587C01ULL);

    // 3. Brand-new lobby_id from Client GC starts fresh at state=0/game_state=0 (no stale bleed-over!)
    GBE_SharedDotaLobbyState new_lob{};
    new_lob.active = true;
    new_lob.lobby_id = 29999999999999999ULL;
    new_lob.state = 0u;
    new_lob.game_state = 0u;
    hub.PublishSharedLobby(new_lob, "test_new_lobby", /*is_server=*/false, nullptr);
    CHECK_EQ(hub.SnapshotLobby().lobby_id, 29999999999999999ULL);
    CHECK_EQ(hub.SnapshotLobby().state, 0u);
    CHECK_EQ(hub.SnapshotLobby().game_state, 0u);
    CHECK_TRUE(!GBE_GetDotaReconnectContext(&rctx));

    // 4. Metadata updates preserve pending work, a different match or reused lobby must invalidate it.
    const auto before = hub.session_generation();
    const auto revision = hub.lobby_revision();
    const auto rejected = hub.TryMutateLobby("reject", true, nullptr, [](auto &candidate) {
        candidate.match_id = 123;
        candidate.owner_name = "discarded";
        return false;
    });
    CHECK_TRUE(!rejected);
    CHECK_EQ(hub.lobby_revision(), revision);
    CHECK_EQ(hub.session_generation(), before);
    CHECK_EQ(hub.SnapshotLobby().match_id, 0u);
    CHECK_EQ(hub.SnapshotLobby().owner_name, new_lob.owner_name);
    hub.MutateLobby("metadata", true, nullptr, [](auto &l) { l.owner_name = "host"; });
    CHECK_EQ(hub.session_generation(), before);
    hub.MutateLobby("launch", true, nullptr, [](auto &l) { l.match_id = 1; });
    CHECK_TRUE(hub.session_generation() != before);
    const auto launched = hub.session_generation();
    hub.ResetSharedLobby("reset");
    new_lob.match_id = 1;
    hub.PublishSharedLobby(new_lob, "reuse");
    CHECK_TRUE(hub.session_generation() != launched);

    // 5. Strategy Time repeated set swaps (Set A -> B -> C -> D) on same hero MUST accumulate all touched item IDs
    //    so Showcase / Pre-Game SOUpdate(26) clears every earlier set, and reset on hero switch or lobby reset.
    hub.RecordLastEquipModifiedItems(108u, {9076ULL, 9077ULL, 9078ULL});
    hub.RecordLastEquipModifiedItems(108u, {9076ULL, 9077ULL, 9078ULL, 12293ULL, 12294ULL, 12295ULL});
    hub.RecordLastEquipModifiedItems(108u, {12293ULL, 12294ULL, 12295ULL, 14197ULL, 14199ULL, 14200ULL});
    hub.RecordLastEquipModifiedItems(108u, {14197ULL, 14199ULL, 14200ULL, 19936ULL, 19938ULL, 19939ULL});
    const auto acc_108 = hub.GetLastEquipModifiedItemsForHero(108u);
    CHECK_EQ(acc_108.size(), static_cast<size_t>(12));
    CHECK_TRUE(std::find(acc_108.begin(), acc_108.end(), 9076ULL) != acc_108.end());
    CHECK_TRUE(std::find(acc_108.begin(), acc_108.end(), 19939ULL) != acc_108.end());

    // Switching hero resets the accumulated list to the new hero's items.
    hub.RecordLastEquipModifiedItems(5u, {7713ULL});
    CHECK_TRUE(hub.GetLastEquipModifiedItemsForHero(108u).empty());
    CHECK_EQ(hub.GetLastEquipModifiedItemsForHero(5u).size(), static_cast<size_t>(1));

    hub.ResetAllForTests();
}

constexpr uint32_t MakeIPv4(uint8_t a, uint8_t b, uint8_t c, uint8_t d) noexcept {
    return (static_cast<uint32_t>(a) << 24u) |
           (static_cast<uint32_t>(b) << 16u) |
           (static_cast<uint32_t>(c) << 8u) |
           static_cast<uint32_t>(d);
}

void TestLanIpFilterPreservesVirtualLan() {
    // Poison ranges must be rejected (including full 0.0.0.0/8 and 240.0.0.0/4 Class E / Fake-IP):
    CHECK_TRUE(gbe::net::IsPoisonConnectIPv4(MakeIPv4(0, 0, 0, 0)));
    CHECK_TRUE(gbe::net::IsPoisonConnectIPv4(MakeIPv4(0, 1, 2, 3)));
    CHECK_TRUE(gbe::net::IsPoisonConnectIPv4(MakeIPv4(240, 0, 0, 1)));
    CHECK_TRUE(gbe::net::IsPoisonConnectIPv4(MakeIPv4(250, 10, 20, 30)));
    CHECK_TRUE(gbe::net::IsPoisonConnectIPv4(MakeIPv4(255, 255, 255, 255)));
    CHECK_TRUE(gbe::net::IsPoisonConnectIPv4(MakeIPv4(169, 254, 68, 6)));     // APIPA / Valve SDR FakeIP
    CHECK_TRUE(gbe::net::IsPoisonConnectIPv4(MakeIPv4(198, 18, 0, 1)));       // Clash TUN Fake-IP
    CHECK_TRUE(gbe::net::IsPoisonConnectIPv4(MakeIPv4(198, 19, 255, 254)));   // Clash TUN Fake-IP upper half
    CHECK_TRUE(gbe::net::IsPoisonConnectIPv4(MakeIPv4(224, 0, 0, 1)));        // Multicast

    // Loopback is allowed for single-player 4508 connect fallback, but rejected for LAN announce own_ip:
    CHECK_TRUE(!gbe::net::IsPoisonConnectIPv4(MakeIPv4(127, 0, 0, 1)));
    CHECK_TRUE(gbe::net::IsPoisonLanAnnounceIPv4(MakeIPv4(127, 0, 0, 1)));

    // Physical LAN & ALL virtual-LAN / SD-WAN ranges must be preserved:
    CHECK_TRUE(!gbe::net::IsPoisonLanAnnounceIPv4(MakeIPv4(192, 168, 1, 25)));    // Router LAN / ZeroTier
    CHECK_TRUE(!gbe::net::IsPoisonLanAnnounceIPv4(MakeIPv4(10, 144, 144, 1)));    // EasyTier / ZeroTier / WireGuard
    CHECK_TRUE(!gbe::net::IsPoisonLanAnnounceIPv4(MakeIPv4(172, 16, 10, 5)));     // Oray / WireGuard / LAN
    CHECK_TRUE(!gbe::net::IsPoisonLanAnnounceIPv4(MakeIPv4(26, 45, 120, 8)));     // Radmin VPN
    CHECK_TRUE(!gbe::net::IsPoisonLanAnnounceIPv4(MakeIPv4(25, 12, 34, 56)));     // Hamachi
    CHECK_TRUE(!gbe::net::IsPoisonLanAnnounceIPv4(MakeIPv4(100, 64, 88, 12)));    // Tailscale / Headscale / CGNAT
    CHECK_TRUE(!gbe::net::IsPoisonLanAnnounceIPv4(MakeIPv4(198, 20, 1, 1)));      // Outside 198.18.0.0/15
}

void TestDotaReconnectRearmAndThreadSafety() {
    auto &hub = gbe::dota::GetDotaSessionHub();
    hub.ResetAllForTests();

    GBE_SharedDotaLobbyState srv{};
    srv.active = true;
    srv.lobby_id = 30000000000000001ULL;
    srv.state = 2u;
    srv.game_state = 2u;
    srv.server_id = 0x01400001C0A8010AULL;
    srv.connect = "26.10.20.30:27015";
    srv.owner_steam_id = 76561198045163843ULL;
    hub.PublishSharedLobby(srv, "test_init", true, nullptr);
    CHECK_TRUE(GBE_dota_reconnect_eligible.load());

    // Simulate consumed P2P interception where connection attempt timed out (no auth ticket issued)
    GBE_dota_reconnect_eligible.store(false);
    const std::string updated_ep = "26.10.20.31:27015";
    hub.UpdateSharedLobbyEndpoint(srv.lobby_id, &updated_ep, nullptr, "4508_update", true, nullptr);
    CHECK_TRUE(GBE_dota_reconnect_eligible.load());

    // Consumed again -> ResetSharedLobby must re-arm
    GBE_dota_reconnect_eligible.store(false);
    hub.ResetSharedLobby("leave_lobby", false, nullptr);
    CHECK_TRUE(GBE_dota_reconnect_eligible.load());

    // Multi-threaded stress test: writer mutates std::string connect with varying lengths (> SSO buffer)
    // while reader concurrently snapshots GBE_GetDotaReconnectContext without holding global_mutex.
    hub.PublishSharedLobby(srv, "stress_init", true, nullptr);
    std::atomic<bool> stop{false};
    std::atomic<int> bad_reads{0};

    std::thread writer([&]() {
        for (int i = 0; i < 1500; ++i) {
            const std::string ep = (i % 2 == 0)
                ? "192.168.100.200:27015"
                : "100.101.102.103:27015";
            const uint64 sid = 0x0140000100000000ULL + static_cast<uint64>(i + 1);
            hub.UpdateSharedLobbyEndpoint(srv.lobby_id, &ep, &sid, "stress_ep", true, nullptr);
        }
        stop.store(true);
    });

    std::thread reader([&]() {
        while (!stop.load()) {
            GBE_DotaReconnectContext ctx{};
            if (GBE_GetDotaReconnectContext(&ctx)) {
                const std::string s(ctx.connect);
                if (s != "26.10.20.30:27015" &&
                    s != "192.168.100.200:27015" &&
                    s != "100.101.102.103:27015") {
                    bad_reads.fetch_add(1);
                }
            }
        }
    });

    writer.join();
    reader.join();
    CHECK_EQ(bad_reads.load(), 0);

    hub.ResetAllForTests();
}

void TestMessageQueueDeadlines() {
    using Queue = gbe::gc::MessageQueue;
    using namespace std::chrono;
    std::vector<uint32_t> notifications;
    Queue queue([&](auto size) { notifications.push_back(size); });
    const auto t = Queue::Clock::time_point{};
    int ready = 0;
    queue.WaitForWelcome();
    queue.Schedule(42, "first", t, [&] { ++ready; });
    queue.Schedule(43, "second", t);
    queue.Schedule(4004 | gbe::gc::kProtoMask, "ok", t + milliseconds(1));
    queue.Poll(t);
    CHECK_EQ(queue.Sizes().second, 0u);
    queue.Poll(t + milliseconds(1));
    uint32_t type = 0, size = 0;
    char buf[8]{};
    CHECK_TRUE(queue.Read(type, buf, 1, size, t) == Queue::ReadResult::BufferTooSmall);
    CHECK_TRUE(!queue.WelcomeReceived());
    CHECK_TRUE(queue.Read(type, buf, sizeof(buf), size, t + milliseconds(1)) == Queue::ReadResult::Delivered);
    queue.Poll(t + milliseconds(200));
    CHECK_EQ(ready, 0);
    queue.Poll(t + milliseconds(202));
    CHECK_EQ(ready, 1);
    CHECK_TRUE(queue.Read(type, buf, sizeof(buf), size, t) == Queue::ReadResult::Delivered);
    CHECK_EQ(type, 42u);
    CHECK_TRUE(queue.Read(type, buf, sizeof(buf), size, t) == Queue::ReadResult::Delivered);
    CHECK_EQ(type, 43u);
    CHECK_TRUE((notifications == std::vector<uint32_t>{2, 5, 6, 6}));
    queue.Schedule(44, "a", t, [&] { queue.Discard([](auto id) { return id == 45; }); });
    queue.Schedule(45, "b", t, [&] { CHECK_TRUE(false); });
    queue.Poll(t);
    CHECK_EQ(queue.Sizes().second, 1u);
    queue.Clear();
    CHECK_TRUE(queue.WelcomeReceived());
    queue.Reset();
    CHECK_TRUE(!queue.WelcomeReceived());
}

void TestConcurrentLobbyCommits() {
    auto &hub = gbe::dota::GetDotaSessionHub();
    hub.ResetAllForTests();
    gbe::dota::DotaLobbyState room{};
    room.active = true;
    room.lobby_id = 123;
    room.room_name = "revision-0";
    hub.PublishSharedLobby(room, "initial", true);
    const uint64 base = hub.lobby_revision();
    constexpr int iterations = 1000;
    std::atomic<int> ready{0}, failures{0};
    auto worker = [&](bool writer) {
        ++ready;
        while (ready.load() != 4)
            std::this_thread::yield();
        for (int i = 0; i < iterations; ++i) {
            if (writer) {
                hub.TryMutateLobby("concurrent", true, nullptr, [i](auto &next) {
                    next.room_name = "revision-" + std::to_string(++next.tv_port);
                    return i % 2 == 0; // Rejected candidates must not leak to readers.
                });
            } else {
                uint64 revision = 0;
                const auto snapshot = hub.SnapshotLobby(&revision);
                if (snapshot.tv_port != revision - base ||
                    snapshot.room_name != "revision-" + std::to_string(snapshot.tv_port))
                    ++failures;
            }
        }
    };
    std::thread writer1(worker, true), writer2(worker, true);
    std::thread reader1(worker, false), reader2(worker, false);
    writer1.join();
    writer2.join();
    reader1.join();
    reader2.join();
    CHECK_EQ(failures.load(), 0);
    CHECK_EQ(hub.lobby_revision(), base + iterations);
    CHECK_EQ(hub.SnapshotLobby().tv_port, iterations);
    hub.ResetAllForTests();
}

void TestEconItemVpkPersistenceFilter() {
    struct MockAttr { uint32_t def{}; };
    struct MockItem {
        uint64_t id{};
        uint32_t def{};
        uint8_t style{};
        bool vpk_auto_injected{};
        std::string custom_name;
        std::string custom_desc;
        std::map<uint16_t, uint16_t> equip_states;
        std::vector<MockAttr> attributes;
    };

    // 1. Untouched VPK auto-injected item (only attr 400 unlocked-styles bitmask) -> do NOT persist to items.json
    MockItem vpk_item{};
    vpk_item.id = (0x40003BD3ULL << 32ull) | 84898115ULL;
    vpk_item.def = 15315u;
    vpk_item.vpk_auto_injected = true;
    vpk_item.attributes.push_back(MockAttr{400u});

    CHECK_TRUE(gbe::econ::IsDotaVpkAutoLocalItemId(0x40003BD3ULL));
    CHECK_TRUE(!gbe::econ::IsDotaVpkAutoLocalItemId(gbe::econ::kDotaStoreGrantIdPrefix + 1u));
    CHECK_TRUE(!gbe::econ::ShouldPersistEconItem(vpk_item));

    // 2. Equipping it marks it persistent; unequipping it returns to non-persistent
    vpk_item.equip_states[2] = 0;
    CHECK_TRUE(gbe::econ::ShouldPersistEconItem(vpk_item));
    vpk_item.equip_states.clear();
    CHECK_TRUE(!gbe::econ::ShouldPersistEconItem(vpk_item));

    // 3. Changing style or socketing a gem marks it persistent
    vpk_item.style = 2;
    CHECK_TRUE(gbe::econ::ShouldPersistEconItem(vpk_item));
    vpk_item.style = 0;

    vpk_item.attributes.push_back(MockAttr{380u});
    CHECK_TRUE(gbe::econ::ShouldPersistEconItem(vpk_item));

    // 4. User-owned / store-purchased / TF2 items (vpk_auto_injected == false) ALWAYS persist
    MockItem user_item{};
    user_item.id = (1ULL << 32ull) | 84898115ULL;
    user_item.def = 500u;
    user_item.vpk_auto_injected = false;
    CHECK_TRUE(gbe::econ::ShouldPersistEconItem(user_item));
}

void TestDotaHostWearableSessionHubLifecycle() {
    auto &hub = gbe::dota::GetDotaSessionHub();
    hub.ResetAllForTests();

    constexpr uint64 kLobbyId = 7478967757835792ULL;
    constexpr uint64 kHostSteamId = 76561198009163076ULL;
    constexpr uint32 kMuertaHeroId = 138u;

    // 1. Client GC infers owner_hero_id=138 from 2569 during HERO_SELECTION/STRATEGY_TIME;
    // subsequent Server GC publish with owner_hero_id=0 (before PLAYER_HERO 7034 arrives)
    // must NOT clobber the known hero assignment.
    GBE_SharedDotaLobbyState cli{};
    cli.active = true;
    cli.lobby_id = kLobbyId;
    cli.state = 2u;
    cli.game_state = 2u;
    cli.server_id = 90071999729518508ULL;
    cli.connect = "172.22.71.172:27015";
    cli.owner_steam_id = kHostSteamId;
    cli.owner_hero_id = kMuertaHeroId;
    GBE_DotaLobbyMemberState host_member{};
    host_member.steam_id = kHostSteamId;
    host_member.hero_id = kMuertaHeroId;
    cli.members.push_back(host_member);
    hub.PublishSharedLobby(cli, "2569_owner_hero_inferred", false, nullptr);
    CHECK_EQ(hub.SnapshotLobby().owner_hero_id, kMuertaHeroId);

    GBE_SharedDotaLobbyState srv = cli;
    srv.game_state = 3u;
    srv.owner_hero_id = 0u;
    srv.members[0].hero_id = 0u;
    hub.PublishSharedLobby(srv, "7034_strategy_poll_before_player_hero", true, nullptr);
    CHECK_EQ(hub.SnapshotLobby().owner_hero_id, kMuertaHeroId);
    CHECK_EQ(hub.SnapshotLobby().members[0].hero_id, kMuertaHeroId);

    // 2. Last 2569 modified items tracking & PRE_GAME / wearable one-shots
    hub.RecordLastEquipModifiedItems(kMuertaHeroId, {0x400078F502EA1D44ULL, 0x400078F602EA1D44ULL});
    CHECK_EQ(hub.GetLastEquipModifiedItemsForHero(kMuertaHeroId).size(), static_cast<size_t>(2));
    CHECK_EQ(hub.GetLastEquipModifiedItemsForHero(34u).size(), static_cast<size_t>(0));

    // Hero ID 0 must never consume PRE_GAME equip push one-shot
    hub.MarkHostPreGameEquipPushed(kLobbyId, kHostSteamId, 0u);
    CHECK_TRUE(!hub.HasPushedHostPreGameEquip(kLobbyId, kHostSteamId, kMuertaHeroId));

    hub.MarkHostLocalWearablesRefreshed(kLobbyId, kHostSteamId, kMuertaHeroId);
    hub.MarkHostPreGameEquipPushed(kLobbyId, kHostSteamId, kMuertaHeroId);
    CHECK_TRUE(hub.HasRefreshedHostLocalWearables(kLobbyId, kHostSteamId, kMuertaHeroId));
    CHECK_TRUE(hub.HasPushedHostPreGameEquip(kLobbyId, kHostSteamId, kMuertaHeroId));

    // Strategy/Pre-Game 2569 equip change clears both one-shots so PRE_GAME re-pushes
    hub.ClearHostWearableOneShots();
    CHECK_TRUE(!hub.HasRefreshedHostLocalWearables(kLobbyId, kHostSteamId, kMuertaHeroId));
    CHECK_TRUE(!hub.HasPushedHostPreGameEquip(kLobbyId, kHostSteamId, kMuertaHeroId));

    // ResetSharedLobby clears modified items and one-shots
    hub.MarkHostPreGameEquipPushed(kLobbyId, kHostSteamId, kMuertaHeroId);
    hub.ResetSharedLobby("postgame_cleanup", true, nullptr);
    CHECK_TRUE(!hub.HasPushedHostPreGameEquip(kLobbyId, kHostSteamId, kMuertaHeroId));
    CHECK_EQ(hub.GetLastEquipModifiedItemsForHero(kMuertaHeroId).size(), static_cast<size_t>(0));

    hub.ResetAllForTests();
}

void TestDotaP2PRedirectAndCertDelayNoPopup() {
    auto &hub = gbe::dota::GetDotaSessionHub();
    hub.ResetAllForTests();

    // 1. Before match launch (no active reconnect context), GetCertAsync delay is 0.0s
    CHECK_EQ(GBE_ComputeDotaCertAsyncDelaySeconds(true), 0.0);

    GBE_SharedDotaLobbyState srv{};
    srv.active = true;
    srv.lobby_id = 7478967757835792ULL;
    srv.state = 2u;
    srv.game_state = 4u; // PRE_GAME
    srv.server_id = 90071999729518508ULL;
    srv.connect = "172.22.71.172:27015";
    srv.owner_steam_id = 76561198009163076ULL;
    hub.PublishSharedLobby(srv, "match_active", true, nullptr);

    // 2. Active Dota 2 LAN match: GetCertAsync must defer Cert failure 3 (> 0.0s) so
    // GameServerChangeRequested_t(0.0s) closes the P2P connection before 5001 popup fires,
    // while non-Dota apps (policy=false) remain at 0.0s.
    CHECK_TRUE(GBE_ComputeDotaCertAsyncDelaySeconds(true) >= 0.5);
    CHECK_EQ(GBE_ComputeDotaCertAsyncDelaySeconds(false), 0.0);

    // 3. ConnectP2P calls BAllowDirectConnectToPeer (conn_id=0) on main thread, followed
    // 3ms later by SendP2PRendezvous (conn_id=2411389178) on worker thread:
    //   - First call fires redirect immediately
    //   - Second call 3ms later is deduplicated (returns false) while still matching server_id
    //   - Subsequent manual Reconnect click 2s later re-arms automatically and fires again
    GBE_DotaP2PRedirectTracker tracker{};
    const auto t0 = std::chrono::steady_clock::now();
    GBE_DotaReconnectContext ctx{};
    bool matched_server = false;

    CHECK_TRUE(GBE_TryConsumeDotaP2PRedirectAttempt(
        true, srv.server_id, 0u, t0, tracker, &ctx, &matched_server));
    CHECK_TRUE(matched_server);
    CHECK_EQ(std::string(ctx.connect), std::string("172.22.71.172:27015"));

    matched_server = false;
    CHECK_TRUE(!GBE_TryConsumeDotaP2PRedirectAttempt(
        true, srv.server_id, 2411389178u, t0 + std::chrono::milliseconds(3), tracker, &ctx, &matched_server));
    CHECK_TRUE(matched_server);
    CHECK_EQ(tracker.last_conn_id, 2411389178u);

    // Clicking Reconnect again 2000ms later without any intervening auth ticket event must fire
    matched_server = false;
    CHECK_TRUE(GBE_TryConsumeDotaP2PRedirectAttempt(
        true, srv.server_id, 0u, t0 + std::chrono::milliseconds(2000), tracker, &ctx, &matched_server));
    CHECK_TRUE(matched_server);

    hub.ResetAllForTests();
}

void TestDotaSingleSourceOfTruthMutateAndPostGameGuards() {
    auto &hub = gbe::dota::GetDotaSessionHub();
    hub.ResetAllForTests();

    CHECK_EQ(hub.lobby_revision(), 0ULL);

    // 1. Client GC creates lobby directly in DotaSessionHub (no local GBE_LocalLobby copy)
    const auto created = hub.MutateLobby("7038_create", /*is_server=*/false, nullptr, [](gbe::dota::DotaLobbyState &s) {
        s.active = true;
        s.lobby_id = 8800112233445566ULL;
        s.owner_steam_id = 76561198000000001ULL;
        s.lan = true;
        s.state = 0u;
        s.game_state = 0u;
    });
    const uint64_t rev1 = hub.lobby_revision();
    CHECK_TRUE(rev1 > 0ULL);
    CHECK_TRUE(created.valid);
    CHECK_EQ(hub.SnapshotLobby().lobby_id, 8800112233445566ULL);

    // 2. Server GC updates tv_secret_code, tv_port, connect, server_id, state=2, game_state=2
    //    Client GC immediately sees all fields in SnapshotLobby() without Restore copy!
    hub.MutateLobby("4508_server_info", /*is_server=*/true, nullptr, [](gbe::dota::DotaLobbyState &s) {
        s.match_id = 50001ULL;
        s.server_id = 0x01400001AC100001ULL;
        s.connect = "172.16.0.1:27015";
        s.tv_secret_code = 0xCAFEBABE12345678ULL;
        s.tv_port = 27020u;
        s.state = 2u;
        s.game_state = 2u;
    });
    const uint64_t rev2 = hub.lobby_revision();
    CHECK_TRUE(rev2 > rev1);
    const auto snap = hub.SnapshotLobby();
    CHECK_EQ(snap.tv_secret_code, 0xCAFEBABE12345678ULL);
    CHECK_EQ(snap.tv_port, 27020u);

    GBE_DotaReconnectContext rctx{};
    CHECK_TRUE(GBE_GetDotaReconnectContext(&rctx));

    // 3. Stale Client GC mutation (allow_client_override=false) cannot regress state/game_state/server_id
    hub.MutateLobby("stale_client_poll", /*is_server=*/false, nullptr, [](gbe::dota::DotaLobbyState &s) {
        s.state = 1u;
        s.game_state = 0u;
        s.server_id = 0ULL;
    });
    CHECK_EQ(hub.SnapshotLobby().state, 2u);
    CHECK_EQ(hub.SnapshotLobby().game_state, 2u);
    CHECK_EQ(hub.SnapshotLobby().server_id, 0x01400001AC100001ULL);

    // 4. Abandoned lobby suppression & postgame state immediately block P2P reconnect interception
    hub.MarkAbandonedLobbySuppressed(snap.lobby_id, "7035_abandon", false, nullptr);
    CHECK_TRUE(hub.IsAbandonedLobbySuppressed(snap.lobby_id));
    CHECK_TRUE(!GBE_GetDotaReconnectContext(&rctx));
    hub.ClearAbandonedLobbySuppression(snap.lobby_id, "clear_test", false, nullptr);
    CHECK_TRUE(!hub.IsAbandonedLobbySuppressed(snap.lobby_id));
    CHECK_TRUE(GBE_GetDotaReconnectContext(&rctx));

    // Postgame teardown (state=3, abandon_postgame_active=true) also blocks reconnect
    hub.MutateLobby("postgame_teardown", /*is_server=*/true, nullptr, [](gbe::dota::DotaLobbyState &s) {
        s.state = 3u;
        s.game_state = 6u;
        s.abandon_postgame_active = true;
        s.has_chat_channel = true;
        s.chat_channel_id = 999888ULL;
        s.chat_channel_name = "PostGame_8800112233445566";
    });
    CHECK_TRUE(!GBE_GetDotaReconnectContext(&rctx));

    // 5. PostGameChannelState survives ResetSharedLobby until 7272 closes it
    gbe::dota::DotaPostGameChannelState pg{};
    pg.active = true;
    pg.lobby_id = snap.lobby_id;
    pg.generic_lobby_id = 109775240917155841ULL;
    pg.chat_channel_id = 999888ULL;
    pg.chat_channel_name = "PostGame_8800112233445566";
    hub.SetPostGameChannel(pg);
    hub.ResetSharedLobby("signout_25_finalize", true, nullptr);
    CHECK_TRUE(!hub.SnapshotLobby().valid);
    CHECK_TRUE(hub.GetPostGameChannel().active);
    CHECK_EQ(hub.GetPostGameChannel().chat_channel_id, 999888ULL);
    hub.ClearPostGameChannel();
    CHECK_TRUE(!hub.GetPostGameChannel().active);

    hub.ResetAllForTests();
}

void TestGcWireHexAndWrappedExtraction() {
    using namespace gbe::gc;

    // 1. Hex roundtrip & malformed input rejection
    const uint8_t raw[] = {0x00, 0xAB, 0xCD, 0xEF, 0x19};
    const std::string hex = FormatHex(raw, sizeof(raw));
    CHECK_EQ(hex, std::string("00abcdef19"));

    std::string decoded;
    CHECK_TRUE(DecodeHexString("00 AB cd\nef 19", decoded));
    CHECK_EQ(decoded.size(), sizeof(raw));
    CHECK_TRUE(std::memcmp(decoded.data(), raw, sizeof(raw)) == 0);
    CHECK_TRUE(!DecodeHexString("00A", decoded));   // odd nibble count
    CHECK_TRUE(!DecodeHexString("00GZ", decoded));  // non-hex characters

    // 2. Empty outer_session_field_raw on wrapped context must be rejected
    GcDeliveryContext bad_wrapped = GcDeliveryContext::Wrapped(570u, 76561198000000001ULL, "");
    uint32_t bad_type = 0;
    std::string bad_out;
    CHECK_TRUE(!BuildOutboundGcReply(bad_wrapped, 7055u, true, 0x1234ULL, "ok", bad_type, bad_out));

    // 3. ExtractWrappedClientFromGcPayload roundtrip
    GcDeliveryContext good_wrapped = GcDeliveryContext::Wrapped(570u, 76561198000000001ULL, "\x01");
    uint32_t wire_type = 0;
    std::string wire_pkt;
    CHECK_TRUE(BuildOutboundGcReply(good_wrapped, 7055u, true, 0x55667788ULL, "lobby_resp", wire_type, wire_pkt));
    CHECK_EQ(wire_type, (kEMsgClientFromGC | kProtoMask));

    std::string inner_extracted;
    std::string mismatch_extracted;
    CHECK_TRUE(ExtractWrappedClientFromGcPayload(wire_pkt, 7055u, inner_extracted));
    CHECK_TRUE(!ExtractWrappedClientFromGcPayload(wire_pkt, 8012u, mismatch_extracted));

    GcDecodedPacket inner_decoded{};
    CHECK_TRUE(DecodeDirectGcPacket(570u, 76561198000000001ULL, 7055u | kProtoMask,
                                    inner_extracted.data(), static_cast<uint32_t>(inner_extracted.size()), inner_decoded));
    CHECK_EQ(inner_decoded.inner_emsg, 7055u);
    CHECK_TRUE(inner_decoded.has_target_job);
    CHECK_EQ(inner_decoded.target_job_id, 0x55667788ULL);
    CHECK_EQ(inner_decoded.body, std::string("lobby_resp"));
}

void TestDotaRematchLanOwnerSignonAndAbandonGuards() {
    auto &hub = gbe::dota::GetDotaSessionHub();
    hub.ResetAllForTests();

    constexpr uint64_t kHostSteamId  = 76561198009163076ULL;
    constexpr uint64_t kGuestSteamId = 76561198082232161ULL;

    // 1. Match 1 runs through HERO_SELECTION -> PRE_GAME, then user disconnects & abandons (7035)
    gbe::dota::DotaLobbyState match1{};
    match1.valid = true;
    match1.active = true;
    match1.lobby_id = 28958206040072459ULL;
    match1.match_id = 10721680956ULL;
    match1.lan = true;
    match1.state = 2u;
    match1.game_state = 4u;
    match1.owner_steam_id = kHostSteamId;
    match1.owner_hero_id = 67u;
    match1.owner_connected = false; // disconnected before clicking Abandon
    hub.PublishSharedLobby(match1, "match1_pregame_disconnected", true, nullptr);

    // Legitimate abandon in Match 1 (game_state >= 2 and owner_connected == false) must NOT be ignored
    CHECK_TRUE(!gbe::dota::ShouldIgnoreSpuriousLanOwnerSignonAbandon(
        hub.SnapshotLobby(), /*is_server=*/false, kHostSteamId, /*peer_has_active_server_lobby=*/true));

    hub.MarkAbandonedLobbySuppressed(match1.lobby_id, "7035_ready_for_abandon_teardown", false, nullptr);
    hub.ResetSharedLobby("7014_pre_postgame_retrieved", false, nullptr);

    // 2. Match 2 created & launched on Listen Server; server enters WAIT_FOR_PLAYERS_TO_LOAD (state=2, game_state=1)
    // while client.dll is still completing signon (!IsInGame()).
    gbe::dota::DotaLobbyState match2{};
    match2.valid = true;
    match2.active = true;
    match2.lobby_id = 46116800117099985ULL;
    match2.match_id = 15728375522ULL;
    match2.server_id = 90072000074613932ULL;
    match2.connect = "192.168.4.172:27015";
    match2.lan = true;
    match2.state = 2u;
    match2.game_state = 1u;
    match2.owner_steam_id = kHostSteamId;
    match2.owner_connected = true;
    hub.PublishSharedLobby(match2, "match2_wait_for_players", true, nullptr);

    const auto snap_wfp = hub.SnapshotLobby();
    CHECK_TRUE(!hub.IsAbandonedLobbySuppressed(snap_wfp.lobby_id));

    // Must defer pushing pre-HERO_SELECTION CSODOTALobby SO to local LAN owner client during signon,
    // preventing client.dll OnLobbySOChanged (!IsInGame() && game_state != 0) from auto-firing 7035.
    CHECK_TRUE(gbe::dota::ShouldDeferLanOwnerPreHeroSelectionLobbyPush(snap_wfp, kHostSteamId));
    CHECK_TRUE(!gbe::dota::ShouldDeferLanOwnerPreHeroSelectionLobbyPush(snap_wfp, kGuestSteamId));

    // Defense-in-depth: spurious client 7035 while connected on active local server before HERO_SELECTION is ignored,
    // whereas legitimate dashboard abandon after disconnecting (owner_connected=false) or remote guest 7035 is honored.
    CHECK_TRUE(gbe::dota::ShouldIgnoreSpuriousLanOwnerSignonAbandon(
        snap_wfp, /*is_server=*/false, kHostSteamId, /*peer_has_active_server_lobby=*/true));
    CHECK_TRUE(!gbe::dota::ShouldIgnoreSpuriousLanOwnerSignonAbandon(
        snap_wfp, /*is_server=*/false, kGuestSteamId, /*peer_has_active_server_lobby=*/false));
    CHECK_TRUE(!gbe::dota::ShouldIgnoreSpuriousLanOwnerSignonAbandon(
        snap_wfp, /*is_server=*/true, kHostSteamId, /*peer_has_active_server_lobby=*/true));

    gbe::dota::DotaLobbyState disconnected_wfp = snap_wfp;
    disconnected_wfp.owner_connected = false;
    CHECK_TRUE(!gbe::dota::ShouldIgnoreSpuriousLanOwnerSignonAbandon(
        disconnected_wfp, /*is_server=*/false, kHostSteamId, /*peer_has_active_server_lobby=*/true));

    // 3. Once server reaches HERO_SELECTION (game_state=2 after PR:OnFullyJoinedServer), push is unblocked
    // and normal in-match abandon is allowed again.
    hub.MutateLobby("match2_hero_selection", /*is_server=*/true, nullptr, [](gbe::dota::DotaLobbyState &s) {
        s.game_state = 2u;
    });
    const auto snap_hs = hub.SnapshotLobby();
    CHECK_TRUE(!gbe::dota::ShouldDeferLanOwnerPreHeroSelectionLobbyPush(snap_hs, kHostSteamId));
    CHECK_TRUE(!gbe::dota::ShouldIgnoreSpuriousLanOwnerSignonAbandon(
        snap_hs, /*is_server=*/false, kHostSteamId, /*peer_has_active_server_lobby=*/true));

    hub.ResetAllForTests();
}

void TestDotaLobbyChatMemberNamesAnd2014Resolution() {
    auto &hub = gbe::dota::GetDotaSessionHub();
    hub.ResetAllForTests();

    constexpr uint64 kHostSteamId  = 76561198009163076ULL;
    constexpr uint64 kGuestSteamId = 76561198175565134ULL;

    // 1. Multi-member 2014 resolution: both host (index 0) and guest (index 1) get visible names
    GBE_DotaLobbyMemberState host{};
    host.steam_id = kHostSteamId;
    host.name = "aaa";

    GBE_DotaLobbyMemberState guest{};
    guest.steam_id = kGuestSteamId;
    guest.name = "gse orca";

    CHECK_EQ(gbe::dota::ResolveStaticLobbyMemberName(host, kHostSteamId, "aaa"), std::string("aaa"));
    CHECK_EQ(gbe::dota::ResolveStaticLobbyMemberName(guest, kHostSteamId, "aaa"), std::string("gse orca"));

    // 2. Live persona fallback when member.name has not been populated yet, and SteamID fallback
    // so an active member slot never serializes as an empty string in #ParticipantList.
    GBE_DotaLobbyMemberState pending_guest{};
    pending_guest.steam_id = kGuestSteamId;
    CHECK_EQ(
        gbe::dota::ResolveStaticLobbyMemberName(pending_guest, kHostSteamId, "aaa", "gse orca"),
        std::string("gse orca"));
    CHECK_EQ(
        gbe::dota::ResolveStaticLobbyMemberName(pending_guest, kHostSteamId, "aaa", "Unknown User"),
        std::to_string(kGuestSteamId));

    // 3. Tombstone slot (steam_id == 0 after owner transfer / kick) remains empty, while
    // promoted owner at index 1 resolves owner_name cleanly.
    GBE_DotaLobbyMemberState tombstone{};
    CHECK_EQ(gbe::dota::ResolveStaticLobbyMemberName(tombstone, kGuestSteamId, "gse orca"), std::string());

    GBE_DotaLobbyMemberState promoted_owner{};
    promoted_owner.steam_id = kGuestSteamId;
    CHECK_EQ(gbe::dota::ResolveStaticLobbyMemberName(promoted_owner, kGuestSteamId, "gse orca"), std::string("gse orca"));

    // 4. DotaSessionHub preserves known member names across Server GC commits that omit names
    gbe::dota::DotaLobbyState cli{};
    cli.valid = true;
    cli.active = true;
    cli.lobby_id = 34568340419538395ULL;
    cli.owner_steam_id = kHostSteamId;
    cli.owner_name = "aaa";
    cli.members = { host, guest };
    hub.PublishSharedLobby(cli, "client_lobby_with_names", false, nullptr);

    gbe::dota::DotaLobbyState srv = cli;
    srv.state = 2u;
    srv.game_state = 1u;
    srv.members[0].name.clear();
    srv.members[1].name.clear();
    srv.members[1].connected = true;
    hub.PublishSharedLobby(srv, "server_member_connected_without_names", true, nullptr);

    const auto snap = hub.SnapshotLobby();
    CHECK_EQ(snap.members.size(), static_cast<size_t>(2));
    CHECK_EQ(snap.members[0].name, std::string("aaa"));
    CHECK_EQ(snap.members[1].name, std::string("gse orca"));
    CHECK_TRUE(snap.members[1].connected);

    hub.ResetAllForTests();
}

void TestDotaMultiNicEndpointLockAndEarlyReconnect() {
    auto &hub = gbe::dota::GetDotaSessionHub();
    hub.ResetAllForTests();

    constexpr uint32_t kVpnWorkingIp = MakeIPv4(172, 19, 60, 1);
    constexpr uint32_t kVpnBrokenIp  = MakeIPv4(10, 110, 0, 18);
    constexpr uint32_t kLoopbackIp   = MakeIPv4(127, 0, 0, 1);

    // 1. Endpoint IPv4 parsing ("A.B.C.D:port" and "+connect A.B.C.D:port")
    CHECK_EQ(gbe::dota::ParseDotaConnectEndpointIPv4("172.19.60.1:27015"), kVpnWorkingIp);
    CHECK_EQ(gbe::dota::ParseDotaConnectEndpointIPv4("+connect 10.110.0.18:27015"), kVpnBrokenIp);
    CHECK_EQ(gbe::dota::ParseDotaConnectEndpointIPv4(""), 0u);

    // 2. Dual-VPN host: both 172.19.60.1 and 10.110.0.18 are peer-verified, own_ip drifted to 10.110.0.18,
    //    while Source 2 bound/primary server_private_ip is 172.19.60.1 -> must choose 172.19.60.1.
    const std::vector<uint32> dual_vpn_peers = { kVpnBrokenIp, kVpnWorkingIp };
    CHECK_EQ(
        gbe::dota::SelectPreferredDotaLanServerIp(0u, kVpnWorkingIp, kVpnBrokenIp, dual_vpn_peers),
        kVpnWorkingIp);

    // 3. Home router (192.168.4.172, self-echo only -> NOT in peer_verified_ips) + Virtual-LAN (172.19.60.2, peer-verified):
    //    Even if network_own_ip still held self-echoed 192.168.4.172, must pick remote-peer-verified 172.19.60.2!
    constexpr uint32_t kGuestVpnIp        = MakeIPv4(172, 19, 60, 2);
    constexpr uint32_t kGuestHomeRouterIp = MakeIPv4(192, 168, 4, 172);
    const std::vector<uint32> single_vpn_peers = { kGuestVpnIp };
    CHECK_EQ(
        gbe::dota::SelectPreferredDotaLanServerIp(0u, kGuestHomeRouterIp, kGuestHomeRouterIp, single_vpn_peers),
        kGuestVpnIp);

    // 3b. Lobby-member route disambiguation: even if another Goldberg instance on the home router put
    //     192.168.4.172 into peer_verified_ips alongside 172.19.60.2, the active lobby member's route
    //     ({172.19.60.2}) wins over the unreachable home router IP!
    const std::vector<uint32> mixed_lan_and_vpn_peers = { kGuestHomeRouterIp, kGuestVpnIp };
    const std::vector<uint32> lobby_member_routes = { kGuestVpnIp };
    CHECK_EQ(
        gbe::dota::SelectPreferredDotaLanServerIp(
            0u, kGuestHomeRouterIp, kGuestHomeRouterIp, mixed_lan_and_vpn_peers, lobby_member_routes),
        kGuestVpnIp);

    // 4. Pre-launch (state=0) and SERVERSETUP (state=1, game_state=0) do NOT intercept P2P or lock endpoint.
    constexpr uint64 kHostSteamId  = 76561197985137488ULL;
    constexpr uint64 kGuestSteamId = 76561198009163076ULL;
    gbe::dota::DotaLobbyState lob{};
    lob.valid = true;
    lob.active = true;
    lob.lan = true;
    lob.lobby_id = 28887938885469609ULL;
    lob.match_id = 19057664403ULL;
    lob.owner_steam_id = kHostSteamId;
    lob.server_id = 90071997017358354ULL;
    lob.connect = "10.110.0.18:27015";
    lob.state = 1u;
    lob.game_state = 0u;

    GBE_DotaLobbyMemberState host_m{};
    host_m.steam_id = kHostSteamId;
    host_m.connected = true;
    GBE_DotaLobbyMemberState guest_m{};
    guest_m.steam_id = kGuestSteamId;
    guest_m.connected = false;
    lob.members = { host_m, guest_m };

    hub.PublishSharedLobby(lob, "7041_serversetup", true, nullptr);
    GBE_DotaReconnectContext rctx{};
    CHECK_TRUE(!GBE_GetDotaReconnectContext(&rctx));
    CHECK_EQ(GBE_ComputeDotaCertAsyncDelaySeconds(true), 0.0);
    CHECK_TRUE(!gbe::dota::ShouldLockActiveMatchConnectEndpoint(hub.SnapshotLobby()));

    // 5. Match enters RUN + WAIT_FOR_PLAYERS_TO_LOAD (state=2, game_state=1) with 0 remote players connected:
    //    - Endpoint is NOT locked yet so 4508 can correct 10.110.0.18 -> 172.19.60.1
    //    - P2P Reconnect & Cert delay MUST already be active so clicking Reconnect in state=2/game_state=1
    //      redirects to LAN UDP instead of failing with 5001 Cert failure 3!
    lob.state = 2u;
    lob.game_state = 1u;
    hub.PublishSharedLobby(lob, "4506_wait_for_players", true, nullptr);
    CHECK_TRUE(!gbe::dota::ShouldLockActiveMatchConnectEndpoint(hub.SnapshotLobby()));
    CHECK_TRUE(GBE_GetDotaReconnectContext(&rctx));
    CHECK_TRUE(GBE_ComputeDotaCertAsyncDelaySeconds(true) >= 0.5);

    lob.connect = "172.19.60.1:27015";
    lob.server_id = 0x01400001AC133C01ULL;
    hub.PublishSharedLobby(lob, "4508_corrected_before_remote_connect", true, nullptr);

    GBE_DotaP2PRedirectTracker tracker{};
    bool matched_server = false;
    CHECK_TRUE(GBE_TryConsumeDotaP2PRedirectAttempt(
        true, lob.server_id, 0u, std::chrono::steady_clock::now(), tracker, &rctx, &matched_server));
    CHECK_TRUE(matched_server);
    CHECK_EQ(std::string(rctx.connect), std::string("172.19.60.1:27015"));

    // 6. Remote player connects on Server GC -> endpoint locks immediately AND verified_remote_connect_ip
    //    is persisted for subsequent rematches hosted by THIS machine!
    lob.members[1].connected = true;
    hub.PublishSharedLobby(lob, "7034_remote_connected", true, nullptr);
    CHECK_TRUE(gbe::dota::ShouldLockActiveMatchConnectEndpoint(hub.SnapshotLobby()));
    CHECK_EQ(hub.verified_remote_connect_ip(), kVpnWorkingIp);

    // 7. Host-swap guard (Match #1 Guest -> Match #2 Host):
    //    When Client GC (is_server=false) observes a connected remote lobby, it must record
    //    verified_peer_server_ip() (the remote host's IP) and NEVER pollute verified_remote_connect_ip()!
    hub.ResetAllForTests();
    hub.PublishSharedLobby(lob, "client_joined_remote_host_match1", /*is_server=*/false, nullptr);
    CHECK_EQ(hub.verified_remote_connect_ip(), 0u);
    CHECK_EQ(hub.verified_peer_server_ip(), kVpnWorkingIp);

    // Loopback connect is never locked over a routable LAN IP
    gbe::dota::DotaLobbyState loopback_lob = lob;
    loopback_lob.connect = "127.0.0.1:27015";
    CHECK_TRUE(!gbe::dota::ShouldLockActiveMatchConnectEndpoint(loopback_lob));
    hub.RecordVerifiedRemoteConnectIp(kVpnWorkingIp);
    CHECK_EQ(
        gbe::dota::SelectPreferredDotaLanServerIp(hub.verified_remote_connect_ip(), 0u, kVpnBrokenIp, dual_vpn_peers),
        kVpnWorkingIp);
    CHECK_EQ(
        gbe::dota::SelectPreferredDotaLanServerIp(0u, 0u, kLoopbackIp, {}),
        kLoopbackIp);

    hub.ResetAllForTests();
}

void TestWireOverflowAndVpkVdfHardening() {
    using namespace gbe::gc;

    // 1. 10th-byte varint overflow (> 0x01) must be rejected; UINT64_MAX (10th byte == 0x01) must succeed.
    const uint8_t max_u64_varint[10] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x01};
    size_t off = 0;
    uint64_t val = 0;
    CHECK_TRUE(ReadVarUint64(max_u64_varint, sizeof(max_u64_varint), off, val));
    CHECK_EQ(val, UINT64_MAX);

    const uint8_t overflow_varint[10] = {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x02};
    off = 0;
    CHECK_TRUE(!ReadVarUint64(overflow_varint, sizeof(overflow_varint), off, val));

    // 2. 32-bit header length wraparound (8u + 0xFFFFFFFCu == 4u) must be rejected cleanly!
    std::string malicious_direct;
    AppendFixed32LE(malicious_direct, 7038u | kProtoMask);
    AppendFixed32LE(malicious_direct, 0xFFFFFFFCu);
    malicious_direct.append("abcd");
    GcDecodedPacket pkt{};
    CHECK_TRUE(!DecodeDirectGcPacket(570u, 1ULL, 7038u | kProtoMask,
                                     malicious_direct.data(), static_cast<uint32_t>(malicious_direct.size()), pkt));
    CHECK_TRUE(!DecodeWrappedClientToGcPacket(570u, 1ULL,
                                              malicious_direct.data(), static_cast<uint32_t>(malicious_direct.size()), pkt));

    // 3. VDF block comments (/* ... */), conditional tags ([$WIN32]), and >64 recursion depth cap.
    const std::string conditional_vdf = R"VDF(
    /* Multi-line
       block comment */
    "root"
    {
        "win_key" "win_val" [$WIN32]
        "linux_key" "linux_val" [!$WIN32]
        "nested" /* inline comment */
        {
            "inner" "ok"
        }
    }
    )VDF";
    gbe::vdf::Node parsed_vdf;
    CHECK_TRUE(gbe::vdf::ParseText(conditional_vdf, parsed_vdf));
    const auto *root_node = parsed_vdf.find("root");
    CHECK_TRUE(root_node != nullptr);
    if (root_node) {
        CHECK_EQ(root_node->get_string("win_key"), std::string("win_val"));
        CHECK_EQ(root_node->get_string("linux_key"), std::string("linux_val"));
        const auto *nested = root_node->find("nested");
        CHECK_TRUE(nested != nullptr && nested->get_string("inner") == "ok");
    }

    // Build 80-level deep VDF -> must fail cleanly without stack overflow.
    std::string deep_vdf;
    for (int i = 0; i < 80; ++i)
        deep_vdf.append("\"n\" { ");
    deep_vdf.append("\"k\" \"v\" ");
    for (int i = 0; i < 80; ++i)
        deep_vdf.append("} ");
    gbe::vdf::Node deep_root;
    CHECK_TRUE(!gbe::vdf::ParseText(deep_vdf, deep_root));

    // 4. VPK with invalid entry terminator (0x1234 instead of 0xFFFF) must be rejected.
#ifdef __WINDOWS__
    const std::string bad_vpk_path = "test_bad_term_dir.vpk";
#else
    const std::string bad_vpk_path = "/tmp/test_bad_term_dir.vpk";
#endif
    std::string tree;
    auto push_cstr = [&](const char *s) { tree.append(s, std::strlen(s) + 1); };
    push_cstr("txt");
    push_cstr("scripts");
    push_cstr("bad");
    const uint32_t crc = 0;
    const uint16_t preload = 0;
    const uint16_t archive_idx = 0x7FFFu;
    const uint32_t offset = 0;
    const uint32_t length = 2;
    const uint16_t bad_term = 0x1234u;
    tree.append(reinterpret_cast<const char *>(&crc), 4);
    tree.append(reinterpret_cast<const char *>(&preload), 2);
    tree.append(reinterpret_cast<const char *>(&archive_idx), 2);
    tree.append(reinterpret_cast<const char *>(&offset), 4);
    tree.append(reinterpret_cast<const char *>(&length), 4);
    tree.append(reinterpret_cast<const char *>(&bad_term), 2);
    push_cstr("");
    push_cstr("");
    push_cstr("");
    {
        std::ofstream out(bad_vpk_path, std::ios::binary);
        const uint32_t hdr[7] = {0x55AA1234u, 2u, static_cast<uint32_t>(tree.size()), 2u, 0u, 0u, 0u};
        out.write(reinterpret_cast<const char *>(hdr), sizeof(hdr));
        out.write(tree.data(), static_cast<std::streamsize>(tree.size()));
        out.write("ok", 2);
    }
    std::string extracted;
    CHECK_TRUE(!gbe::vpk::ExtractFileFromVpk(bad_vpk_path, "txt", "scripts", "bad", extracted));
    std::remove(bad_vpk_path.c_str());
}

} // namespace

int main() {
    TestDiagLogger();
    TestGcWireDirectAndWrappedRoundtrip();
    TestGcMessageRouterGuards();
    TestVpkAndVdfItemExtraction();
    TestBinaryPatchSpansAndProfiles();
    TestDotaSessionHubFsmAndReconnect();
    TestLanIpFilterPreservesVirtualLan();
    TestDotaReconnectRearmAndThreadSafety();
    TestMessageQueueDeadlines();
    TestConcurrentLobbyCommits();
    TestEconItemVpkPersistenceFilter();
    TestDotaHostWearableSessionHubLifecycle();
    TestDotaP2PRedirectAndCertDelayNoPopup();
    TestDotaSingleSourceOfTruthMutateAndPostGameGuards();
    TestGcWireHexAndWrappedExtraction();
    TestDotaRematchLanOwnerSignonAndAbandonGuards();
    TestDotaLobbyChatMemberNamesAnd2014Resolution();
    TestDotaMultiNicEndpointLockAndEarlyReconnect();
    TestWireOverflowAndVpkVdfHardening();

    if (g_failures == 0) {
        std::printf("[PASS] All test_gc_refactor suites passed (0 failures).\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] test_gc_refactor finished with %d failure(s).\n", g_failures);
    return 1;
}
