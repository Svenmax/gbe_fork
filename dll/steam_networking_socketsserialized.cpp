/* Copyright (C) 2019 Mr Goldberg
   This file is part of the Goldberg Emulator

   The Goldberg Emulator is free software; you can redistribute it and/or
   modify it under the terms of the GNU Lesser General Public
   License as published by the Free Software Foundation; either
   version 3 of the License, or (at your option) any later version.

   The Goldberg Emulator is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with the Goldberg Emulator; if not, see
   <http://www.gnu.org/licenses/>.  */

#include "dll/steam_networking_socketsserialized.h"
#include "dll/gbe_dota_reconnect_shared.h"
#include "diag/gbe_diag_log.h"
#include "game_profiles/app_profile_policy.h"

#include <chrono>
#include <cstring>

namespace {

constexpr int GBE_kSerializedRendezvousPort = -5434;
GBE_DotaP2PRedirectTracker GBE_dota_p2p_redirect_tracker{};

void GBE_LogSerializedNetSockTrace(const char *scope, uint64 local_id, uint64 remote_id, uint32 connection_id, uint32 size_or_reason)
{
    GBE_DIAG_DEBUG(
        scope ? scope : "NETSOCK_SERIALIZED_TRACE",
        "local_id=%llu remote_id=%llu connection_id=%u size_or_reason=%u",
        static_cast<unsigned long long>(local_id),
        static_cast<unsigned long long>(remote_id),
        connection_id,
        size_or_reason
    );
}

bool GBE_MaybeFireDotaP2PLanRedirect(
    Settings *settings,
    SteamCallBacks *callbacks,
    uint64 remote_steam_id,
    uint32 connection_id,
    const char *trigger_source,
    bool *matched_server_out = nullptr)
{
    if (!settings || !callbacks)
        return false;

    const bool intercept_enabled =
        gbe::profiles::GetAppRuntimePolicy(settings->get_local_game_id().AppID()).intercept_p2p_rendezvous_for_lan;

    GBE_DotaReconnectContext ctx{};
    if (!GBE_TryConsumeDotaP2PRedirectAttempt(
            intercept_enabled,
            remote_steam_id,
            connection_id,
            std::chrono::steady_clock::now(),
            GBE_dota_p2p_redirect_tracker,
            &ctx,
            matched_server_out)) {
        return false;
    }

    GBE_ReconnectLog(
        "GBE_RECONNECT",
        "Intercepted %s: remote_id=%llu conn_id=%u matches server_id=%llu, firing GameServerChangeRequested_t endpoint=%s",
        trigger_source ? trigger_source : "P2P",
        static_cast<unsigned long long>(remote_steam_id),
        connection_id,
        static_cast<unsigned long long>(ctx.server_id),
        ctx.connect);

    // Fire GameServerChangeRequested_t immediately (0.0s) so CHostStateMgr cancels the
    // P2P connect attempt and switches to direct LAN UDP before GetCertAsync() resolves.
    GameServerChangeRequested_t server_change{};
    std::strncpy(server_change.m_rgchServer, ctx.connect, sizeof(server_change.m_rgchServer) - 1);
    server_change.m_rgchServer[sizeof(server_change.m_rgchServer) - 1] = '\0';
    callbacks->addCBResult(server_change.k_iCallback, &server_change, sizeof(server_change), 0.0);

    // Also fire GameRichPresenceJoinRequested_t for belt-and-suspenders
    std::string connect_command = std::string("+connect ") + ctx.connect;
    GameRichPresenceJoinRequested_t rich_join{};
    rich_join.m_steamIDFriend = CSteamID(static_cast<uint64>(ctx.owner_steam_id));
    std::strncpy(rich_join.m_rgchConnect, connect_command.c_str(), sizeof(rich_join.m_rgchConnect) - 1);
    rich_join.m_rgchConnect[sizeof(rich_join.m_rgchConnect) - 1] = '\0';
    callbacks->addCBResult(rich_join.k_iCallback, &rich_join, sizeof(rich_join), 0.25);
    return true;
}

}


void Steam_Networking_Sockets_Serialized::steam_callback(void *object, Common_Message *msg)
{
    // PRINT_DEBUG_ENTRY();

    Steam_Networking_Sockets_Serialized *steam_networkingsockets = (Steam_Networking_Sockets_Serialized *)object;
    steam_networkingsockets->Callback(msg);
}

void Steam_Networking_Sockets_Serialized::steam_run_every_runcb(void *object)
{
    // PRINT_DEBUG_ENTRY();

    Steam_Networking_Sockets_Serialized *steam_networkingsockets = (Steam_Networking_Sockets_Serialized *)object;
    steam_networkingsockets->RunCallbacks();
}

Steam_Networking_Sockets_Serialized::Steam_Networking_Sockets_Serialized(class Settings *settings, class Networking *network, class SteamCallResults *callback_results, class SteamCallBacks *callbacks, class RunEveryRunCB *run_every_runcb)
{
    this->settings = settings;
    this->network = network;
    this->callback_results = callback_results;
    this->callbacks = callbacks;
    this->run_every_runcb = run_every_runcb;

    this->network->setCallback(CALLBACK_ID_USER_STATUS, settings->get_local_steam_id(), &Steam_Networking_Sockets_Serialized::steam_callback, this);
    this->network->setCallback(CALLBACK_ID_NETWORKING_SOCKETS, settings->get_local_steam_id(), &Steam_Networking_Sockets_Serialized::steam_callback, this);
    this->run_every_runcb->add(&Steam_Networking_Sockets_Serialized::steam_run_every_runcb, this);

}

Steam_Networking_Sockets_Serialized::~Steam_Networking_Sockets_Serialized()
{
    this->network->rmCallback(CALLBACK_ID_NETWORKING_SOCKETS, settings->get_local_steam_id(), &Steam_Networking_Sockets_Serialized::steam_callback, this);
    this->network->rmCallback(CALLBACK_ID_USER_STATUS, settings->get_local_steam_id(), &Steam_Networking_Sockets_Serialized::steam_callback, this);
    this->run_every_runcb->remove(&Steam_Networking_Sockets_Serialized::steam_run_every_runcb, this);
}

void Steam_Networking_Sockets_Serialized::SendP2PRendezvous( CSteamID steamIDRemote, uint32 unConnectionIDSrc, const void *pMsgRendezvous, uint32 cbRendezvous )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    GBE_LogSerializedNetSockTrace("NETSOCK_SERIALIZED_SEND_RENDEZVOUS", settings->get_local_steam_id().ConvertToUint64(), steamIDRemote.ConvertToUint64(), unConnectionIDSrc, cbRendezvous);

    // --- Dota 2 LAN reconnect / initial connect interception ---
    // BAllowDirectConnectToPeer intercepts on the main thread during ConnectP2P;
    // SendP2PRendezvous serves as a belt-and-suspenders fallback and suppresses
    // broadcasting useless P2P rendezvous frames when targeting the LAN server_id.
    bool matched_dota_server = false;
    GBE_MaybeFireDotaP2PLanRedirect(
        settings,
        callbacks,
        steamIDRemote.ConvertToUint64(),
        unConnectionIDSrc,
        "SendP2PRendezvous",
        &matched_dota_server);
    if (matched_dota_server)
        return;
    // --- End Dota 2 LAN connect interception ---

    if (!steamIDRemote.IsValid() || !pMsgRendezvous || cbRendezvous == 0)
        return;

    Common_Message msg;
    msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
    msg.set_dest_id(steamIDRemote.ConvertToUint64());
    msg.set_allocated_networking_sockets(new Networking_Sockets);
    msg.mutable_networking_sockets()->set_type(Networking_Sockets::DATA);
    msg.mutable_networking_sockets()->set_real_port(GBE_kSerializedRendezvousPort);
    msg.mutable_networking_sockets()->set_connection_id(unConnectionIDSrc);
    msg.mutable_networking_sockets()->set_data(pMsgRendezvous, cbRendezvous);
    network->sendTo(&msg, true);
}

void Steam_Networking_Sockets_Serialized::SendP2PConnectionFailure( CSteamID steamIDRemote, uint32 unConnectionIDDest, uint32 nReason, const char *pszReason )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    GBE_LogSerializedNetSockTrace("NETSOCK_SERIALIZED_SEND_FAILURE", settings->get_local_steam_id().ConvertToUint64(), steamIDRemote.ConvertToUint64(), unConnectionIDDest, nReason);

    if (!steamIDRemote.IsValid())
        return;

    if (gbe::profiles::GetAppRuntimePolicy(settings->get_local_game_id().AppID()).intercept_p2p_rendezvous_for_lan) {
        GBE_DotaReconnectContext ctx{};
        if (GBE_GetDotaReconnectContext(&ctx) && steamIDRemote.ConvertToUint64() == ctx.server_id) {
            GBE_dota_reconnect_eligible.store(true);
        }
    }

    SteamNetworkingSocketsRecvP2PFailure_t failure = {};
    failure.steamIDRemote = settings->get_local_steam_id().ConvertToUint64();
    failure.unConnectionIDDest = unConnectionIDDest;
    failure.nReason = nReason;
    if (pszReason) {
        std::strncpy(failure.pszReason, pszReason, sizeof(failure.pszReason) - 1);
    }

    Common_Message msg;
    msg.set_source_id(settings->get_local_steam_id().ConvertToUint64());
    msg.set_dest_id(steamIDRemote.ConvertToUint64());
    msg.set_allocated_networking_sockets(new Networking_Sockets);
    msg.mutable_networking_sockets()->set_type(Networking_Sockets::CONNECTION_END);
    msg.mutable_networking_sockets()->set_real_port(GBE_kSerializedRendezvousPort);
    msg.mutable_networking_sockets()->set_connection_id(unConnectionIDDest);
    msg.mutable_networking_sockets()->set_message_number(nReason);
    msg.mutable_networking_sockets()->set_data(&failure, sizeof(failure));
    network->sendTo(&msg, true);
}

SteamAPICall_t Steam_Networking_Sockets_Serialized::GetCertAsync()
{
    PRINT_DEBUG_ENTRY();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    struct SteamNetworkingSocketsCert_t data = {};
    data.m_eResult = k_EResultNoConnection;

    // Defer cert failure delivery during active Dota 2 LAN matches so ConnectP2P's
    // immediate redirect (fired at 0.0s in BAllowDirectConnectToPeer) cleanly closes
    // the temporary P2P connection before SteamNetworkingSocketsCert_t arrives; otherwise
    // P2P (which lacks UDP's IP_AllowWithoutAuth=1) fails locally with reason 5001 and
    // pops up a NETWORK_DISCONNECT_UNUSUAL error modal right before reconnecting.
    const bool intercept_enabled =
        gbe::profiles::GetAppRuntimePolicy(settings->get_local_game_id().AppID()).intercept_p2p_rendezvous_for_lan;
    const double cert_delay = GBE_ComputeDotaCertAsyncDelaySeconds(intercept_enabled);

    auto ret = callback_results->addCallResult(data.k_iCallback, &data, sizeof(data), cert_delay);
    callbacks->addCBResult(data.k_iCallback, &data, sizeof(data), cert_delay);
    return ret;
}

int Steam_Networking_Sockets_Serialized::GetNetworkConfigJSON( void *buf, uint32 cbBuf, const char *pszLauncherPartner )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    (void)pszLauncherPartner;
    if (buf && cbBuf > 0)
        reinterpret_cast<char *>(buf)[0] = '\0';
    return 0;
}

int Steam_Networking_Sockets_Serialized::GetNetworkConfigJSON( void *buf, uint32 cbBuf )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return GetNetworkConfigJSON(buf, cbBuf, "");
}

void Steam_Networking_Sockets_Serialized::CacheRelayTicket( const void *pTicket, uint32 cbTicket )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
}

uint32 Steam_Networking_Sockets_Serialized::GetCachedRelayTicketCount()
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return 0;
}

int Steam_Networking_Sockets_Serialized::GetCachedRelayTicket( uint32 idxTicket, void *buf, uint32 cbBuf )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return 0;
}

void Steam_Networking_Sockets_Serialized::PostConnectionStateMsg( const void *pMsg, uint32 cbMsg )
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
}

bool Steam_Networking_Sockets_Serialized::GetSTUNServer(int dont_know, char *buf, unsigned int len)
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    if (buf && len > 0)
        buf[0] = '\0';
    return false;
}

bool Steam_Networking_Sockets_Serialized::BAllowDirectConnectToPeer(SteamNetworkingIdentity const &identity)
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    const uint64 remote_steam_id = identity.GetSteamID64();
    GBE_LogSerializedNetSockTrace("NETSOCK_SERIALIZED_ALLOW_DIRECT", settings->get_local_steam_id().ConvertToUint64(), remote_steam_id, 0, 1);

    // Intercept Dota 2 LAN P2P connect/reconnect immediately on the main thread during
    // ConnectP2P (before worker-thread SendP2PRendezvous or deferred GetCertAsync).
    GBE_MaybeFireDotaP2PLanRedirect(
        settings,
        callbacks,
        remote_steam_id,
        0,
        "BAllowDirectConnectToPeer");
    return true;
}

int Steam_Networking_Sockets_Serialized::BeginAsyncRequestFakeIP(int a)
{
    PRINT_DEBUG_TODO();
    std::lock_guard<std::recursive_mutex> lock(global_mutex);
    return true;
}

void Steam_Networking_Sockets_Serialized::RunCallbacks()
{
    
}

void Steam_Networking_Sockets_Serialized::Callback(Common_Message *msg)
{
    if (msg->has_low_level()) {
        if (msg->low_level().type() == Low_Level::CONNECT) {
            
        }

        if (msg->low_level().type() == Low_Level::DISCONNECT) {

        }
    }

    if (msg->has_networking_sockets() && msg->networking_sockets().real_port() == GBE_kSerializedRendezvousPort) {
        const Networking_Sockets &net_msg = msg->networking_sockets();
        if (net_msg.type() == Networking_Sockets::DATA) {
            SteamNetworkingSocketsRecvP2PRendezvous_t data = {};
            data.steamIDRemote = msg->source_id();
            data.unConnectionIDSrc = static_cast<uint32>(net_msg.connection_id());
            data.m_cbRendezvous = static_cast<uint32>(std::min<size_t>(net_msg.data().size(), sizeof(data.m_MsgRendezvous)));
            if (data.m_cbRendezvous > 0)
                std::memcpy(data.m_MsgRendezvous, net_msg.data().data(), data.m_cbRendezvous);

            GBE_LogSerializedNetSockTrace("NETSOCK_SERIALIZED_RECV_RENDEZVOUS", settings->get_local_steam_id().ConvertToUint64(), msg->source_id(), data.unConnectionIDSrc, data.m_cbRendezvous);
            callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));
        } else if (net_msg.type() == Networking_Sockets::CONNECTION_END) {
            SteamNetworkingSocketsRecvP2PFailure_t data = {};
            if (net_msg.data().size() >= sizeof(data)) {
                std::memcpy(&data, net_msg.data().data(), sizeof(data));
            } else {
                data.steamIDRemote = msg->source_id();
                data.unConnectionIDDest = static_cast<uint32>(net_msg.connection_id());
                data.nReason = static_cast<uint32>(net_msg.message_number());
            }

            GBE_LogSerializedNetSockTrace("NETSOCK_SERIALIZED_RECV_FAILURE", settings->get_local_steam_id().ConvertToUint64(), msg->source_id(), data.unConnectionIDDest, data.nReason);
            callbacks->addCBResult(data.k_iCallback, &data, sizeof(data));
        }
    }
}
