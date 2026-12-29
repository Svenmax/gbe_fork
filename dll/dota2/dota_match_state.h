#ifndef GBE_DOTA_MATCH_STATE_H
#define GBE_DOTA_MATCH_STATE_H

#include "dota2/dota_session_state.h"

#include <chrono>
#include <optional>
#include <vector>

struct GBE_Dota7034RequestShape;

namespace gbe::dota::match {

// Local match transitions only. A remote LAN snapshot may legitimately skip steps.
enum class Step { Run, WaitForPlayers, HeroSelection, StrategyTime };

bool CanLaunch(const DotaLobbyState &lobby) noexcept;
bool CanProgress(const DotaLobbyState &lobby) noexcept;
void BeginSetup(DotaLobbyState &lobby) noexcept;
bool HasServerSetup(const DotaLobbyState &lobby) noexcept;
bool ApplyStep(DotaLobbyState &lobby, Step step, uint64 owner_id);
void BeginSignout(DotaLobbyState &lobby) noexcept;
void EnterPostGame(DotaLobbyState &lobby) noexcept;

// One 7034 may require several ordered SO updates. Only the fallback deadline
// belongs to an instance. The current match always comes from DotaSessionHub.
class Progression {
public:
    using Clock = std::chrono::steady_clock;
    std::vector<Step> OnPlayers(const DotaLobbyState &lobby, const GBE_Dota7034RequestShape &request,
                                uint64 owner_id, uint64 generation, Clock::time_point now);
    bool TakeStrategyFallback(const DotaLobbyState &lobby, uint64 generation, Clock::time_point now);
    bool HasFallback() const noexcept { return fallback_.has_value(); }
    void Reset() noexcept { fallback_.reset(); }

private:
    struct Fallback {
        uint64 generation;
        Clock::time_point due;
    };
    std::optional<Fallback> fallback_;
};

bool SetConnected(DotaLobbyState &lobby, uint64 owner_id, uint64 steam_id, bool connected);
bool UpdateRoster(DotaLobbyState &lobby, const GBE_Dota7034RequestShape &request, uint64 owner_id);

} // namespace gbe::dota::match
#endif
