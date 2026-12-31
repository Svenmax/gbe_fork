#!/usr/bin/env bash
set -euo pipefail

cd "$(dirname "$0")"

function help_page() {
  cat <<'EOF'
Usage: ./build_win_cross.sh [options] [targets...]

Cross-compile Windows x64 Steam Emulator DLLs on Linux using clang-cl + lld-link + xwin
(100% native Microsoft Visual C++ ABI: x86_64-pc-windows-msvc, static /MT CRT).

Options:
  --deps         Extract & cross-compile Windows x64 third-party static libraries (.lib)
  --release      Build Release configuration (default)
  --debug        Build Debug configuration
  --genproto     Force regenerating protobuf C++ sources in proto_gen/win
  --reconfigure  Force re-running CMake configure step
  --j N          Parallel build jobs (default: 2 on low-memory machines)
  --help         Show this help message

Default target if none specified:
  api_regular    -> build/win/msvc/<cfg>/regular/x64/steam_api64.dll

Other targets:
  api_experimental         -> build/win/msvc/<cfg>/experimental/x64/steam_api64.dll
  steamclient_experimental -> build/win/msvc/<cfg>/steamclient_experimental/steamclient64.dll
  test_gc_refactor         -> build/win/msvc/<cfg>/tests/gc_refactor/test_gc_refactor_x64.exe
  test_gc_proto            -> build/win/msvc/<cfg>/tests/gc_refactor/test_gc_proto_x64.exe
  test_gc_integration      -> build/win/msvc/<cfg>/tests/gc_refactor/test_gc_integration_x64.exe
EOF
}

BUILD_DEPS=0
BUILD_CFG="Release"
FORCE_GENPROTO=0
FORCE_RECONFIG=0
BUILD_JOBS=2
TARGETS=()

while [[ $# -gt 0 ]]; do
  case "$1" in
    --deps)
      BUILD_DEPS=1
      shift
      ;;
    --release)
      BUILD_CFG="Release"
      shift
      ;;
    --debug)
      BUILD_CFG="Debug"
      shift
      ;;
    --genproto)
      FORCE_GENPROTO=1
      shift
      ;;
    --reconfigure)
      FORCE_RECONFIG=1
      shift
      ;;
    --nogen)
      shift
      ;;
    --j)
      BUILD_JOBS="${2:?missing value for --j}"
      shift 2
      ;;
    --help|-h)
      help_page
      exit 0
      ;;
    *)
      TARGETS+=("$1")
      shift
      ;;
  esac
done

if [[ ${#TARGETS[@]} -eq 0 ]]; then
  TARGETS=("api_regular")
fi

for tool in clang-cl-18 lld-link-18 llvm-lib-18 llvm-rc-18 cmake ninja python3 openssl osslsigncode; do
  if ! command -v "$tool" >/dev/null 2>&1; then
    echo "Error: required tool '$tool' not found in PATH." >&2
    exit 1
  fi
done

XWIN_DIR="${XWIN_DIR:-/opt/xwin}"
if [[ ! -d "$XWIN_DIR/crt/lib/x64" || ! -d "$XWIN_DIR/sdk/lib/um/x64" ]]; then
  echo "Error: xwin MSVC SDK not found at $XWIN_DIR." >&2
  exit 1
fi

PREMAKE_EXE="./third-party/common/linux/premake/premake5"
chmod +x "$PREMAKE_EXE"
TOOLCHAIN_FILE="$(pwd)/cmake/xwin-msvc-x64.cmake"

if [[ $BUILD_DEPS -eq 1 ]]; then
  echo "==> Cross-compiling Windows x64 MSVC static dependencies (jobs=$BUILD_JOBS)..."
  env CMAKE_GENERATOR=Ninja "$PREMAKE_EXE" \
    --file="premake5-deps.lua" \
    --custom-cmake=/usr/bin/cmake \
    --cmake-toolchain="$TOOLCHAIN_FILE" \
    --all-ext --all-build --64-build \
    --j="$BUILD_JOBS" --clean --os=windows vs2022

  find build/deps/win/vs2022 -maxdepth 4 -type d -name "build64" -exec rm -rf {} + 2>/dev/null || true
fi

# Generate proto_gen/win C++ sources using host Linux protoc if needed
if [[ $FORCE_GENPROTO -eq 1 || ! -f proto_gen/win/dota/dota_gcmessages.pb.h || ! -f proto_gen/win/csgo/csgo_gcmessages.pb.h ||
      dll/gc_csgo/csgo_gcmessages.proto -nt proto_gen/win/csgo/csgo_gcmessages.pb.h ||
      dll/net.proto -nt proto_gen/win/net.pb.h ]]; then
  PROTOC_BIN="$(pwd)/build/deps/linux/gmake/protobuf/install64/bin/protoc"
  if [[ ! -x "$PROTOC_BIN" ]]; then
    PROTOC_BIN="$(command -v protoc)"
  fi
  echo "==> Generating proto_gen/win C++ sources via $PROTOC_BIN..."
  mkdir -p proto_gen/win proto_gen/win/tf2 proto_gen/win/dota proto_gen/win/csgo
  "$PROTOC_BIN" dll/gc_steam/steammessages.proto -I./dll/gc_steam --cpp_out=proto_gen/win
  "$PROTOC_BIN" dll/gc_tf2/*.proto -I./dll/gc_steam -I./dll/gc_tf2 --cpp_out=proto_gen/win/tf2
  "$PROTOC_BIN" dll/gc_dota/*.proto -I./dll/gc_dota --cpp_out=proto_gen/win/dota
  "$PROTOC_BIN" dll/gc_csgo/*.proto -I./dll/gc_csgo --cpp_out=proto_gen/win/csgo
  "$PROTOC_BIN" dll/net.proto -I./dll/ --cpp_out=proto_gen/win
fi

CFG_LOWER="$(echo "$BUILD_CFG" | tr '[:upper:]' '[:lower:]')"
BUILD_DIR="build/project/msvc/win_${CFG_LOWER}"
EMU_BUILD_ID="$(git rev-parse --short HEAD 2>/dev/null || echo local_msvc)"

if [[ $FORCE_RECONFIG -eq 1 || ! -f "$BUILD_DIR/build.ninja" ]]; then
  echo "==> Configuring CMake+Ninja MSVC build in $BUILD_DIR (cfg=$BUILD_CFG, emubuild=$EMU_BUILD_ID)..."
  cmake -G Ninja \
    -S cmake/win_msvc \
    -B "$BUILD_DIR" \
    -DCMAKE_TOOLCHAIN_FILE="$TOOLCHAIN_FILE" \
    -DCMAKE_BUILD_TYPE="$BUILD_CFG" \
    -DXWIN_DIR="$XWIN_DIR" \
    -DEMU_BUILD_STRING="$EMU_BUILD_ID"
fi

echo "==> Building Windows x64 MSVC [${BUILD_CFG}]: ${TARGETS[*]} (jobs=$BUILD_JOBS)"
cmake --build "$BUILD_DIR" --parallel "$BUILD_JOBS" --target "${TARGETS[@]}"

# Apply Valve "VLV\0" DOS stub (--dosstub) + 4096-bit RSA SHA256 Authenticode signature (--winsign)
# matching native premake5.lua postbuildcommands (file_dos_stub + sign_helper.bat).
python3 - "build/win/msvc/${CFG_LOWER}" <<'PY'
import os, struct, subprocess, sys, tempfile

out_root = sys.argv[1]
dlls = []
for dirpath, _, filenames in os.walk(out_root):
    for fn in filenames:
        if fn.lower().endswith(".dll"):
            dlls.append(os.path.join(dirpath, fn))

if not dlls:
    sys.exit(0)

with tempfile.TemporaryDirectory() as tmp:
    key_pem = os.path.join(tmp, "pvt.pem")
    crt_pem = os.path.join(tmp, "cert.pem")
    subprocess.check_call([
        "openssl", "req", "-x509", "-nodes", "-days", "5525",
        "-newkey", "rsa:4096", "-keyout", key_pem, "-out", crt_pem,
        "-subj", "/CN=GSE/OU=GSE/O=GSE/C=UK",
        "-addext", "basicConstraints=critical,CA:true",
        "-addext", "keyUsage=digitalSignature",
        "-addext", "subjectKeyIdentifier=hash",
        "-addext", "authorityKeyIdentifier=keyid:always,issuer:always",
        "-addext", "subjectAltName=email:GSE,URI:GSE",
        "-addext", "issuerAltName=issuer:copy",
        "-addext", "extendedKeyUsage=codeSigning",
        "-addext", "crlDistributionPoints=URI:GSE",
    ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    for dll in sorted(dlls):
        stripped_dll = dll + ".unsigned"
        res = subprocess.run(
            ["osslsigncode", "remove-signature", "-in", dll, "-out", stripped_dll],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        if res.returncode == 0 and os.path.exists(stripped_dll):
            os.replace(stripped_dll, dll)
        elif os.path.exists(stripped_dll):
            os.remove(stripped_dll)

        with open(dll, "r+b") as f:
            hdr = f.read(0x1000)
            if len(hdr) >= 0x80 and hdr[:2] == b"MZ":
                e_lfanew, = struct.unpack_from("<I", hdr, 0x3C)
                if e_lfanew >= 0x4C and e_lfanew + 0x58 <= len(hdr) and hdr[e_lfanew:e_lfanew+4] == b"PE\x00\x00":
                    num_sections, = struct.unpack_from("<H", hdr, e_lfanew + 6)
                    opt_hdr_size, = struct.unpack_from("<H", hdr, e_lfanew + 20)
                    size_of_headers, = struct.unpack_from("<I", hdr, e_lfanew + 24 + 60)
                    sec_table_off = e_lfanew + 24 + opt_hdr_size
                    pe_size = size_of_headers
                    for s_idx in range(num_sections):
                        s_off = sec_table_off + s_idx * 40
                        if s_off + 40 <= len(hdr):
                            raw_sz, = struct.unpack_from("<I", hdr, s_off + 16)
                            pe_size += raw_sz
                    f.seek(0x40)
                    f.write(b"VLV\x00" + struct.pack("<II", 1, pe_size))
        signed_dll = dll + ".signed"
        subprocess.check_call([
            "osslsigncode", "sign",
            "-certs", crt_pem, "-key", key_pem,
            "-n", "GSE", "-h", "sha256",
            "-in", dll, "-out", signed_dll,
        ], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        os.replace(signed_dll, dll)
        print(f"  [signed+vlv_dosstub] {dll}")
PY

echo "==> Done! Built Windows MSVC x64 artifacts:"
find "build/win/msvc/${CFG_LOWER}" -type f \( -name "*.dll" -o -name "*.exe" \) | sort
