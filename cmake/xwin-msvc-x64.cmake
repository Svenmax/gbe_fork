set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR AMD64)

set(XWIN_DIR "/opt/xwin" CACHE PATH "Path to xwin splatted MSVC CRT and Windows SDK")

set(CMAKE_C_COMPILER   "/usr/bin/clang-cl-18")
set(CMAKE_CXX_COMPILER "/usr/bin/clang-cl-18")
set(CMAKE_LINKER       "/usr/bin/lld-link-18")
set(CMAKE_AR           "/usr/bin/llvm-lib-18")
set(CMAKE_MT           "/usr/bin/llvm-mt-18")
set(CMAKE_RC_COMPILER  "/usr/bin/llvm-rc-18")

set(CMAKE_C_COMPILER_TARGET   "x86_64-pc-windows-msvc")
set(CMAKE_CXX_COMPILER_TARGET "x86_64-pc-windows-msvc")

set(_XWIN_IMSVC_FLAGS
    "--target=x86_64-pc-windows-msvc /imsvc ${XWIN_DIR}/crt/include /imsvc ${XWIN_DIR}/sdk/include/ucrt /imsvc ${XWIN_DIR}/sdk/include/um /imsvc ${XWIN_DIR}/sdk/include/shared /imsvc ${XWIN_DIR}/sdk/include/winrt /D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH -Wno-unused-command-line-argument")

set(CMAKE_C_FLAGS_INIT   "${_XWIN_IMSVC_FLAGS}")
set(CMAKE_CXX_FLAGS_INIT "${_XWIN_IMSVC_FLAGS}")

set(CMAKE_RC_FLAGS_INIT
    "/I${XWIN_DIR}/crt/include /I${XWIN_DIR}/sdk/include/ucrt /I${XWIN_DIR}/sdk/include/um /I${XWIN_DIR}/sdk/include/shared /I${XWIN_DIR}/sdk/include/winrt")

set(_XWIN_LINK_FLAGS
    "/machine:x64 /LIBPATH:${XWIN_DIR}/crt/lib/x64 /LIBPATH:${XWIN_DIR}/sdk/lib/ucrt/x64 /LIBPATH:${XWIN_DIR}/sdk/lib/um/x64")

set(CMAKE_EXE_LINKER_FLAGS_INIT    "${_XWIN_LINK_FLAGS}")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "${_XWIN_LINK_FLAGS}")
set(CMAKE_MODULE_LINKER_FLAGS_INIT "${_XWIN_LINK_FLAGS}")

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
set(CMAKE_TRY_COMPILE_CONFIGURATION "Release")

# Force release static CRT (/MT + _ITERATOR_DEBUG_LEVEL=0) even in Debug builds so
# prebuilt Release third-party .lib archives (protobuf/abseil/curl/SDL3) link cleanly
# and zero Debug VC++ redistributable DLLs (ucrtbased.dll) are required on target PCs.
set(CMAKE_C_FLAGS_DEBUG_INIT   "/MT /O1 /Z7 /DNDEBUG")
set(CMAKE_CXX_FLAGS_DEBUG_INIT "/MT /O1 /Z7 /DNDEBUG")
set(CMAKE_SHARED_LINKER_FLAGS_DEBUG_INIT "/DEBUG")
set(CMAKE_EXE_LINKER_FLAGS_DEBUG_INIT    "/DEBUG")
