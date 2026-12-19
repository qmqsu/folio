#!/bin/sh
set -eu
project_dir=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
transfer_test_dir=$(mktemp -d "${TMPDIR:-/tmp}/folio-transfer-lifecycle.XXXXXX")
trap 'rm -rf "$transfer_test_dir"' EXIT HUP INT TERM
transfer_cc=${CC:-cc}
if [ -x /Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang ]; then
 transfer_cc=/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang
 export SDKROOT=/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk
fi
cd "$project_dir"
"$transfer_cc" -std=c11 -DMINIZ_X86_OR_X64_CPU=0 -fsanitize=address,undefined -fno-sanitize-recover=all \
    -g -c components/pdfio/folio_pdf_miniz.c -o "$transfer_test_dir/miniz.o"
"$transfer_cc" -std=c11 -D_POSIX_C_SOURCE=200809L "-DFOLIO_SD_ROOT=\"$transfer_test_dir/card\"" \
    -Wall -Wextra -Werror -Wno-string-compare -fsanitize=address,undefined -fno-sanitize-recover=all -g \
    -DMINIZ_X86_OR_X64_CPU=0 -Itools/tests/transfer_stubs -Imain -Imain/net -Icomponents/pdfio \
    tools/tests/test_transfer_lifecycle.c main/net/folio_upload.c "$transfer_test_dir/miniz.o" -o "$transfer_test_dir/test"
"$transfer_test_dir/test"
