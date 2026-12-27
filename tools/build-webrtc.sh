#!/bin/bash
# Static media-only WebRTC dependencies for the AArch64 musl build.
set -euo pipefail
: "${1:?Usage: CC=...-gcc tools/build-webrtc.sh PREFIX}"
cc=$(command -v "${CC:-aarch64-openipc-linux-musl-gcc}")
[[ "$cc" == *gcc && $("$cc" -dumpmachine) == aarch64* ]]
prefix=$(realpath -m "$1")
mkdir -p "$prefix"
work=$(mktemp -d "$prefix/build.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
cd "$work"
checkout() {
    git clone --quiet --depth 1 -b "$2" "https://github.com/$1.git" "$3"
    test "$(git -C "$3" rev-parse HEAD)" = "$4"
}
checkout Mbed-TLS/mbedtls mbedtls-3.6.8 tls 82e69999f91126589a28b70dd75b69fbcabe2711
git -C tls submodule update --init --depth 1 framework
checkout paullouisageneau/libdatachannel v0.25.0 rtc af4d275e6a61ba3da7ed83dec8d2edb63f51a2bc
git -C rtc submodule update --init --depth 1 deps/{libjuice,libsrtp,usrsctp,plog}
for feature in MBEDTLS_SSL_DTLS_SRTP MBEDTLS_THREADING_C MBEDTLS_THREADING_PTHREAD; do
    python3 tls/scripts/config.py -f tls/include/mbedtls/mbedtls_config.h set "$feature"
done
build() {
    local project=$1
    shift
    cmake -S "$project" -B "$project-build" -G Ninja \
        -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
        -DCMAKE_C_COMPILER="$cc" -DCMAKE_CXX_COMPILER="${cc%gcc}g++" \
        -DCMAKE_INSTALL_PREFIX="$prefix" -DCMAKE_PREFIX_PATH="$prefix" \
        -DCMAKE_INSTALL_LIBDIR=lib -DCMAKE_BUILD_TYPE=MinSizeRel \
        -DCMAKE_C_FLAGS="-ffunction-sections -fdata-sections" \
        -DCMAKE_CXX_FLAGS="-ffunction-sections -fdata-sections" \
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5 -DBUILD_SHARED_LIBS=OFF "$@"
    cmake --build "$project-build" --target install --parallel "${JOBS:-6}"
}
build tls -DENABLE_TESTING=OFF -DENABLE_PROGRAMS=OFF
build rtc -DUSE_MBEDTLS=ON -DNO_WEBSOCKET=ON -DNO_EXAMPLES=ON -DNO_TESTS=ON
