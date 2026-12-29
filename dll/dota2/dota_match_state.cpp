#include "dota2/dota_match_state.h"
#include "dota2/dota_gc_types.h"
#include "dota2/dota_so_proto_builders.h"

#include <algorithm>

namespace gbe::dota::match {
namespace {

constexpr uint32 kServerSetup = 1;
constexpr uint32 kRun = 2;
constexpr uint32 kPostGame = 3;
constexpr uint32 kWaiting = 1;
constexpr uint32 kHeroSelection = 2;
constexpr uint32 kStrategyTime = 3;
constexpr uint32 kGameEnded = 6;
constexpr uint32 kAllPick = 1;

bool WaitingForPeers(const DotaLobbyState &lobby, uint64 owner_id) {
    if (!lobby.lan && !GBE_ParseDotaPracticeLobbyConnectIPv4(lobby.connect))
        return false;
    for (const auto &member : lobby.members) {
        if (member.steam_id && member.steam_id != owner_id && !member.connected)
            return true;
    }
    return false;
}

template<typename T>
bool Assign(T &field, T value) {
    if (field == value)
        return false;
    field = value;
    return true;
}

} // namespace

bool CanLaunch(const DotaLobbyState &lobby) noexcept {
    return lobby.active && lobby.lobby_id && !lobby.abandon_postgame_active &&
           !lobby.state && !lobby.game_state && !lobby.match_id;
}

bool CanProgress(const DotaLobbyState &lobby) noexcept {
    return lobby.active && lobby.lobby_id && lobby.match_id &&
           !lobby.abandon_postgame_active && lobby.state < kPostGame;
}

bool HasServerSetup(const DotaLobbyState &lobby) noexcept {
    return CanProgress(lobby) && lobby.game_start_time && !lobby.connect.empty();
}

void BeginSetup(DotaLobbyState &lobby) noexcept {
    lobby.state = kServerSetup;
    lobby.game_state = 0;
    lobby.launch_phase = HasServerSetup(lobby) ? GBE_kDotaLaunchPhaseSetupSynced : GBE_kDotaLaunchPhaseRequested;
}

bool ApplyStep(DotaLobbyState &lobby, Step step, uint64 owner_id) {
    if (!CanProgress(lobby))
        return false;

    switch (step) {
    case Step::Run:
        if (lobby.state != kServerSetup || lobby.game_state != 0 || !HasServerSetup(lobby) ||
            lobby.launch_phase < GBE_kDotaLaunchPhaseSetupSynced)
            return false;
        lobby.state = kRun;
        lobby.launch_phase = GBE_kDotaLaunchPhaseRunQueued;
        return true;
    case Step::WaitForPlayers:
        if (lobby.state != kRun || lobby.game_state > kWaiting ||
            (lobby.game_state == 0 && lobby.launch_phase < GBE_kDotaLaunchPhaseRunQueued))
            return false;
        lobby.game_state = kWaiting;
        return true;
    case Step::HeroSelection:
        if (lobby.state != kRun || lobby.game_state != kWaiting || WaitingForPeers(lobby, owner_id))
            return false;
        lobby.game_state = kHeroSelection;
        return true;
    case Step::StrategyTime:
        if (lobby.state != kRun || lobby.game_state != kHeroSelection || WaitingForPeers(lobby, owner_id))
            return false;
        lobby.game_state = kStrategyTime;
        return true;
    }
    return false;
}

void BeginSignout(DotaLobbyState &lobby) noexcept {
    lobby.state = std::max(lobby.state, kRun);
    lobby.game_state = std::max(lobby.game_state, kGameEnded);
}

void EnterPostGame(DotaLobbyState &lobby) noexcept {
    lobby.state = kPostGame;
    lobby.game_state = kGameEnded;
    lobby.abandon_postgame_active = true;
}

std::vector<Step> Progression::OnPlayers(
    const DotaLobbyState &lobby, const GBE_Dota7034RequestShape &request,
    uint64 owner_id, uint64 generation, Clock::time_point now) {
    if (!CanProgress(lobby))
        return {};

    // Always expose WAIT_FOR_PLAYERS for at least one poll, even if a server
    // reports a later state in its first packet after 4511.
    if (lobby.state == kServerSetup && lobby.launch_4511_seen && lobby.game_state == 0 &&
        lobby.launch_phase >= GBE_kDotaLaunchPhaseSetupSynced && HasServerSetup(lobby))
        return {Step::Run, Step::WaitForPlayers};
    if (lobby.state != kRun)
        return {};
    if (lobby.game_state == 0 && lobby.launch_phase >= GBE_kDotaLaunchPhaseRunQueued)
        return {Step::WaitForPlayers};

    std::vector<Step> steps;
    if (lobby.game_state == kWaiting) {
        steps.push_back(Step::WaitForPlayers); // Refresh before selection, even when a peer is missing.
        if (!request.has_game_state || request.game_state < kHeroSelection || WaitingForPeers(lobby, owner_id))
            return steps;
        steps.push_back(Step::HeroSelection);
    } else if (lobby.game_state != kHeroSelection) {
        return steps;
    }

    if ((request.has_game_state && request.game_state >= kStrategyTime) ||
        (request.has_send_reason && request.send_reason == 10)) {
        if (!WaitingForPeers(lobby, owner_id)) {
            Reset();
            steps.push_back(Step::StrategyTime);
        }
    } else if (lobby.game_mode == kAllPick && request.has_game_state && request.game_state == kHeroSelection &&
               request.has_send_reason && request.send_reason == 2 &&
               (!fallback_ || fallback_->generation != generation) && !WaitingForPeers(lobby, owner_id)) {
        fallback_ = Fallback{generation, now + std::chrono::seconds(1)};
    }
    return steps;
}

bool Progression::TakeStrategyFallback(const DotaLobbyState &lobby, uint64 generation, Clock::time_point now) {
    if (!fallback_)
        return false;
    if (fallback_->generation != generation || !CanProgress(lobby) || lobby.game_mode != kAllPick ||
        lobby.state != kRun || lobby.game_state != kHeroSelection) {
        Reset();
        return false;
    }
    if (now < fallback_->due)
        return false;
    Reset();
    // ApplyStep rechecks the live peer list before committing.
    return true;
}

bool SetConnected(DotaLobbyState &lobby, uint64 owner_id, uint64 steam_id, bool connected) {
    if (!steam_id)
        return false;
    const bool owner = steam_id == owner_id;
    bool changed = false;
    if (owner)
        changed = Assign(lobby.owner_connected, connected);
    for (auto &member : lobby.members) {
        if (member.steam_id != steam_id)
            continue;
        changed |= Assign(member.connected, connected);
        if (connected)
            changed |= Assign(member.leaver_status, 0u);
        return changed;
    }
    if (connected && !owner) {
        auto &member = lobby.members.emplace_back();
        member.steam_id = steam_id;
        member.account_id = CSteamID(steam_id).GetAccountID();
        member.team = GBE_kDotaTeamPlayerPool;
        member.connected = true;
        return true;
    }
    return changed;
}

bool UpdateRoster(DotaLobbyState &lobby, const GBE_Dota7034RequestShape &request, uint64 owner_id) {
    bool changed = false;
    // Insert newcomers before resolving their draft and hero in this same packet.
    for (const auto &player : request.connected_players) {
        if (!player.steam_id)
            continue;
        changed |= SetConnected(lobby, owner_id, player.steam_id, true);
        if (!player.has_hero_id || !player.hero_id)
            continue;
        if (player.steam_id == owner_id)
            changed |= Assign(lobby.owner_hero_id, player.hero_id);
        for (auto &member : lobby.members) {
            if (member.steam_id == player.steam_id)
                changed |= Assign(member.hero_id, player.hero_id);
        }
    }
    for (const auto &draft : request.drafts) {
        if (!draft.steam_id)
            continue;
        const auto apply = [&](uint32 &team, uint32 &slot) {
            if (draft.has_team)
                changed |= Assign(team, draft.team);
            if (draft.has_team_slot && draft.team_slot != UINT32_MAX)
                changed |= Assign(slot, draft.team_slot + 1u);
        };
        if (draft.steam_id == owner_id)
            apply(lobby.owner_team, lobby.owner_slot);
        for (auto &member : lobby.members) {
            if (member.steam_id == draft.steam_id)
                apply(member.team, member.slot);
        }
    }
    for (const auto &player : request.disconnected_players)
        changed |= SetConnected(lobby, owner_id, player.steam_id, false);
    return changed;
}

} // namespace gbe::dota::match
