#!/usr/bin/env bash
# Build once per invocation for both configurations, without changing VitaSDK.
set -euo pipefail
cd "$(dirname "$0")/.."
src="$PWD/build-flux-deps/FluxGL"
ref=61c04eb3394a8e4eaf380edb7c9231892269553b
if [[ ! -d "$src/.git" ]]; then
    git clone --depth 1 --branch v1.1.0 https://github.com/rivalzigzack/FluxGL.git "$src"
fi
if [[ "$(git -C "$src" rev-parse HEAD)" != "$ref" ]]; then
    echo "Unexpected FluxGL revision in $src (expected $ref)" >&2
    exit 1
fi
make -C "$src" -B -j4 LEGACY_SHARK=1
test -s "$src/libvitaGL.a"
