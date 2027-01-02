# LX-AAC in FFmpeg

```
make && sudo make install                                   # in the LX-AAC folder
sh contrib/ffmpeg/add_to_ffmpeg.sh /path/to/ffmpeg          # adds one file and seven lines
cd /path/to/ffmpeg
./configure --enable-liblxaac --pkg-config-flags=--static
make
```

Then, in the same folder:

```
./ffmpeg -i in.flac -c:a liblxaac -b:a 128k out.m4a
./ffmpeg -i in.flac -c:a liblxaac -b:a 128k -slow 1 out.m4a     # better quality, slower
./ffmpeg -i in.flac -c:a liblxaac -q:a 4 out.m4a                # constant quality, 1 to 5, also steps like 2.5
```

Written for the development version of FFmpeg and tested with 9.1.git (N-130994-gbce9601cf5, December 2026) on Linux: all sample
formats, 1 to 6 channels, 8 to 96 kHz, M4A, MP4, MOV, MKV, MPEG-TS, FLV, HLS and ADTS.
