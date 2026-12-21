pffft (float, single-precision part only), vendored from https://github.com/marton78/pffft
commit aa16fd3db58de4ba5dae8b0438440bb9da46b6fa. See LICENSE.txt (BSD-style FFTPACK licence).
Local change (bidoo, 2026-12-01, F-087): pffft_new_setup returns null when an allocation fails (it wrote through
the null pointer), and its allocations go through PFFFT_MALLOC / PFFFT_FREE (malloc / free unless a test defines them).
