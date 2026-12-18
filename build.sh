#!/usr/bin/env bash
# Usage examples:
#   ./build.sh                         # Release build, shared libs, RTTI on
#   ./build.sh debug                   # Debug build, shared libs, RTTI on
#   ./build.sh minsize                 # MinSizeRel build, shared libs, RTTI on
#   ./build.sh dyn_lib                 # Release build, shared libs, RTTI on
#   ./build.sh debug dyn_lib           # Debug build, shared libs, RTTI on
#   ./build.sh sta_lib                 # Release build, static libs, RTTI on
#   ./build.sh debug sta_lib           # Debug build, static libs, RTTI on
#   ./build.sh sta_lib nortti          # Release build, static libs, RTTI off
#   ./build.sh debug sta_lib nortti    # Debug build, static libs, RTTI off
#
# If LLVM_DIR or Z3_DIR points to an existing directory, that installation is used.
# Otherwise, this script installs/downloads the supported prebuilt dependencies.
#
# Linux dependencies include: build-essential libncurses5 libncurses-dev cmake zlib1g-dev xz-utils

set -e
set -o pipefail

jobs="${SVF_BUILD_JOBS:-8}"

#########
# Variables and paths
#########
SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)
SVFHOME="${SCRIPT_DIR}"
sysOS=$(uname -s)
arch=$(uname -m)

MajorLLVMVer=22
MinorLLVMVer=1
PatchLLVMVer=0
LLVMVer="${MajorLLVMVer}.${MinorLLVMVer}.${PatchLLVMVer}"
LLVM_SDK_TAG="llvm_${MajorLLVMVer}"
Z3Ver=4.15.4

# MSYS2 Clang64 LLVM package revision for Windows MinGW
# Pkg format: mingw-w64-clang-x86_64-*-${MajorLLVMVer}.${MinorLLVMVer}.${MSYS2_LLVM_PATCH}-${MSYS2_LLVM_BUILD}-any.pkg.tar.zst
MSYS2_LLVM_PATCH="8"
MSYS2_LLVM_BUILD="3"
MSYS2_PKG_SUFFIX="${MajorLLVMVer}.${MinorLLVMVer}.${MSYS2_LLVM_PATCH}-${MSYS2_LLVM_BUILD}-any"

# Keep LLVM version suffix for version checking and better debugging.
# Keep this consistent with LLVM_DIR in setup.sh and llvm_version in Dockerfile.
LLVMHome="llvm-${LLVMVer}.obj"
Z3Home="z3.obj"

UbuntuArmLLVM_RTTI="https://github.com/SVF-tools/SVF/releases/download/SVF-3.3/llvm-${LLVMVer}-ubuntu26-rtti-aarch64.tar.gz"
UbuntuArmLLVM="https://github.com/llvm/llvm-project/releases/download/llvmorg-${LLVMVer}/LLVM-${LLVMVer}-Linux-ARM64.tar.xz"
UbuntuLLVM_RTTI="https://github.com/SVF-tools/SVF/releases/download/SVF-3.3/llvm-${LLVMVer}-ubuntu26-rtti-x86-64.tar.gz"
UbuntuLLVM="https://github.com/llvm/llvm-project/releases/download/llvmorg-${LLVMVer}/LLVM-${LLVMVer}-Linux-X64.tar.xz"
WindowsLLVM="https://github.com/llvm/llvm-project/releases/download/llvmorg-${LLVMVer}/clang+llvm-${LLVMVer}-x86_64-pc-windows-msvc.tar.xz"
SourceLLVM="https://github.com/llvm/llvm-project/archive/refs/tags/llvmorg-${LLVMVer}.zip"

Z3PrebuiltBase="https://github.com/Z3Prover/z3/releases/download/z3-${Z3Ver}"
# The official wheel contains the native SDK and supports Ubuntu 22.04 onward.
UbuntuZ3="${Z3PrebuiltBase}/z3_solver-${Z3Ver}.0-py3-none-manylinux_2_17_x86_64.manylinux2014_x86_64.whl"
UbuntuZ3Arm="${Z3PrebuiltBase}/z3-${Z3Ver}-arm64-glibc-2.34.zip"
MacOSZ3Arm="${Z3PrebuiltBase}/z3-${Z3Ver}-arm64-osx-13.7.6.zip"
MacOSZ3="${Z3PrebuiltBase}/z3-${Z3Ver}-x64-osx-13.7.6.zip"
WindowsZ3="${Z3PrebuiltBase}/z3-${Z3Ver}-x64-win.zip"

BUILD_TYPE="Release"
BUILD_DYN_LIB="ON"
RTTI="ON"
ENABLE_ASSERTIONS="${SVF_ENABLE_ASSERTIONS:-ON}"
PLATFORM=""
urlLLVM=""
urlZ3=""

usage() {
    cat <<USAGE
Usage: ./build.sh [debug|minsize] [dyn_lib|sta_lib] [rtti|nortti]

Options:
  debug      Build Debug instead of Release.
  minsize    Build MinSizeRel to reduce binary size.
  dyn_lib    Build shared libraries. This is the default.
  sta_lib    Build static libraries.
  rtti       Enable LLVM RTTI (downloads custom RTTI builds if available). This is the default.
  nortti     Disable LLVM RTTI (uses official upstream LLVM releases).

Environment variables:
  LLVM_DIR           Use an existing LLVM installation.
  Z3_DIR             Use an existing Z3 installation.
  GMP_DIR, MPFR_DIR  Use existing GMP and MPFR installations.
  VCPKG_DIR          Path to a standalone vcpkg installation for MSVC.
  SVF_BUILD_JOBS     Number of parallel build jobs. Default: 8.
  SVF_SANITIZER      Sanitizer option passed to CMake.
  SVF_ENABLE_ASSERTIONS  Enable assertions. Default: ON.
USAGE
}

parse_args() {
    for arg in "$@"; do
        case "$arg" in
            [Dd]ebug)
                BUILD_TYPE="Debug"
                ;;
            [Mm]insize|[Mm]in[Ss]ize[Rr]el)
                BUILD_TYPE="MinSizeRel"
                ;;
            [Dd]yn_[Ll]ib)
                BUILD_DYN_LIB="ON"
                ;;
            [Ss]ta_[Ll]ib)
                BUILD_DYN_LIB="OFF"
                ;;
            [Nn]ortti)
                RTTI="OFF"
                ;;
            [Rr]tti)
                RTTI="ON"
                ;;
            -h|--help|[Hh]elp)
                usage
                exit 0
                ;;
            *)
                echo "Warning: ignoring unknown argument '$arg'."
                ;;
        esac
    done
}

normalise_options() {
    # Windows builds (both MSVC and MinGW) must use static libraries due to circular symbol dependencies across SvfCore and SvfLLVM
    if [[ "$PLATFORM" == windows-* ]]; then
        if [[ "$BUILD_DYN_LIB" == "ON" ]]; then
            echo "Notice: Windows builds require static libraries. Forcing BUILD_DYN_LIB=OFF (sta_lib)."
            BUILD_DYN_LIB="OFF"
        fi
    fi
}

detect_platform() {
    case "${sysOS}" in
        MINGW*|MSYS*|CYGWIN*|Windows_NT)
            if command -v cl >/dev/null 2>&1; then
                PLATFORM="windows-msvc"
            else
                PLATFORM="windows-mingw"
            fi
            ;;
        *)
            case "${sysOS}-${arch}" in
                Linux-x86_64|Linux-amd64)
                    PLATFORM="ubuntu-x86_64"
                    ;;
                Linux-aarch64|Linux-arm64)
                    PLATFORM="ubuntu-aarch64"
                    ;;
                Darwin-arm64)
                    PLATFORM="macos-arm64"
                    ;;
                Darwin-x86_64|Darwin-amd64)
                    PLATFORM="macos-x86_64"
                    ;;
                *)
                    echo "Unsupported platform: ${sysOS}/${arch}"
                    echo "Supported platforms: Linux x86_64, Linux aarch64/arm64, macOS arm64, macOS x86_64, Windows (MSVC / MinGW)."
                    exit 1
                    ;;
            esac
            ;;
    esac
}

select_dependency_urls() {
    case "$PLATFORM" in
        windows-msvc)
            urlLLVM="$WindowsLLVM"
            urlZ3="$WindowsZ3"
            ;;
        windows-mingw)
            urlLLVM=""
            urlZ3="$WindowsZ3"
            ;;
        ubuntu-x86_64)
            if [[ "$RTTI" == "ON" ]]; then
                urlLLVM="$UbuntuLLVM_RTTI"
            else
                urlLLVM="$UbuntuLLVM"
            fi
            urlZ3="$UbuntuZ3"
            ;;
        ubuntu-aarch64)
            if [[ "$RTTI" == "ON" ]]; then
                urlLLVM="$UbuntuArmLLVM_RTTI"
            else
                urlLLVM="$UbuntuArmLLVM"
            fi
            urlZ3="$UbuntuZ3Arm"
            ;;
        macos-arm64)
            # LLVM uses Homebrew on macOS. Z3 uses its official prebuilt package.
            urlLLVM=""
            urlZ3="$MacOSZ3Arm"
            ;;
        macos-x86_64)
            # The official release also provides a prebuilt Z3 for Intel Macs.
            urlLLVM=""
            urlZ3="$MacOSZ3"
            ;;
    esac
}

print_config() {
    echo "Build configuration:"
    echo "  Platform:       ${PLATFORM} (${sysOS}/${arch})"
    echo "  Build type:     ${BUILD_TYPE}"
    echo "  Shared libs:    ${BUILD_DYN_LIB}"
    echo "  Assertions:     ${ENABLE_ASSERTIONS}"
    echo "  LLVM RTTI:      ${RTTI}"
    echo "  Jobs:           ${jobs}"
    echo "  LLVM_DIR:       ${LLVM_DIR:-n/a}"
    echo "  Z3_DIR:         ${Z3_DIR:-n/a}"
}

require_cmd() {
    if [[ $# -lt 1 || $# -gt 2 ]]; then
        echo "$0: bad args to require_cmd!"
        exit 1
    fi

    local cmd="$1"
    local hint="${2:-$1}"

    if ! command -v "$cmd" >/dev/null 2>&1; then
        echo "Cannot find $cmd. Please install $hint."
        exit 1
    fi
}

# Downloads $1 (URL) to $2 (target destination) using curl or wget.
generic_download_file() {
    if [[ $# -ne 2 ]]; then
        echo "$0: bad args to generic_download_file!"
        exit 1
    fi

    local url="$1"
    local out="$2"

    if [[ -z "$url" ]]; then
        echo "No download URL is available for ${PLATFORM}."
        exit 1
    fi

    if [[ -f "$out" ]]; then
        echo "File $out exists, skip download."
        return
    fi

    local download_failed=false
    if command -v curl >/dev/null 2>&1; then
        if ! curl -fL "$url" -o "$out"; then
            download_failed=true
        fi
    elif command -v wget >/dev/null 2>&1; then
        if ! wget -c "$url" -O "$out"; then
            download_failed=true
        fi
    else
        echo "Cannot find a download tool. Please install curl or wget."
        exit 1
    fi

    if $download_failed; then
        echo "Failed to download $url"
        rm -f "$out"
        exit 1
    fi
}

check_and_install_brew() {
    if command -v brew >/dev/null 2>&1; then
        echo "Homebrew is already installed."
        return
    fi

    echo "Homebrew not found. Installing Homebrew..."
    require_cmd curl curl
    /bin/bash -c "$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)"
    echo "Homebrew installation completed."
}

install_llvm_with_brew() {
    check_and_install_brew

    echo "Installing LLVM ${MajorLLVMVer} via Homebrew for ${PLATFORM}."
    brew install "llvm@${MajorLLVMVer}"

    mkdir -p "$SVFHOME/$LLVMHome"
    ln -s "$(brew --prefix llvm@${MajorLLVMVer})"/* "$SVFHOME/$LLVMHome"

    echo "LLVM installation completed."
}

download_llvm_prebuilt() {
    echo "Downloading LLVM ${LLVMVer} for ${PLATFORM}."

    # Detect archive format from the URL so the correct filename and
    # decompression tool are used (.tar.gz for RTTI builds, .tar.xz otherwise).
    local llvm_archive
    if [[ "$urlLLVM" == *.tar.gz ]]; then
        llvm_archive="llvm.tar.gz"
    else
        llvm_archive="llvm.tar.xz"
        require_cmd xz xz-utils
    fi

    generic_download_file "$urlLLVM" "$llvm_archive"

    echo "Unpacking LLVM package..."
    mkdir -p "./$LLVMHome"
    tar -xf "$llvm_archive" -C "./$LLVMHome" --strip-components 1
    rm "$llvm_archive"

    # For Windows MSVC LLVM SDK, strip hardcoded diaguids.lib path from LLVMExports.cmake
    if [[ "$PLATFORM" == windows-* ]]; then
        local exports_file="./$LLVMHome/lib/cmake/llvm/LLVMExports.cmake"
        if [[ -f "$exports_file" ]]; then
            sed -i 's|[a-zA-Z]:/[^";]*DIA SDK/lib/amd64/diaguids\.lib;||g' "$exports_file" || true
        fi
    fi

    # For Windows MinGW LLVM SDK, ensure libzstd.a is available for Ninja/CMake targets
    if [[ "$PLATFORM" == "windows-mingw" ]]; then
        if [[ -f "/clang64/lib/libzstd.a" ]]; then
            cp "/clang64/lib/libzstd.a" "./$LLVMHome/lib/" || true
        elif [[ -f "/mingw64/lib/libzstd.a" ]]; then
            cp "/mingw64/lib/libzstd.a" "./$LLVMHome/lib/" || true
        else
            touch "./$LLVMHome/lib/libzstd.a" 2>/dev/null || true
        fi
    fi
}

ensure_llvm() {
    if [[ -n "${LLVM_DIR:-}" && -d "$LLVM_DIR" ]]; then
        echo "Using existing LLVM_DIR=$LLVM_DIR"
        return
    fi

    # In MinGW / MSYS2, use native MinGW LLVM installation matching MajorLLVMVer
    if [[ "$PLATFORM" == "windows-mingw" ]]; then
        if [[ -d "/clang64/opt/llvm-${MajorLLVMVer}" ]]; then
            export LLVM_DIR="/clang64/opt/llvm-${MajorLLVMVer}"
            export PATH="/clang64/opt/llvm-${MajorLLVMVer}/bin:$PATH"
            echo "Using MinGW system LLVM_DIR=$LLVM_DIR"
            return
        elif [[ -d "/mingw64/opt/llvm-${MajorLLVMVer}" ]]; then
            export LLVM_DIR="/mingw64/opt/llvm-${MajorLLVMVer}"
            export PATH="/mingw64/opt/llvm-${MajorLLVMVer}/bin:$PATH"
            echo "Using MinGW system LLVM_DIR=$LLVM_DIR"
            return
        elif command -v "llvm-config-${MajorLLVMVer}" >/dev/null 2>&1; then
            LLVM_DIR="$("llvm-config-${MajorLLVMVer}" --prefix)"
            export LLVM_DIR
            echo "Using MinGW system LLVM_DIR=$LLVM_DIR"
            return
        fi

        # If LLVM is not yet installed in MSYS2, install pinned packages for MajorLLVMVer
        if command -v pacman >/dev/null 2>&1; then
            echo "Installing LLVM ${MajorLLVMVer} packages for MinGW in MSYS2..."
            local msys_mirror="https://mirror.msys2.org/mingw/clang64"
            local pkg_suffix="${MSYS2_PKG_SUFFIX}"
            pacman -U --noconfirm --needed \
                "${msys_mirror}/mingw-w64-clang-x86_64-libc%2B%2B-${MajorLLVMVer}.${MinorLLVMVer}.${MSYS2_LLVM_PATCH}-1-any.pkg.tar.zst" \
                "${msys_mirror}/mingw-w64-clang-x86_64-libunwind-${MajorLLVMVer}.${MinorLLVMVer}.${MSYS2_LLVM_PATCH}-1-any.pkg.tar.zst" \
                "${msys_mirror}/mingw-w64-clang-x86_64-llvm-libs-${pkg_suffix}.pkg.tar.zst" \
                "${msys_mirror}/mingw-w64-clang-x86_64-llvm-tools-${pkg_suffix}.pkg.tar.zst" \
                "${msys_mirror}/mingw-w64-clang-x86_64-llvm-${pkg_suffix}.pkg.tar.zst" \
                "${msys_mirror}/mingw-w64-clang-x86_64-clang-libs-${pkg_suffix}.pkg.tar.zst" \
                "${msys_mirror}/mingw-w64-clang-x86_64-compiler-rt-${pkg_suffix}.pkg.tar.zst" \
                "${msys_mirror}/mingw-w64-clang-x86_64-clang-${pkg_suffix}.pkg.tar.zst" \
                "${msys_mirror}/mingw-w64-clang-x86_64-lld-${pkg_suffix}.pkg.tar.zst"

            if command -v llvm-config >/dev/null 2>&1; then
                LLVM_DIR="$(llvm-config --prefix)"
                export LLVM_DIR
                echo "Using MinGW system LLVM_DIR=$LLVM_DIR"
                return
            elif [[ -d "/clang64/include/llvm" ]]; then
                export LLVM_DIR="/clang64"
                echo "Using MinGW system LLVM_DIR=$LLVM_DIR"
                return
            elif [[ -d "/mingw64/include/llvm" ]]; then
                export LLVM_DIR="/mingw64"
                echo "Using MinGW system LLVM_DIR=$LLVM_DIR"
                return
            fi
        fi
    fi

    if [[ ! -d "$LLVMHome" ]]; then
        case "$PLATFORM" in
            macos-*)
                install_llvm_with_brew
                ;;
            ubuntu-*|windows-*)
                download_llvm_prebuilt
                ;;
            *)
                echo "Unsupported LLVM installation scenario for ${PLATFORM}."
                exit 1
                ;;
        esac
    fi

    export LLVM_DIR="$SVFHOME/$LLVMHome"
}

find_z3_root() {
    local search_dir="$1"
    local candidate=""

    while IFS= read -r -d '' candidate; do
        if [[ -d "$candidate/include" && (-d "$candidate/bin" || -d "$candidate/lib") ]]; then
            echo "$candidate"
            return 0
        fi
    done < <(find "$search_dir" -type d -print0)

    return 1
}

extract_zip() {
    local archive="$1"
    local dest="$2"

    if command -v unzip >/dev/null 2>&1; then
        unzip -q "$archive" -d "$dest"
    else
        require_cmd cmake cmake

        local archive_path
        archive_path="$(cd -- "$(dirname -- "$archive")" && pwd)/$(basename -- "$archive")"
        (cd -- "$dest" && cmake -E tar xf "$archive_path")
    fi
}

unpack_z3_package() {
    if [[ $# -ne 1 ]]; then
        echo "$0: bad args to unpack_z3_package!"
        exit 1
    fi

    local archive="$1"
    local unpack_dir="z3-unpack"
    local nested_zip=""
    local nested_dir=""
    local z3_dir=""

    rm -rf "$unpack_dir" "$Z3Home"
    mkdir "$unpack_dir"
    extract_zip "$archive" "$unpack_dir"

    # The manylinux wheel stores its executable and shared libraries separately.
    local wheel_bin="$unpack_dir/z3_solver-${Z3Ver}.0.data/data/bin/z3"
    if [[ -f "$wheel_bin" ]]; then
        mkdir "$unpack_dir/z3/bin"
        mv "$wheel_bin" "$unpack_dir/z3/lib"/libz3.so* "$unpack_dir/z3/bin/"
    fi

    # Some prebuilt packages may contain another z3-*.zip. Unpack any nested package once.
    while IFS= read -r -d '' nested_zip; do
        nested_dir="$unpack_dir/nested-$(basename "$nested_zip" .zip)"
        mkdir -p "$nested_dir"
        extract_zip "$nested_zip" "$nested_dir"
    done < <(find "$unpack_dir" -type f -name 'z3-*.zip' -print0)

    if ! z3_dir=$(find_z3_root "$unpack_dir"); then
        rm -rf "$unpack_dir"
        echo "Z3 package did not contain a directory with the expected bin/ and include/ layout."
        exit 1
    fi

    if [[ "$z3_dir" == "$unpack_dir" ]]; then
        mv "$unpack_dir" "$Z3Home"
    else
        mv "$z3_dir" "$Z3Home"
        rm -rf "$unpack_dir"
    fi
}

ensure_z3() {
    if [[ -n "${Z3_DIR:-}" && -d "$Z3_DIR" ]]; then
        echo "Using existing Z3_DIR=$Z3_DIR"
        return
    fi

    # In MinGW / MSYS2, check if system Z3 is installed
    if [[ "$PLATFORM" == "windows-mingw" ]]; then
        if [[ -f "/clang64/include/z3.h" || -d "/clang64/include/z3" ]]; then
            export Z3_DIR="/clang64"
            echo "Using MinGW system Z3_DIR=$Z3_DIR"
            return
        elif [[ -f "/mingw64/include/z3.h" || -d "/mingw64/include/z3" ]]; then
            export Z3_DIR="/mingw64"
            echo "Using MinGW system Z3_DIR=$Z3_DIR"
            return
        fi
    fi

    if [[ ! -d "$Z3Home" ]]; then
        if [[ -z "$urlZ3" ]]; then
            echo "No prebuilt Z3 package is available for ${PLATFORM}."
            echo "Set Z3_DIR to a compatible z3.obj directory before running build.sh."
            exit 1
        fi

        echo "Downloading Z3 ${Z3Ver} for ${PLATFORM}."
        generic_download_file "$urlZ3" z3.zip
        echo "Unpacking Z3 package..."
        unpack_z3_package z3.zip
        rm z3.zip
    fi

    export Z3_DIR="$SVFHOME/$Z3Home"

    # Only rewrite the prebuilt Z3 that build.sh owns, not a user-provided Z3_DIR.
    # This fixes macOS dylib lookup while keeping external Z3_DIR installations untouched.
    if [[ "$sysOS" == "Darwin" ]]; then
        local z3_dylib="$Z3_DIR/bin/libz3.dylib"
        if [[ -f "$z3_dylib" ]]; then
            install_name_tool -id "@rpath/libz3.dylib" "$z3_dylib"
        fi
    fi
}

ensure_gmp_mpfr() {
    export GMP_DIR MPFR_DIR
    if [[ -d "${GMP_DIR:-}" && -d "${MPFR_DIR:-}" ]]; then
        return
    fi

    local prefix
    case "$PLATFORM" in
        ubuntu-*)
            local native_arch sudo_cmd=()
            native_arch=$(dpkg --print-architecture)
            local packages=("libgmp-dev:$native_arch" "libmpfr-dev:$native_arch")
            # Skip apt and sudo when both development packages are installed.
            if [[ $(dpkg-query -W -f='${db:Status-Status}\n' "${packages[@]}" 2>/dev/null) == $'installed\ninstalled' ]]; then
                return
            fi
            if (( EUID != 0 )); then sudo_cmd=(sudo); fi
            "${sudo_cmd[@]}" apt-get update
            "${sudo_cmd[@]}" apt-get install -y "${packages[@]}"
            return
            ;;
        macos-*)
            local PATH="$PATH:/opt/homebrew/bin:/usr/local/bin"
            if ! brew list --versions gmp mpfr >/dev/null 2>&1; then
                check_and_install_brew
                brew install gmp mpfr
            fi
            prefix=$(brew --prefix)
            GMP_DIR="${GMP_DIR:-$prefix/opt/gmp}"
            MPFR_DIR="${MPFR_DIR:-$prefix/opt/mpfr}"
            return
            ;;
        windows-mingw)
            local pkg="${MINGW_PACKAGE_PREFIX:-mingw-w64-clang-x86_64}"
            pacman -S --needed --noconfirm "$pkg-gmp" "$pkg-mpfr"
            prefix=$(cygpath -m "${MINGW_PREFIX:-/clang64}")
            ;;
        windows-msvc)
            # Visual Studio also sets VCPKG_ROOT for its manifest-only copy.
            local install_root vcpkg=vcpkg.exe root="${VCPKG_DIR:-${VCPKG_INSTALLATION_ROOT:-${VCPKG_ROOT:-}}}"
            if [[ -n "$root" ]]; then vcpkg="$(cygpath -u "$root")/vcpkg.exe"; fi
            install_root=$(cygpath -m "$SVFHOME/.deps/vcpkg")
            local triplet=x64-windows-static-release
            MSYS2_ARG_CONV_EXCL='*' "$vcpkg" install --classic "--x-install-root=$install_root" \
                "--triplet=$triplet" "--host-triplet=$triplet" gmp mpfr
            prefix="$install_root/$triplet"
            ;;
    esac
    GMP_DIR="${GMP_DIR:-$prefix}"
    MPFR_DIR="${MPFR_DIR:-$prefix}"
}

configure_runtime_env() {
    export PATH="$LLVM_DIR/bin:$Z3_DIR/bin:$PATH"
    local llvm_lib_dirs="$LLVM_DIR/lib"
    if [[ -d "$LLVM_DIR/lib/x86_64-unknown-linux-gnu" ]]; then
        llvm_lib_dirs="$LLVM_DIR/lib/x86_64-unknown-linux-gnu:$llvm_lib_dirs"
    elif [[ -d "$LLVM_DIR/lib/aarch64-unknown-linux-gnu" ]]; then
        llvm_lib_dirs="$LLVM_DIR/lib/aarch64-unknown-linux-gnu:$llvm_lib_dirs"
    fi
    export LD_LIBRARY_PATH="$llvm_lib_dirs:$Z3_DIR/bin:${LD_LIBRARY_PATH:-}"
    export DYLD_LIBRARY_PATH="$LLVM_DIR/lib:$Z3_DIR/bin:${DYLD_LIBRARY_PATH:-}"

    echo "LLVM_DIR=$LLVM_DIR"
    echo "Z3_DIR=$Z3_DIR"
}

build_svf() {
    local build_dir="./${BUILD_TYPE}-build"
    local cmake_rpath_args=()
    local cmake_generator_args=()

    if [[ "$sysOS" == "Darwin" ]]; then
        cmake_rpath_args=(
            -DCMAKE_MACOSX_RPATH=ON
            "-DCMAKE_BUILD_RPATH=@loader_path/../lib;@loader_path/../../${Z3Home}/bin"
            "-DCMAKE_INSTALL_RPATH=@loader_path/../lib;@loader_path/../../../${Z3Home}/bin"
        )
    fi

    if [[ "$PLATFORM" == "windows-msvc" ]]; then
        cmake_generator_args=(
            -G "Ninja"
            -DCMAKE_C_COMPILER=cl
            -DCMAKE_CXX_COMPILER=cl
            # Match the static release runtime in the prebuilt LLVM and vcpkg libraries.
            "-DCMAKE_MSVC_RUNTIME_LIBRARY=${CMAKE_MSVC_RUNTIME_LIBRARY:-MultiThreaded}"
            -DSVF_WARN_AS_ERROR=OFF
            -DSVF_EXPORT_DYNAMIC=OFF
            -DSVF_Z3=ON
        )
    elif [[ "$PLATFORM" == "windows-mingw" ]]; then
        local c_comp="${CC:-clang}"
        local cxx_comp="${CXX:-clang++}"
        if [[ -x "$LLVM_DIR/bin/clang.exe" || -x "$LLVM_DIR/bin/clang" ]]; then
            c_comp="$LLVM_DIR/bin/clang"
            cxx_comp="$LLVM_DIR/bin/clang++"
        elif command -v "clang-${MajorLLVMVer}" >/dev/null 2>&1; then
            c_comp="clang-${MajorLLVMVer}"
            cxx_comp="clang++-${MajorLLVMVer}"
        fi
        cmake_generator_args=(
            -G "Ninja"
            -DCMAKE_C_COMPILER="$c_comp"
            -DCMAKE_CXX_COMPILER="$cxx_comp"
            -DSVF_WARN_AS_ERROR=OFF
            -DSVF_EXPORT_DYNAMIC=OFF
            -DSVF_Z3=ON
        )
    elif [[ "$PLATFORM" == ubuntu-* ]]; then
        if [[ "$RTTI" == "OFF" ]]; then
            local c_comp="${CC:-}"
            local cxx_comp="${CXX:-}"
            if [[ -z "$c_comp" && -x "$LLVM_DIR/bin/clang" && -x "$LLVM_DIR/bin/clang++" ]]; then
                if "$LLVM_DIR/bin/clang" --version >/dev/null 2>&1; then
                    c_comp="$LLVM_DIR/bin/clang"
                    cxx_comp="$LLVM_DIR/bin/clang++"
                fi
            fi
            if [[ -n "$c_comp" && -n "$cxx_comp" ]]; then
                cmake_generator_args+=(
                    -DCMAKE_C_COMPILER="$c_comp"
                    -DCMAKE_CXX_COMPILER="$cxx_comp"
                )
            fi
            local extra_link_flags=""
            if [[ -x "$LLVM_DIR/bin/ld.lld" ]]; then
                if ! "$LLVM_DIR/bin/ld.lld" --version >/dev/null 2>&1; then
                    for lxml in /usr/lib/*/libxml2.so* /usr/lib/libxml2.so*; do
                        if [[ -f "$lxml" ]]; then
                            local lxml_dir
                            lxml_dir=$(dirname "$lxml")
                            if [[ ! -f "$lxml_dir/libxml2.so.2" && -w "$lxml_dir" ]]; then
                                ln -sf "$lxml" "$lxml_dir/libxml2.so.2" 2>/dev/null || true
                            fi
                            break
                        fi
                    done
                fi
                if "$LLVM_DIR/bin/ld.lld" --version >/dev/null 2>&1; then
                    extra_link_flags="${extra_link_flags:+$extra_link_flags }-fuse-ld=lld"
                    cmake_generator_args+=(-DSVF_USE_LLD=ON)
                fi
            fi
            local target_lib_dir=""
            if [[ -d "$LLVM_DIR/lib/x86_64-unknown-linux-gnu" ]]; then
                target_lib_dir="$LLVM_DIR/lib/x86_64-unknown-linux-gnu"
            elif [[ -d "$LLVM_DIR/lib/aarch64-unknown-linux-gnu" ]]; then
                target_lib_dir="$LLVM_DIR/lib/aarch64-unknown-linux-gnu"
            fi
            if [[ -n "$target_lib_dir" ]]; then
                extra_link_flags="${extra_link_flags} -L$target_lib_dir -Wl,-rpath,$target_lib_dir"
            fi
            if [[ -n "$extra_link_flags" ]]; then
                cmake_generator_args+=(
                    "-DCMAKE_SHARED_LINKER_FLAGS=${extra_link_flags}"
                    "-DCMAKE_EXE_LINKER_FLAGS=${extra_link_flags}"
                )
            fi
        fi
    fi

    rm -rf "$build_dir"
    mkdir "$build_dir"

    cmake -D CMAKE_BUILD_TYPE:STRING="$BUILD_TYPE"  \
        -DSVF_ENABLE_ASSERTIONS:BOOL="$ENABLE_ASSERTIONS" \
        -DSVF_ENABLE_RTTI:BOOL="ON" \
        ${SVF_SANITIZER:+-DSVF_SANITIZE="$SVF_SANITIZER"} \
        ${SVF_COVERAGE:+-DSVF_COVERAGE=ON}           \
        ${SVF_DEBUG_INFO:+-DSVF_DEBUG_INFO=ON}       \
        -DBUILD_SHARED_LIBS="$BUILD_DYN_LIB"         \
        "${cmake_generator_args[@]}"                \
        "${cmake_rpath_args[@]}"                    \
        -S "$SVFHOME" -B "$build_dir"

    cmake --build "$build_dir" -j "$jobs"
}

main() {
    detect_platform
    parse_args "$@"
    normalise_options
    select_dependency_urls
    print_config

    cd "$SVFHOME"

    ensure_llvm
    ensure_z3
    ensure_gmp_mpfr
    configure_runtime_env
    build_svf

    # Set up SVF environment variables.
    if [[ -f "$SVFHOME/setup.sh" ]]; then
        # shellcheck disable=SC1091
        source "$SVFHOME/setup.sh" "$BUILD_TYPE"
    fi
}

main "$@"
