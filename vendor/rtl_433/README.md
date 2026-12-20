# rtl_433 (vendored, unmodified)

Device decoders, pulse detectors and slicers from rtl_433
(https://github.com/merbanan/rtl_433), GPL-2.0-or-later, see COPYING and AUTHORS.

Upstream commit: 6c8f0bea70c53a4ca8e2b205b866b095d1057cd1 (2026-12-19).

Only the files RTL Radio links are copied: `include/`, `src/devices/` and the core
files the decoders need. Nothing here is changed; the glue that feeds the radio's
ISM channel into these decoders is `radio/Core/ism433.c`.

To update: copy the same files from a newer rtl_433 checkout and rebuild.
