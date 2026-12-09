#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
cd "$root"
work=$(mktemp -d "${TMPDIR:-/tmp}/folio-page-turn.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM
cc=${CC:-cc}
panel=components/e0470_epaper_waveform

# The waveform sources only need the public types on the host.
printf '#include "epd_waveform.h"\n' > "$work/epdiy.h"
cp "$work/epdiy.h" "$work/epd_internals.h"
cat > "$work/export.c" <<'C'
#include <assert.h>
#include <stdio.h>
#include "e0470_epaper_waveform.h"

int main(int argc, char** argv) {
    assert(argc == 2);
    e0470_waveform_init();
    const int mode_gl16 = 0x5;
    const EpdWaveformPhases* gl = e0470_waveform_phases(&E0470_WAVEFORM,mode_gl16);
    assert(gl && gl->phases == E0470_GL16_FRAMES);
    FILE* file = fopen(argv[1], "wb");
    assert(file && fwrite(gl->luts, 64, gl->phases, file) == (size_t)gl->phases);
    return fclose(file) != 0;
}
C
"$cc" -std=c11 -I"$panel/include" -Icomponents/epdiy/include -I"$work" -I"$panel/waveforms" \
    "$panel/e0470_epaper_waveform.c" "$panel/e0470_waveform_trim.c" "$work/export.c" -o "$work/export"
"$work/export" "$work/gl16.bin"
"$cc" -std=c11 -O2 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -Itools/tests/ui_stubs \
    main/folio_page_turn.c tools/tests/test_page_turn.c -o "$work/page-turn"
"$work/page-turn"
"$work/page-turn" "$work/gl16.bin"
