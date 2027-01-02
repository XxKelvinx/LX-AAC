# LX-AAC

Makes AAC files from your music. Fast, small, free, and they play everywhere: phones, cars, browsers, TVs, iTunes.

## Download

[Latest release](https://github.com/XxKelvinx/LX-AAC/releases/latest): Windows, Linux and macOS. Unpack it, there is nothing to install.

macOS blocks programs from the web that are not signed. Allow it once: `xattr -d com.apple.quarantine lxaac`

## Use it

Windows: drop a file or a whole folder onto `lxaac.exe`. Done.

Or type:

```
lxaac song.flac                 # makes song.m4a (128 kbit/s)
lxaac -b 192 song.flac          # better quality, larger file
lxaac -b 192 MyAlbum            # the whole folder
lxaac -s song.flac              # takes about 3 times as long, sounds better at the same size
lxaac --tag "MOOD=calm" song.flac                       # adds a tag of your own: NAME=VALUE
lxaac -q 3 --tag "ENCODER SETTINGS=-q 3" song.flac      # notes the options in the file
```

It reads WAV, FLAC and AIFF, any bit depth, mono to 5.1. Title, artist, cover and all other tags are kept;
`--tag` adds your own and can be given several times. Existing files are never overwritten unless you say `-y`. Albums play without gaps.

**Which bitrate?** For stereo:

| | |
|---|---|
| `-b 96` | small: speech, radio, saving data |
| `-b 128` | good, the default |
| `-b 192` | very good |
| `-b 256` | to be on the safe side |

**Or constant quality:** with `-q` every song gets the bitrate it needs. It goes from 1 to 5, with any step in between, such as
`-q 2.5`. On average, for stereo: 1 about 64 kbit/s, 2 about 96, 3 about 128, 4 about 192, 5 about 256.

**Something else?** `lxaac --help` shows every option.

**MP3, video, any other format?** Let FFmpeg read it:

```
ffmpeg -i video.mkv -f wav - | lxaac - -o sound.m4a
```

## Build it

You need a C compiler, nothing else.

```
make                 # GCC or Clang; the program is build/lxaac
sudo make install
```

or, with any compiler including Visual Studio:

```
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

It runs on every CPU. AVX2, SSE2 and NEON (64-bit ARM) are built in and picked at run time; everything else uses plain C.

## Use it in your program

One header, [`lxaac.h`](include/lxaac.h), and one library. No dependencies, no global state.

```c
#include <lxaac.h>

lxaac_config cfg;
lxaac_config_init(&cfg, 48000, 2);              /* sample rate, channels */
cfg.bitrate = 128000;
cfg.adts = 1;                                   /* for .aac files and streams; 0 for MP4 */

lxaac_encoder* enc = lxaac_open(&cfg, NULL);
lxaac_packet pkt;
while ((n = read_audio(pcm)) > 0) {
    lxaac_send(enc, pcm, n);                    /* any number of samples */
    while (lxaac_receive(enc, &pkt) > 0) fwrite(pkt.data, 1, pkt.size, file);
}
lxaac_send(enc, NULL, 0);                       /* end */
while (lxaac_receive(enc, &pkt) > 0) fwrite(pkt.data, 1, pkt.size, file);
lxaac_close(enc);
```

Is the whole recording in memory? `lxaac_encode_all()` does it in one call, on all CPU cores.

**FFmpeg:** `sh contrib/ffmpeg/add_to_ffmpeg.sh /path/to/ffmpeg` adds the encoder `liblxaac` to an FFmpeg source tree. See
[contrib/ffmpeg](contrib/ffmpeg/README.md).

## How fast

A 4-minute song (48 kHz stereo, 128 kbit/s, reading and writing included) on an Intel Core Ultra 7 270K Plus:

| | time | times faster than playing it |
|---|---|---|
| one core, AVX2 | 0.62 s | 390 |
| one core, AVX2, 256 kbit/s | 0.54 s | 440 |
| one core, SSE2 | 0.78 s | 310 |
| one core, plain C | 1.21 s | 200 |
| one core, `--slow` | 1.81 s | 130 |
| all cores | 0.078 s | 3100 |

## What it keeps

Five seconds of music (SHIPU, "DEMON!") at the same real bitrate, made with the default settings of LX-AAC, the AAC-LC mode of
FAAC and the ABR mode of FFmpeg's own encoder.

**96 kbit/s**

![Spectrograms at 96 kbit/s: original, LX-AAC, FAAC, FFmpeg](docs/images/spectrogram-96k.png)

**128 kbit/s**

![Spectrograms at 128 kbit/s: original, LX-AAC, FAAC, FFmpeg](docs/images/spectrogram-128k.png)

Such pictures show how much of the treble is there and where gaps are, not how it sounds: part of the treble in LX-AAC and FAAC
is noise of the right loudness instead of the exact original. Let your ears decide.

## Good to know

- It writes AAC-LC, the kind every device can play. No HE-AAC: below about 64 kbit/s stereo other codecs are the better choice.
- Files above 48 kHz are converted to 44.1 or 48 kHz. `--rate` changes that.
- The result is the same for any number of threads.
- How it works inside: [docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md)

MIT license: use it for anything, commercial or not.
