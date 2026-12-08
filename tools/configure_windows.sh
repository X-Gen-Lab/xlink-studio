#!/usr/bin/env bash
# Run in the UCRT64 shell after tools/bootstrap.py has installed the SDK.
set -euo pipefail
repo=$(cd "$(dirname "$0")/.." && pwd)
cd "$repo"
sdk=${1:-build-sdk/install}
build=${2:-build}
mkdir -p "$build/openssl3"
lock="$repo/dependencies/msys2-openssl3.sha256"
read -r digest package < "$lock"
(
  cd "$build/openssl3"
  if ! sha256sum --check --status "$lock"; then
    curl --fail --location --retry 3 --output "$package" "https://repo.msys2.org/mingw/ucrt64/$package"
  fi
  sha256sum --check "$lock"
  bsdtar -xf "$package" ucrt64/include/openssl ucrt64/lib/libcrypto.a ucrt64/share/licenses/openssl
)
crypto=$(cygpath -am "$build/openssl3/ucrt64")
cmake -S . -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  "-DSTUDIO_SDK_SOURCE=$(cygpath -am "$sdk/../src")" \
  "-DCMAKE_PREFIX_PATH=$(cygpath -am "$sdk")" -DOPENSSL_USE_STATIC_LIBS=ON \
  "-DOPENSSL_ROOT_DIR=$crypto" "-DOPENSSL_INCLUDE_DIR=$crypto/include" \
  "-DLIB_EAY:FILEPATH=$crypto/lib/libcrypto.a"
