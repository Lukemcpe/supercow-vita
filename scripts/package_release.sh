#!/usr/bin/env bash
# Package the Docker release build. Keep the unstripped ELF outside the download.
set -euo pipefail
. "$(dirname "${BASH_SOURCE[0]}")/env.sh"

version="${1:-1.0.4}"
if [[ ! "$version" =~ ^v?[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    echo "Usage: $0 [1.0.4]" >&2
    exit 2
fi
out="$REPO_ROOT/release/$version"
build="$REPO_ROOT/build-release"
"$REPO_ROOT/scripts/build.sh" release clean
mkdir -p "$out" "$out-symbols"
cp "$build/Supercow.vpk" "$out/"
cp "$build/shadowfight2" "$out-symbols/"
cp "$REPO_ROOT/CHANGELOG.md" "$out/"
cat > "$out/INSTALL.txt" <<TXT
Supercow for PS Vita ${version#v}

1. Check that kubridge.skprx is loaded and libshacccg.suprx is installed.
2. Install Supercow.vpk with VitaShell.
3. On a fresh install, copy your own SupercowAndroidPaid.s3e and uploads.dz
   from the Android Paid edition to ux0:data/supercow/. Optional music
   goes in ux0:data/supercow/music/.
4. Start Supercow from LiveArea. Existing saves and config files can stay.

https://github.com/Lukemcpe/supercow-vita
TXT
cd "$out"
zip="Supercow-Vita-$version.zip"
python3 -I - "$zip" <<'PY'
import sys
import zipfile
with zipfile.ZipFile(sys.argv[1], 'w', zipfile.ZIP_DEFLATED) as archive:
    for name in ('Supercow.vpk', 'INSTALL.txt', 'CHANGELOG.md'):
        archive.write(name)
PY
sha256sum Supercow.vpk "$zip" > SHA256SUMS.txt
cat SHA256SUMS.txt
