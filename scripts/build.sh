#!/usr/bin/env bash
# Build the VPK inside the vitasdk Docker image.
#
#   ./scripts/build.sh              incremental build
#   ./scripts/build.sh clean        wipe build/ first
#   ./scripts/build.sh verbose      compile in per-frame LOGV() output
#   ./scripts/build.sh release      release without loader logs
#
# Outputs Supercow.vpk, eboot.bin and the unstripped ELF in BUILD_DIR.
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/env.sh"

CMAKE_EXTRA=(-DSF_RELEASE=OFF -DSF_VERBOSE_LOG=OFF -DSF_LOG_UDP=OFF)
case " $* " in
  *" release "*)
    export BUILD_DIR="$REPO_ROOT/build-release"
    CMAKE_EXTRA+=(-DSF_RELEASE=ON) ;;
esac
for arg in "$@"; do
  case "$arg" in
    release) ;;
    clean)   rm -rf "$BUILD_DIR" ;;
    verbose) CMAKE_EXTRA+=(-DSF_VERBOSE_LOG=ON) ;;
    *)       CMAKE_EXTRA+=("$arg") ;;
  esac
done

if ! docker image inspect "$DOCKER_IMAGE" >/dev/null 2>&1; then
  echo ">> building docker image $DOCKER_IMAGE (first run only)"
  docker build -t "$DOCKER_IMAGE" "$REPO_ROOT/docker"
fi

# A truecolour sce_sys PNG makes the VPK fail to install with 0x8010113D,
# and the failure only shows up on the Vita -- catch it here instead.
(cd "$REPO_ROOT" && python3 scripts/check_sce_sys.py)

mkdir -p "$BUILD_DIR"

docker run --rm \
  -u "$(id -u):$(id -g)" \
  -e HOME=/tmp \
  -v "$REPO_ROOT:/src" \
  -w /src \
  "$DOCKER_IMAGE" \
  bash -c "
    set -e
    bash scripts/prepare_fluxgl.sh
    cmake -S /src -B /src/$(basename "$BUILD_DIR") \
      -DCMAKE_TOOLCHAIN_FILE=\$VITASDK/share/vita.toolchain.cmake \
      -DSC_FLUXGL_DIR=/src/build-flux-deps/FluxGL \
      -DCMAKE_BUILD_TYPE=Release \
      -DSF_LOG_HOST=$PC_IP \
      -DSF_LOG_PORT=$LOG_PORT \
      ${CMAKE_EXTRA[*]:-}
    cmake --build /src/$(basename "$BUILD_DIR") -j\$(nproc)
  "

echo
echo "=========================================================="
echo " build ok"
ls -la "$BUILD_DIR"/*.vpk "$BUILD_DIR"/eboot.bin 2>/dev/null | sed 's/^/  /'
echo "=========================================================="
echo
# A local helper, not part of the repo.
if [ -x "$REPO_ROOT/scripts/deploy.sh" ]; then "$REPO_ROOT/scripts/deploy.sh"; fi
