#ifndef GBE_DOTA_CAPTURE_TEMPLATES_H
#define GBE_DOTA_CAPTURE_TEMPLATES_H

#include "dll/base.h"
#include <array>
#include <cstddef>

// Official Valve Dota 2 wire capture templates & donor rewrite constants.
// Defined once in dota_capture_templates.cpp to keep protocol handlers clean and avoid TU duplication.

extern const uint8 GBE_kDotaClientWelcomeTemplate[894];
extern const std::array<uint8, 2> GBE_kOldDotaVersionVarint;
extern const std::array<uint8, 4> GBE_kOldDotaAccountIdVarint;
extern const std::array<uint8, 9> GBE_kOldDotaSteamIdVarint;
extern const std::array<uint8, 8> GBE_kOldDotaLobbyIdVarint;
extern const std::array<uint8, 8> GBE_kOldDotaSteamIdFixed64;
extern const std::array<uint8, 8> GBE_kOldDotaPersonaSteamIdFixed64;
extern const std::array<uint8, 4> GBE_kOldDotaAccountIdFixed32;
extern const std::array<uint8, 8> GBE_kOldDotaPracticeLobbyLobbyIdVarint;
extern const std::array<uint8, 5> GBE_kOldDotaPracticeLobbyMatchIdVarint;
extern const std::array<uint8, 8> GBE_kOldDotaPracticeLobbyServerIdFixed64;
extern const std::array<uint8, 5> GBE_kOldDotaPracticeLobbyGameStartTimeVarint;
extern const char *const GBE_kOldDotaPracticeLobbyConnect;
extern const char *const GBE_kOldDotaPracticeLobbyLobbyIdText;
extern const char *const GBE_kOldDotaPracticeLobbyLobbyIdTextAlt;
extern const char *const GBE_kLocalDotaPracticeLobbyLoopbackEndpoint;
extern const char *const GBE_kDotaAbandonPersonaStatePrivateLobbyPostgameHex;
extern const char *const GBE_kDotaAbandonPersonaStatePrivateLobbyNoLobbyHex;
extern const char *const GBE_kDotaAbandonPersonaStateInitHex;
extern const char *const GBE_kDotaLaunchPersonaStateInitServerSetupHex;
extern const char *const GBE_kDotaLaunchPersonaStateFindingMatchServerSetupHex;
extern const char *const GBE_kDotaLaunchPersonaStateFindingMatchRunHex;
extern const char *const GBE_kDotaLaunchPersonaStatePrivateLobbyRunHex;
extern const char *const GBE_kDota8730TemplateHex;
extern const char *const GBE_kDota8331TemplateHex;
extern const char *const GBE_kDotaOfficial032PracticeLobby26Hex;
extern const char *const GBE_kDotaOfficial8745TemplateHex;
extern const char *const GBE_kDotaPracticeLobbyLaunchCacheSubscribedOfficialHex;
extern const char *const GBE_kDotaPracticeLobbyLaunchCacheSubscribedPreludeHex;
extern const char *const GBE_kDotaPracticeLobbyLaunchCacheSubscribedLargePreludeHex;
extern const uint8 GBE_kDotaCacheSubscribedTemplate[7483];
extern const uint8 GBE_kDota8678Template[10];
extern const uint8 GBE_kDota8136Template[17];
extern const uint8 GBE_kDota2538Template[16];
extern const uint8 GBE_kDota2618Template[19];
extern const uint8 GBE_kDota8674Template[19];
extern const uint8 GBE_kDota8677Template[21];
extern const uint8 GBE_kDota7198Template[333];
extern const uint8 GBE_kDota8079Template[19];
extern const uint8 GBE_kDota8854Template[53];
extern const uint8 GBE_kDota9024Template[23];
extern const uint8 GBE_kDotaPracticeLobbyResponseTemplate[19];
extern const uint8 GBE_kDotaPracticeLobbySOUpdateTemplate[184];
extern const uint8 GBE_kDotaPracticeLobbyCacheSubscribedTemplate[312];

#endif // GBE_DOTA_CAPTURE_TEMPLATES_H
