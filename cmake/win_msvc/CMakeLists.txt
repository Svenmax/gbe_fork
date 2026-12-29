cmake_minimum_required(VERSION 3.22)
project(gbe_win_msvc LANGUAGES C CXX RC)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")

get_filename_component(GBE_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(GBE_DEPS_DIR "${GBE_ROOT}/build/deps/win/vs2022" CACHE PATH "Windows x64 MSVC static dependencies root")
set(EMU_BUILD_STRING "local_msvc" CACHE STRING "Emulator build string")

# Common compile flags matching premake5.lua Visual Studio configuration
add_compile_options(
    $<$<COMPILE_LANGUAGE:C,CXX>:/MT>
    $<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>
    $<$<COMPILE_LANGUAGE:C,CXX>:/bigobj>
    $<$<COMPILE_LANGUAGE:CXX>:/EHsc>
    $<$<COMPILE_LANGUAGE:CXX>:/permissive->
    $<$<COMPILE_LANGUAGE:CXX>:/Zc:char8_t->
    -Wno-switch
    -Wno-ignored-attributes
    -Wno-deprecated-declarations
    -Wno-microsoft-include
    -Wno-nonportable-include-path
    -Wno-unused-value
    -Wno-unused-function
    -Wno-unused-variable
)

add_link_options(
    /NOLOGO
    /DYNAMICBASE
    /MERGE:.retplne=.rdata
    /MERGE:memcpy_=.rdata
    /MERGE:_RDATA=.rdata
    /MERGE:protodes=.rdata
    /MERGE:malloc_h=.text
)

set(GBE_COMMON_INCLUDES
    "${GBE_ROOT}/dll"
    "${GBE_ROOT}/proto_gen/win"
    "${GBE_ROOT}/libs"
    "${GBE_ROOT}/libs/utfcpp"
    "${GBE_ROOT}/helpers"
    "${GBE_ROOT}/crash_printer"
    "${GBE_ROOT}/sdk"
    "${GBE_ROOT}/overlay_experimental"
    "${GBE_DEPS_DIR}/libssq/install64/include"
    "${GBE_DEPS_DIR}/curl/install64/include"
    "${GBE_DEPS_DIR}/protobuf/install64/include"
    "${GBE_DEPS_DIR}/zlib/install64/include"
    "${GBE_DEPS_DIR}/mbedtls/install64/include"
    "${GBE_DEPS_DIR}/opus/install64/include"
    "${GBE_DEPS_DIR}/portaudio/install64/include"
    "${GBE_DEPS_DIR}/sdl/install64/include"
)

set(GBE_OVERLAY_INCLUDES
    "${GBE_DEPS_DIR}/ingame_overlay/install64/include"
    "${GBE_DEPS_DIR}/ingame_overlay/deps/System/install64/include"
    "${GBE_DEPS_DIR}/ingame_overlay/deps/mini_detour/install64/include"
)

set(GBE_COMMON_DEFINES
    UNICODE
    _UNICODE
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
    _CRT_SECURE_NO_WARNINGS
    UTF_CPP_CPLUSPLUS=201703L
    CURL_STATICLIB
    CONTROLLER_SUPPORT
    "EMU_BUILD_STRING=${EMU_BUILD_STRING}"
    $<$<CONFIG:Release>:NDEBUG>
    $<$<CONFIG:Release>:EMU_RELEASE_BUILD>
    $<$<CONFIG:Debug>:DEBUG>
    $<$<CONFIG:Debug>:_ITERATOR_DEBUG_LEVEL=0>
)

file(GLOB_RECURSE GBE_DLL_SRCS CONFIGURE_DEPENDS
    "${GBE_ROOT}/dll/*.c"
    "${GBE_ROOT}/dll/*.cc"
    "${GBE_ROOT}/dll/*.cpp"
    "${GBE_ROOT}/dll/*.cxx"
)
list(FILTER GBE_DLL_SRCS EXCLUDE REGEX ".*/dll/wrap\\.cpp$")

file(GLOB_RECURSE GBE_PROTO_SRCS CONFIGURE_DEPENDS
    "${GBE_ROOT}/proto_gen/win/*.cc"
    "${GBE_ROOT}/proto_gen/win/*.cpp"
)

set(GBE_BASE_EXTRA_SRCS
    "${GBE_ROOT}/libs/gamepad/gamepad.c"
    "${GBE_ROOT}/libs/simpleini/ConvertUTF.c"
    "${GBE_ROOT}/crash_printer/win.cpp"
    "${GBE_ROOT}/helpers/common_helpers.cpp"
    "${GBE_ROOT}/helpers/dbg_log.cpp"
)

file(GLOB GBE_DETOURS_SRCS CONFIGURE_DEPENDS "${GBE_ROOT}/libs/detours/*.cpp")
file(GLOB GBE_OVERLAY_SRCS CONFIGURE_DEPENDS "${GBE_ROOT}/overlay_experimental/*.cpp")

# Collect all protobuf + absl + utf8_range .lib archives dynamically from install64/lib
file(GLOB GBE_PROTO_ABSL_LIBS "${GBE_DEPS_DIR}/protobuf/install64/lib/*.lib")
list(FILTER GBE_PROTO_ABSL_LIBS EXCLUDE REGEX ".*(libprotobuf-lite|libupb)\\.lib$")

set(GBE_WIN_SYS_LIBS
    ws2_32.lib
    iphlpapi.lib
    wldap32.lib
    winmm.lib
    bcrypt.lib
    dbghelp.lib
    ntdll.lib
    ole32.lib
    oleaut32.lib
    uuid.lib
    setupapi.lib
    imm32.lib
    version.lib
    winhttp.lib
    crypt32.lib
    Xinput9_1_0.lib
    delayimp.lib
    gdi32.lib
    dwmapi.lib
    opengl32.lib
    user32.lib
    advapi32.lib
    shell32.lib
)

set(GBE_DEPS_STATIC_LIBS
    "${GBE_DEPS_DIR}/libssq/install64/lib/ssq.lib"
    "${GBE_DEPS_DIR}/zlib/install64/lib/zs.lib"
    "${GBE_DEPS_DIR}/curl/install64/lib/libcurl.lib"
    "${GBE_DEPS_DIR}/mbedtls/install64/lib/mbedtls.lib"
    "${GBE_DEPS_DIR}/mbedtls/install64/lib/mbedx509.lib"
    "${GBE_DEPS_DIR}/mbedtls/install64/lib/mbedcrypto.lib"
    "${GBE_DEPS_DIR}/opus/install64/lib/opus.lib"
    "${GBE_DEPS_DIR}/portaudio/install64/lib/portaudio.lib"
    "${GBE_DEPS_DIR}/sdl/install64/lib/SDL3-static.lib"
    ${GBE_PROTO_ABSL_LIBS}
)

set(GBE_OVERLAY_STATIC_LIBS
    "${GBE_DEPS_DIR}/ingame_overlay/install64/lib/ingame_overlay.lib"
    "${GBE_DEPS_DIR}/ingame_overlay/deps/System/install64/lib/system.lib"
    "${GBE_DEPS_DIR}/ingame_overlay/deps/mini_detour/install64/lib/mini_detour.lib"
)

# Shared object library for proto + base files to avoid compiling them 3 times
add_library(gbe_proto_objs OBJECT ${GBE_PROTO_SRCS})
target_include_directories(gbe_proto_objs PRIVATE ${GBE_COMMON_INCLUDES})
target_compile_definitions(gbe_proto_objs PRIVATE ${GBE_COMMON_DEFINES})
target_compile_options(gbe_proto_objs PRIVATE -w)

# 1. api_regular -> steam_api64.dll
add_library(api_regular SHARED
    ${GBE_DLL_SRCS}
    ${GBE_BASE_EXTRA_SRCS}
    $<TARGET_OBJECTS:gbe_proto_objs>
    "${GBE_ROOT}/resources/win/api/64/resources.rc"
)
set_target_properties(api_regular PROPERTIES
    OUTPUT_NAME "steam_api64"
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "${GBE_ROOT}/build/win/msvc/$<LOWER_CASE:$<CONFIG>>/regular/x64"
    LIBRARY_OUTPUT_DIRECTORY "${GBE_ROOT}/build/win/msvc/$<LOWER_CASE:$<CONFIG>>/regular/x64"
    ARCHIVE_OUTPUT_DIRECTORY "${GBE_ROOT}/build/win/msvc/$<LOWER_CASE:$<CONFIG>>/regular/x64"
)
target_include_directories(api_regular PRIVATE ${GBE_COMMON_INCLUDES})
target_compile_definitions(api_regular PRIVATE ${GBE_COMMON_DEFINES})
target_link_libraries(api_regular PRIVATE ${GBE_DEPS_STATIC_LIBS} ${GBE_WIN_SYS_LIBS})
target_link_options(api_regular PRIVATE /DELAYLOAD:XINPUT9_1_0.dll)

# 2. api_experimental -> experimental/x64/steam_api64.dll
add_library(api_experimental SHARED
    ${GBE_DLL_SRCS}
    ${GBE_BASE_EXTRA_SRCS}
    ${GBE_DETOURS_SRCS}
    ${GBE_OVERLAY_SRCS}
    $<TARGET_OBJECTS:gbe_proto_objs>
    "${GBE_ROOT}/resources/win/api/64/resources.rc"
)
set_target_properties(api_experimental PROPERTIES
    OUTPUT_NAME "steam_api64"
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "${GBE_ROOT}/build/win/msvc/$<LOWER_CASE:$<CONFIG>>/experimental/x64"
    LIBRARY_OUTPUT_DIRECTORY "${GBE_ROOT}/build/win/msvc/$<LOWER_CASE:$<CONFIG>>/experimental/x64"
    ARCHIVE_OUTPUT_DIRECTORY "${GBE_ROOT}/build/win/msvc/$<LOWER_CASE:$<CONFIG>>/experimental/x64"
)
target_include_directories(api_experimental PRIVATE ${GBE_COMMON_INCLUDES} ${GBE_OVERLAY_INCLUDES})
target_compile_definitions(api_experimental PRIVATE
    ${GBE_COMMON_DEFINES}
    EMU_OVERLAY
    ImTextureID=ImU64
    EMU_EXPERIMENTAL_BUILD
)
target_link_libraries(api_experimental PRIVATE ${GBE_OVERLAY_STATIC_LIBS} ${GBE_DEPS_STATIC_LIBS} ${GBE_WIN_SYS_LIBS})
target_link_options(api_experimental PRIVATE /DELAYLOAD:XINPUT9_1_0.dll)

# 3. steamclient_experimental -> steamclient_experimental/steamclient64.dll
set(GBE_STEAMCLIENT_SRCS ${GBE_DLL_SRCS})
list(FILTER GBE_STEAMCLIENT_SRCS EXCLUDE REGEX ".*/dll/flat\\.cpp$")
add_library(steamclient_experimental SHARED
    ${GBE_STEAMCLIENT_SRCS}
    ${GBE_BASE_EXTRA_SRCS}
    ${GBE_DETOURS_SRCS}
    ${GBE_OVERLAY_SRCS}
    $<TARGET_OBJECTS:gbe_proto_objs>
    "${GBE_ROOT}/resources/win/client/64/resources.rc"
)
set_target_properties(steamclient_experimental PROPERTIES
    OUTPUT_NAME "steamclient64"
    PREFIX ""
    RUNTIME_OUTPUT_DIRECTORY "${GBE_ROOT}/build/win/msvc/$<LOWER_CASE:$<CONFIG>>/steamclient_experimental"
    LIBRARY_OUTPUT_DIRECTORY "${GBE_ROOT}/build/win/msvc/$<LOWER_CASE:$<CONFIG>>/steamclient_experimental"
    ARCHIVE_OUTPUT_DIRECTORY "${GBE_ROOT}/build/win/msvc/$<LOWER_CASE:$<CONFIG>>/steamclient_experimental"
)
target_include_directories(steamclient_experimental PRIVATE ${GBE_COMMON_INCLUDES} ${GBE_OVERLAY_INCLUDES})
target_compile_definitions(steamclient_experimental PRIVATE
    ${GBE_COMMON_DEFINES}
    STEAMCLIENT_DLL
    EMU_OVERLAY
    ImTextureID=ImU64
    EMU_EXPERIMENTAL_BUILD
)
target_link_libraries(steamclient_experimental PRIVATE ${GBE_OVERLAY_STATIC_LIBS} ${GBE_DEPS_STATIC_LIBS} ${GBE_WIN_SYS_LIBS})
target_link_options(steamclient_experimental PRIVATE /DELAYLOAD:XINPUT9_1_0.dll)

# 4. test_gc_refactor -> test_gc_refactor_x64.exe
add_executable(test_gc_refactor
    "${GBE_ROOT}/dll/diag/gbe_diag_log.cpp"
    "${GBE_ROOT}/dll/diag/gc_packet_recorder.cpp"
    "${GBE_ROOT}/dll/gc_common/gc_wire_envelope.cpp"
    "${GBE_ROOT}/dll/gc_common/gc_message_queue.cpp"
    "${GBE_ROOT}/dll/gc_common/vpk_vdf_reader.cpp"
    "${GBE_ROOT}/dll/dota2/econ_unlock_items.cpp"
    "${GBE_ROOT}/dll/dota2/dota_session_hub.cpp"
    "${GBE_ROOT}/dll/patches/binary_patch_engine.cpp"
    "${GBE_ROOT}/dll/game_profiles/app_profile_policy.cpp"
    "${GBE_ROOT}/tests/gc_refactor/test_gc_refactor.cpp"
)
set_target_properties(test_gc_refactor PROPERTIES
    OUTPUT_NAME "test_gc_refactor_x64"
    RUNTIME_OUTPUT_DIRECTORY "${GBE_ROOT}/build/win/msvc/$<LOWER_CASE:$<CONFIG>>/tests/gc_refactor"
)
target_include_directories(test_gc_refactor PRIVATE "${GBE_ROOT}/dll" "${GBE_ROOT}/sdk" "${GBE_ROOT}/helpers")
target_compile_definitions(test_gc_refactor PRIVATE GBE_NO_PROTOBUF _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
target_link_libraries(test_gc_refactor PRIVATE psapi.lib kernel32.lib)

# 5. test_gc_proto -> test_gc_proto_x64.exe (Protobuf-enabled GC protocol & SO builder tests)
add_executable(test_gc_proto
    "${GBE_ROOT}/dll/diag/gbe_diag_log.cpp"
    "${GBE_ROOT}/dll/diag/gc_packet_recorder.cpp"
    "${GBE_ROOT}/dll/gc_common/gc_item_codec.cpp"
    "${GBE_ROOT}/dll/gc_common/gc_wire_envelope.cpp"
    "${GBE_ROOT}/dll/gc_common/vpk_vdf_reader.cpp"
    "${GBE_ROOT}/dll/dota2/econ_unlock_items.cpp"
    "${GBE_ROOT}/dll/dota2/dota_session_hub.cpp"
    "${GBE_ROOT}/dll/dota2/dota_match_state.cpp"
    "${GBE_ROOT}/dll/dota2/dota_lobby_kv.cpp"
    "${GBE_ROOT}/dll/dota2/dota_lobby_service.cpp"
    "${GBE_ROOT}/dll/dota2/dota_capture_templates.cpp"
    "${GBE_ROOT}/dll/dota2/dota_proto_wire_patchers.cpp"
    "${GBE_ROOT}/dll/dota2/dota_lobby_so_builders.cpp"
    "${GBE_ROOT}/dll/dota2/dota_welcome_proto_builders.cpp"
    "${GBE_ROOT}/tests/gc_refactor/test_gc_proto.cpp"
    $<TARGET_OBJECTS:gbe_proto_objs>
)
set_target_properties(test_gc_proto PROPERTIES
    OUTPUT_NAME "test_gc_proto_x64"
    RUNTIME_OUTPUT_DIRECTORY "${GBE_ROOT}/build/win/msvc/$<LOWER_CASE:$<CONFIG>>/tests/gc_refactor"
)
target_include_directories(test_gc_proto PRIVATE ${GBE_COMMON_INCLUDES})
target_compile_definitions(test_gc_proto PRIVATE ${GBE_COMMON_DEFINES})
target_link_libraries(test_gc_proto PRIVATE ${GBE_PROTO_ABSL_LIBS} psapi.lib ws2_32.lib advapi32.lib bcrypt.lib dbghelp.lib kernel32.lib)

# Exercise the exact regular client/server objects with networking disabled.
# The runner supplies an isolated steam_settings folder and AppID.
add_executable(test_gc_integration EXCLUDE_FROM_ALL
    "${GBE_ROOT}/tests/gc_refactor/test_gc_integration.cpp"
    $<TARGET_OBJECTS:api_regular>
    $<TARGET_OBJECTS:gbe_proto_objs>
)
set_target_properties(test_gc_integration PROPERTIES
    OUTPUT_NAME "test_gc_integration_x64"
    RUNTIME_OUTPUT_DIRECTORY "${GBE_ROOT}/build/win/msvc/$<LOWER_CASE:$<CONFIG>>/tests/gc_refactor"
)
target_include_directories(test_gc_integration PRIVATE ${GBE_COMMON_INCLUDES})
target_compile_definitions(test_gc_integration PRIVATE ${GBE_COMMON_DEFINES})
target_link_libraries(test_gc_integration PRIVATE ${GBE_DEPS_STATIC_LIBS} ${GBE_WIN_SYS_LIBS})
target_link_options(test_gc_integration PRIVATE /DELAYLOAD:XINPUT9_1_0.dll)
