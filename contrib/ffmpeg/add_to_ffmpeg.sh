#!/bin/sh
# SPDX-License-Identifier: MIT
# Adds the encoder "liblxaac" to an FFmpeg source tree:   sh add_to_ffmpeg.sh /path/to/ffmpeg
set -e
here=$(cd "$(dirname "$0")" && pwd)
cd "${1:?usage: sh add_to_ffmpeg.sh /path/to/ffmpeg}"
[ -f libavcodec/allcodecs.c ] && [ -f configure ] || { echo "$1 is not an FFmpeg source tree"; exit 1; }

# add FILE PATTERN LINE: puts LINE in front of the first line that matches PATTERN
add() {
    if grep -qF -- "$3" "$1"; then return; fi
    grep -q -- "$2" "$1" || { echo "$1: no place found for: $3"; exit 1; }
    LINE="$3" awk -v pat="$2" '!done && $0 ~ pat { print ENVIRON["LINE"]; done = 1 } { print }' "$1" > "$1.new"
    cat "$1.new" > "$1"
    rm "$1.new"
}

cp "$here/liblxaac.c" libavcodec/liblxaac.c
add libavcodec/allcodecs.c '^extern const FFCodec ff_libmp3lame_encoder;' 'extern const FFCodec ff_liblxaac_encoder;'
add libavcodec/Makefile '^OBJS-.*LIBMP3LAME_ENCODER' 'OBJS-$(CONFIG_LIBLXAAC_ENCODER)           += liblxaac.o'
add configure '^  --enable-libmodplug ' '  --enable-liblxaac        enable AAC encoding via LX-AAC [no]'
add configure '^    libmodplug$' '    liblxaac'
add configure '^libmp3lame_encoder_deps=' 'liblxaac_encoder_deps="liblxaac"'
add configure '^libmp3lame_encoder_deps=' 'liblxaac_encoder_select="audio_frame_queue"'
add configure '^enabled libmodplug ' 'enabled liblxaac          && require_pkg_config liblxaac "lxaac >= 1.0.0" lxaac.h lxaac_open'
echo "Done. Now:  ./configure --enable-liblxaac && make"
