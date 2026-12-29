#!/bin/sh
set -eu
cd "$(dirname "$0")/../.."
work=$(mktemp -d "${TMPDIR:-/tmp}/folio-search.XXXXXX")
trap 'rm -rf "$work"' EXIT
toolchain=/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin
sdk=/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk
cc=${CC:-"$toolchain/clang"}
cxx=${CXX:-"$toolchain/clang++"}
flags="-Wall -Wextra -Werror -Wno-deprecated-declarations -Wno-missing-field-initializers -g -fsanitize=address,undefined -fno-sanitize-recover=all -DFOLIO_EPUB_HOST_TEST -DFOLIO_WEREAD_HOST_TEST -D_POSIX_C_SOURCE=200809L -Imain -Imain/book -Imain/net -Imain/net/weread -idirafter tools/tests/ui_stubs"
for source in main/net/weread/vendor/cjson/cJSON.c main/folio_ime.c main/book/folio_catalog.c main/book/folio_text.c main/book/folio_gbk_table.c; do
    "$cc" -isysroot "$sdk" $flags -std=c11 -c "$source" -o "$work/$(basename "$source").o"
done
"$cxx" -isysroot "$sdk" $flags -std=c++17 tools/tests/test_wr_search.cc \
    main/net/weread/folio_weread_client.cc main/net/weread/folio_weread_crypto.cc \
    main/net/weread/folio_weread_transport.cc "$work"/*.o -Wl,-dead_strip -o "$work/search"
"$work/search" "$@"
