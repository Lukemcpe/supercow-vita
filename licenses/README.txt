Libraries in this port's eboot.bin

Supercow Vita loader
    https://github.com/Lukemcpe/supercow-vita
Based on the MIT-licensed Shadow Fight 2 Vita loader (see LICENSE)
    https://github.com/franciscoclou/shadowfight2-vita

FluxGL 1.1.0, LGPL-3.0-or-later (FluxGL/COPYING.LESSER and FluxGL/COPYING)
    https://github.com/rivalzigzack/FluxGL
    commit 61c04eb3394a8e4eaf380edb7c9231892269553b
    Based on vitaGL by Rinnegatamante and contributors
    https://github.com/Rinnegatamante/vitaGL
    See FluxGL/CREDITS.md for upstream components and their notices.

vitaShaRK, LGPL-3.0 (LGPL-3.0.txt, which builds on GPL-3.0.txt)
    https://github.com/Rinnegatamante/vitaShaRK
    commit df24065e65098b2d1ac533760109ad4367573f28

SceShaccCgExt 1.0.1, LGPL-2.1 (LGPL-2.1.txt)
    https://github.com/bythos14/SceShaccCgExt

math-neon, MIT (math-neon.txt)
    https://github.com/Rinnegatamante/math-neon

zlib 1.3.2, zlib licence
    Copyright (C) 1995-2026 Jean-loup Gailly and Mark Adler
    https://zlib.net/

minimp3, CC0-1.0
    https://github.com/lieff/minimp3

To rebuild with modified FluxGL sources, edit build-flux-deps/FluxGL
after the first build and run bash scripts/build_both.sh again.
For an alternate build tree pass -DSC_FLUXGL_DIR=/path/to/FluxGL to
CMake after building that library with make -B LEGACY_SHARK=1.
