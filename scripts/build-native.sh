#!/usr/bin/env bash
# Builds the QuickJS host for the given runtime identifiers, or for all six, into artifacts/native/<rid>/.
# Usage: scripts/build-native.sh [rid...]
#
# Zig cross-compiles every runtime from one Linux machine, x64 or arm64. The output depends only on the sources and on
# the Zig version below, not on the machine or the checkout's path.
set -euo pipefail

zig_version=0.17.1
declare -A zig_sha256=(
    [x86_64]=3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a
    [aarch64]=a1546d5646eb184437918d6635ca6b762a0e889eac09cef720ee7a1ed3fe7795
)
all_rids=(linux-x64 linux-arm64 osx-x64 osx-arm64 win-x64 win-arm64)

repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
rids=("$@")
[[ ${#rids[@]} -eq 0 ]] && rids=("${all_rids[@]}")

machine=$(uname -m)
if [[ $(uname -s) != Linux || -z ${zig_sha256[$machine]:-} ]]; then
    echo "Build on Linux x64 or arm64." >&2
    exit 1
fi
if [[ ! -f $repo/native/quickjs/quickjs.c ]]; then
    echo "QuickJS is missing: run 'git submodule update --init'." >&2
    exit 1
fi

# Zig, downloaded once and checked against its hash.
tools=$repo/artifacts/tools
zig_name=zig-$machine-linux-$zig_version
zig=$tools/$zig_name/zig
if [[ ! -x $zig ]]; then
    mkdir -p "$tools"
    curl --fail --location --silent --show-error -o "$tools/$zig_name.tar.xz.part" \
        "https://ziglang.org/download/$zig_version/$zig_name.tar.xz"
    echo "${zig_sha256[$machine]}  $tools/$zig_name.tar.xz.part" | sha256sum --check --status \
        || { echo "The Zig download does not match its hash." >&2; exit 1; }
    tar -xf "$tools/$zig_name.tar.xz.part" -C "$tools"
    rm "$tools/$zig_name.tar.xz.part"
fi
export ZIG_GLOBAL_CACHE_DIR=$tools/zig-cache
export ZIG_LOCAL_CACHE_DIR=$tools/zig-cache

# Relative source paths, so that the checkout's path is in no output.
cd "$repo"
sources=(native/host/darp-quickjs.c native/quickjs/{quickjs,dtoa,libregexp,libunicode}.c)
flags=(-std=gnu11 -O2 -DNDEBUG -D_GNU_SOURCE -fno-sanitize=all -s -Inative/quickjs)

for rid in "${rids[@]}"; do
    output=artifacts/native/$rid/darp-quickjs
    case $rid in
        # Linked statically against musl, as QuickJS-ng's own builds are: it runs on any Linux, whatever its libc.
        linux-x64) target=(-target x86_64-linux-musl -static) ;;
        linux-arm64) target=(-target aarch64-linux-musl -static) ;;
        osx-x64) target=(-target x86_64-macos.11.0) ;;
        osx-arm64) target=(-target aarch64-macos.11.0) ;;
        # An 8 MiB stack for the main thread, as on Linux and macOS: the host lets JavaScript use 4 MiB of it.
        win-x64|win-arm64)
            arch=x86_64; [[ $rid == win-arm64 ]] && arch=aarch64
            target=(-target $arch-windows-gnu -municode -DWIN32_LEAN_AND_MEAN
                -Wl,--stack,8388608)
            output+=.exe
            ;;
        *) echo "Unknown runtime identifier: $rid" >&2; exit 1 ;;
    esac
    mkdir -p "$(dirname "$output")"
    "$zig" cc "${flags[@]}" "${target[@]}" "${sources[@]}" -o "$output.tmp"
    mv "$output.tmp" "$output"
    echo "$output  $(sha256sum "$output" | cut -c1-16)"
done
