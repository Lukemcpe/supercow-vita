#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
export VITASDK="${VITASDK:-/usr/local/vitasdk}"
export PATH="$VITASDK/bin:$PATH"
out="${SC_OUT:-$PWD/build-out}"
if [[ -z ${SC_OUT:-} && -n ${USER:-} && -d "/mnt/c/Users/$USER/Downloads" ]]; then
    out="/mnt/c/Users/$USER/Downloads/supercow_vita_out"
fi
bash scripts/prepare_fluxgl.sh
mkdir -p "$out"
for mode in release debug; do
    dir="build-flux-$mode"
    release=ON
    name=Supercow.vpk
    if [[ $mode == debug ]]; then
        release=OFF
        name=Supercow_debug.vpk
    fi
    cmake -S . -B "$dir" -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" \
        -DSF_RELEASE="$release" -DSF_VERBOSE_LOG=OFF -DSF_LOG_UDP="${SF_LOG_UDP:-OFF}" \
        -DSC_FLUXGL_DIR="$PWD/build-flux-deps/FluxGL"
    cmake --build "$dir" -j4
    cp "$dir/Supercow.vpk" "$out/$name"
    ls -lh "$out/$name"
done
