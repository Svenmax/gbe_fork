#pragma once

#include <cstdint>
#include <memory>

class Steam_Game_Coordinator;
class Settings;
class Networking;
class Local_Storage;
class Common_Message;

namespace gbe::csgo {

constexpr bool SupportsApp(uint32_t id) noexcept {
    return id == 730 || id == 4465480;
}

// Owned by one Steam GC endpoint. All calls run under GBE's callback lock.
class CsgoGcCoordinator {
  public:
    CsgoGcCoordinator(Steam_Game_Coordinator &host, Settings &settings, Networking &network,
                      Local_Storage &storage);
    ~CsgoGcCoordinator();
    void HandleMessage(uint32_t type, const void *data, uint32_t size);
    void OnClientConnected(uint64_t id);
    void OnClientDisconnected(uint64_t id);
    void OnNetworkMessage(const Common_Message &message);
    void OnRunCallbacks();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace gbe::csgo
