#include "gc_csgo/csgo_gc_coordinator.h"
#include "dll/steam_game_coordinator.h"
#include "diag/gbe_diag_log.h"
#include "gc_common/gc_message_router.h"
#include "gc_common/gc_wire_envelope.h"

#include <csgo/csgo_gcmessages.pb.h>
#include <tf2/base_gcmessages.pb.h>
#include <tf2/gcsdk_gcmessages.pb.h>
#include <tf2/gcsystemmsgs.pb.h>

namespace gbe {
namespace csgo {

namespace {

struct CsgoRouteCtx {
    Steam_Game_Coordinator &gc;
    bool is_server{false};
    CSteamID local_steam_id{};
};

bool SendReply(CsgoRouteCtx &ctx, const gc::GcDecodedPacket &req, uint32 response_emsg, const std::string &response_body) {
    uint32 wire_msg_type = 0;
    std::string wire_payload;
    if (!gc::BuildOutboundGcReply(req.delivery, response_emsg, req.has_source_job, req.source_job_id,
                                  response_body, wire_msg_type, wire_payload)) {
        return false;
    }
    ctx.gc.push_incoming_immediate(wire_msg_type, wire_payload);
    return true;
}

bool HandleClientHello(CsgoRouteCtx &ctx, const gc::GcDecodedPacket &req) {
    gamecoordinator::tf2::CMsgClientWelcome welcome;
    welcome.set_version(0);

    const auto &inv = ctx.gc.load_items_from_file();
    GBE_DIAG_INST(diag::Level::Info, ctx.is_server ? "SERVER_GC" : "CLIENT_GC", &ctx.gc,
                  "GC_CSGO", "ClientHello(4006) -> ClientWelcome(4004) items=%zu wrapped=%d",
                  inv.size(), req.delivery.wrapped ? 1 : 0);

    if (!SendReply(ctx, req, 4004u, welcome.SerializeAsString()))
        return false;

    if (!inv.empty()) {
        gamecoordinator::tf2::CMsgSOCacheSubscribed cache;
        cache.set_version(1);
        auto *owner = cache.mutable_owner_soid();
        owner->set_type(1);
        owner->set_id(ctx.local_steam_id.ConvertToUint64());
        auto *obj = cache.add_objects();
        obj->set_type_id(1);
        for (const auto &item : inv) {
            obj->add_object_data(ctx.gc.serialize_item_to_gcprotobuf(item, ctx.local_steam_id));
        }

        uint32 cache_msg_type = 0;
        std::string cache_payload;
        if (gc::BuildOutboundGcReply(req.delivery, 24u, false, 0, cache.SerializeAsString(), cache_msg_type, cache_payload)) {
            ctx.gc.push_incoming_immediate(cache_msg_type, cache_payload);
        }
    }
    return true;
}

bool HandleServerHello(CsgoRouteCtx &ctx, const gc::GcDecodedPacket &req) {
    gamecoordinator::tf2::CMsgServerWelcome welcome;
    welcome.set_min_allowed_version(0);
    welcome.set_active_version(0);
    GBE_DIAG_INST(diag::Level::Info, "SERVER_GC", &ctx.gc, "GC_CSGO",
                  "ServerHello(4007) -> ServerWelcome(4005) wrapped=%d", req.delivery.wrapped ? 1 : 0);
    return SendReply(ctx, req, 4005u, welcome.SerializeAsString());
}

bool HandleMatchmakingClientHello(CsgoRouteCtx &ctx, const gc::GcDecodedPacket &req) {
    using namespace gamecoordinator::csgo;
    CMsgGCCStrike15_v2_MatchmakingGC2ClientHello hello_resp;
    hello_resp.set_account_id(ctx.local_steam_id.GetAccountID());
    hello_resp.set_vac_banned(0);
    hello_resp.set_player_level(40);
    hello_resp.set_player_cur_xp(327680000);
    auto *commend = hello_resp.mutable_commendation();
    commend->set_cmd_friendly(10);
    commend->set_cmd_teaching(10);
    commend->set_cmd_leader(10);

    GBE_DIAG_INST(diag::Level::Info, "CLIENT_GC", &ctx.gc, "GC_CSGO",
                  "MatchmakingClient2GCHello(9109) -> MatchmakingGC2ClientHello(9110) account=%u wrapped=%d",
                  ctx.local_steam_id.GetAccountID(), req.delivery.wrapped ? 1 : 0);
    return SendReply(ctx, req, k_EMsgGCCStrike15_v2_MatchmakingGC2ClientHello, hello_resp.SerializeAsString());
}

} // namespace

bool HandleCsgoClientMessage(
    Steam_Game_Coordinator &gc,
    bool is_server,
    uint32 app_id,
    CSteamID local_steam_id,
    uint32 unMsgType,
    const void *pubData,
    uint32 cubData) {
    if ((unMsgType & gc::kProtoMask) == 0)
        return false;

    static const gc::GcMessageRouter<CsgoRouteCtx> router = []() {
        gc::GcMessageRouter<CsgoRouteCtx> r;
        r.Register(4006u, "CSGO_ClientHello(4006)", &HandleClientHello);
        r.Register(4007u, "CSGO_ServerHello(4007)", &HandleServerHello);
        r.Register(gamecoordinator::csgo::k_EMsgGCCStrike15_v2_MatchmakingClient2GCHello,
                   "CSGO_MatchmakingClient2GCHello(9109)", &HandleMatchmakingClientHello);
        return r;
    }();

    gc::GcDecodedPacket decoded{};
    const uint64 sid64 = local_steam_id.ConvertToUint64();
    if (gc::MaskEMsg(unMsgType) == gc::kEMsgClientToGC) {
        if (!gc::DecodeWrappedClientToGcPacket(app_id, sid64, pubData, cubData, decoded))
            return false;
    } else {
        if (!gc::DecodeDirectGcPacket(app_id, sid64, unMsgType, pubData, cubData, decoded))
            return false;
    }

    CsgoRouteCtx ctx{gc, is_server, local_steam_id};
    return router.Dispatch(ctx, decoded);
}

} // namespace csgo
} // namespace gbe
