#include "diag/gbe_diag_log.h"
#include "diag/gc_packet_recorder.h"
#include "gc_common/gc_wire_envelope.h"
#include "gc_common/gc_message_router.h"
#include "gc_common/vpk_vdf_reader.h"
#include "dota2/econ_unlock_items.h"
#include "dota2/dota_session_hub.h"
#include "dota2/econ_item_persistence_policy.h"
#include "dll/gbe_dota_reconnect_shared.h"
#include "dll/lan_ip_filter.h"
#include "patches/binary_patch_engine.h"
#include "game_profiles/app_profile_policy.h"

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
#ifdef __WINDOWS__
    const char *log_path = "test_gbe_diag_tmp.log";
    _putenv_s("GBE_LOG_PATH", log_path);
    _putenv_s("GBE_LOG", "debug");
    _putenv_s("GBE_LOG_FILTER", "-SUPPRESSED_SCOPE");
#else
    const char *log_path = "/tmp/test_gbe_diag_tmp.log";
    std::remove(log_path);
    setenv("GBE_LOG_PATH", log_path, 1);
    setenv("GBE_LOG", "debug", 1);
    setenv("GBE_LOG_FILTER", "-SUPPRESSED_SCOPE", 1);
#endif

    gbe::diag::SetLevel(gbe::diag::Level::Debug);
    CHECK_TRUE(gbe::diag::IsEnabled(gbe::diag::Level::Info, "TEST_SCOPE"));
    CHECK_TRUE(!gbe::diag::IsEnabled(gbe::diag::Level::Debug, "SUPPRESSED_SCOPE"));
    CHECK_TRUE(!gbe::diag::IsEnabled(gbe::diag::Level::Trace, "TEST_SCOPE"));

    GBE_DIAG_INST(gbe::diag::Level::Info, "CLIENT_GC", reinterpret_cast<const void *>(0x1234), "TEST_SCOPE", "hello %d", 42);
    GBE_DIAG_DEBUG("SUPPRESSED_SCOPE", "should_not_appear");

    // Verify symbolic EMsg lookup & GC Packet Flight Recorder
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(570u, 7038u)), std::string("k_EMsgGCPracticeLobbyCreate"));
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(570u, 4513u)), std::string("k_EMsgGCLobbyInviteResponse"));
    CHECK_EQ(std::string(gbe::diag::LookupGcEMsgName(730u, 9110u)), std::string("k_EMsgGCCStrike15_v2_MatchmakingGC2ClientHello"));
    gbe::diag::SetPacketRecorderEnabled(true);
    const uint8_t sample_pkt[] = {0x08, 0x01};
    gbe::diag::RecordGcPacket(gbe::diag::PacketDir::SendToGc, false, reinterpret_cast<const void *>(0x1234),
                              570u, 7038u | 0x80000000u, false, true, 0x99ULL, sample_pkt, sizeof(sample_pkt));
    gbe::diag::SetPacketRecorderEnabled(false);

    gbe::diag::Flush();

    std::ifstream in(log_path);
    std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    CHECK_TRUE(content.find("[CLIENT_GC:") != std::string::npos);
    CHECK_TRUE(content.find("[TEST_SCOPE] hello 42") != std::string::npos);
    CHECK_TRUE(content.find("[GC_PKT_TAP] TX->GC app=570 emsg=7038(k_EMsgGCPracticeLobbyCreate)") != std::string::npos);
    CHECK_TRUE(content.find("should_not_appear") == std::string::npos);
    in.close();
    std::remove(log_path);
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

#ifdef __linux__
    // Verify ELF PT_LOAD PF_R|PF_X discovery finds libc without bogus 100MB spans.
    static const char *const kLibcCandidates[] = {"libc.so", nullptr};
    std::vector<gbe::patches::MemorySpan> exec_spans;
    std::vector<gbe::patches::MemorySpan> read_spans;
    const char *matched = nullptr;
    CHECK_TRUE(gbe::patches::QueryLoadedModuleSpans(kLibcCandidates, exec_spans, read_spans, &matched));
    CHECK_TRUE(!exec_spans.empty());
    CHECK_TRUE(exec_spans[0].size > 0 && exec_spans[0].size < 50 * 1024 * 1024);
#endif

    // Verify AppID runtime policies for Dota 2 (570), CS:GO (730), and generic games (480).
    const auto dota_pol = gbe::profiles::GetAppRuntimePolicy(570u);
    CHECK_TRUE(dota_pol.force_client_logged_on);
    CHECK_TRUE(dota_pol.suppress_auth_ticket_cancel_broadcast);
    CHECK_TRUE(dota_pol.intercept_p2p_rendezvous_for_lan);

    const auto csgo_pol = gbe::profiles::GetAppRuntimePolicy(730u);
    CHECK_TRUE(csgo_pol.force_client_logged_on);
    CHECK_TRUE(!csgo_pol.suppress_auth_ticket_cancel_broadcast);

    const auto spacewar_pol = gbe::profiles::GetAppRuntimePolicy(480u);
    CHECK_TRUE(!spacewar_pol.force_client_logged_on);
    CHECK_TRUE(!spacewar_pol.intercept_p2p_rendezvous_for_lan);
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
    CHECK_EQ(hub.shared_lobby().state, 2u);
    CHECK_EQ(hub.shared_lobby().game_state, 2u);
    CHECK_EQ(hub.shared_lobby().server_id, 0x0140C18FCA587C01ULL);

    // 3. Brand-new lobby_id from Client GC starts fresh at state=0/game_state=0 (no stale bleed-over!)
    GBE_SharedDotaLobbyState new_lob{};
    new_lob.active = true;
    new_lob.lobby_id = 29999999999999999ULL;
    new_lob.state = 0u;
    new_lob.game_state = 0u;
    hub.PublishSharedLobby(new_lob, "test_new_lobby", /*is_server=*/false, nullptr);
    CHECK_EQ(hub.shared_lobby().lobby_id, 29999999999999999ULL);
    CHECK_EQ(hub.shared_lobby().state, 0u);
    CHECK_EQ(hub.shared_lobby().game_state, 0u);
    CHECK_TRUE(!GBE_GetDotaReconnectContext(&rctx));

    // 4. Normal signout deferred finalization lifecycle
    hub.ArmNormalSignoutAfter25(29999999999999999ULL, "7004_signout", true, nullptr);
    CHECK_TRUE(hub.IsNormalSignoutPendingAfter25());
    uint64 consumed_id = 0;
    CHECK_TRUE(hub.ConsumeNormalSignoutAfter25(&consumed_id, "25_retrieved", true, nullptr));
    CHECK_EQ(consumed_id, 29999999999999999ULL);
    CHECK_TRUE(!hub.IsNormalSignoutPendingAfter25());

    hub.ResetAllForTests();
}

constexpr uint32_t MakeIPv4(uint8_t a, uint8_t b, uint8_t c, uint8_t d) noexcept {
    return (static_cast<uint32_t>(a) << 24u) |
           (static_cast<uint32_t>(b) << 16u) |
           (static_cast<uint32_t>(c) << 8u) |
           static_cast<uint32_t>(d);
}

void TestLanIpFilterPreservesVirtualLan() {
    // Poison ranges must be rejected:
    CHECK_TRUE(gbe::net::IsPoisonConnectIPv4(MakeIPv4(0, 0, 0, 0)));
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
    TestEconItemVpkPersistenceFilter();

    if (g_failures == 0) {
        std::printf("[PASS] All test_gc_refactor suites passed (0 failures).\n");
        return 0;
    }
    std::fprintf(stderr, "[FAIL] test_gc_refactor finished with %d failure(s).\n", g_failures);
    return 1;
}
