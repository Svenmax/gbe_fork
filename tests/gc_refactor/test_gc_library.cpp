// Exercise the distributed library through the SDK ABI, without linking any emulator objects.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include "steam/steam_api.h"
#include "steam/isteamgamecoordinator.h"

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "GC library failure at line %d: %s\n", __LINE__, #expr); \
    return EXIT_FAILURE; \
} } while (false)

int main() {
#ifdef _WIN32
    const auto library = LoadLibraryA(".\\steam_api64.dll");
    auto symbol = [&](const char *name) { return GetProcAddress(library, name); };
#else
    const auto library = dlopen("./libsteam_api.so", RTLD_NOW | RTLD_LOCAL);
    if (!library)
        std::fprintf(stderr, "%s\n", dlerror());
    auto symbol = [&](const char *name) { return dlsym(library, name); };
#endif
    CHECK(library);
#define LOAD(fn) const auto fn = reinterpret_cast<decltype(&::fn)>(symbol(#fn)); CHECK(fn)
    LOAD(SteamAPI_Init);
    LOAD(SteamAPI_GetHSteamUser);
    LOAD(SteamInternal_FindOrCreateUserInterface);
    LOAD(SteamAPI_RunCallbacks);
    LOAD(SteamAPI_Shutdown);
#undef LOAD
    const char *app = std::getenv("SteamAppId");
    const bool csgo = app && (!std::strcmp(app, "730") || !std::strcmp(app, "4465480"));
    for (int i = 0; i < 10; ++i) {
        CHECK(SteamAPI_Init());
        const auto user = SteamAPI_GetHSteamUser();
        CHECK(user != 0);
        auto *gc = static_cast<ISteamGameCoordinator *>(
            SteamInternal_FindOrCreateUserInterface(user, "SteamGameCoordinator001"));
        CHECK(gc);
        SteamAPI_RunCallbacks();
        uint32 size = 0;
        CHECK(!gc->IsMessageAvailable(&size));
        // Use only the public vtable and an independent little-endian fixture.
        // ClientHello (4006), no extended header, protobuf field 1 = version 100.
        constexpr unsigned char hello[] = {0xa6, 0x0f, 0, 0x80, 0, 0, 0, 0, 0x08, 0x64};
        CHECK(gc->SendMessage_(4006u | 0x80000000u, hello, sizeof(hello)) == k_EGCResultOK);
        CHECK(gc->IsMessageAvailable(&size) && size >= 8);
        std::vector<unsigned char> reply(size);
        uint32 type = 0, received = 0;
        CHECK(gc->RetrieveMessage(&type, reply.data(), size - 1, &received) == k_EGCResultBufferTooSmall);
        CHECK(gc->IsMessageAvailable(&received) && received == size);
        CHECK(gc->RetrieveMessage(&type, reply.data(), size, &received) == k_EGCResultOK);
        CHECK(type == (4004u | 0x80000000u) && received == size);
        CHECK(std::memcmp(reply.data(), &type, sizeof(type)) == 0);
        if (csgo && (i % 2 == 0)) {
            // Check the public vtable without using this repo's protobuf bindings.
            for (uint32 expected : {9110u, 9194u}) {
                CHECK(gc->IsMessageAvailable(&size) && size > 8);
                reply.resize(size);
                CHECK(gc->RetrieveMessage(&type, reply.data(), size, &received) == k_EGCResultOK);
                CHECK(type == (expected | 0x80000000u) && received == size);
                CHECK(std::memcmp(reply.data(), &type, sizeof(type)) == 0);
            }
            CHECK(!gc->IsMessageAvailable(&size));
        }
        // Shutdown must also drop any unread post-login messages.
        SteamAPI_Shutdown();
    }
#ifdef _WIN32
    CHECK(FreeLibrary(library));
#else
    CHECK(dlclose(library) == 0);
#endif
    std::printf("[PASS] AppID %s regular API load, 10 SDK/GC init, hello, retry and shutdown cycles, unload\n",
                app ? app : "default");
}
