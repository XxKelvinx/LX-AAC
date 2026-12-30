# Changelog

## 1.0.1 (2026-12-30)

- `--lowpass` cuts at the same frequency everywhere. In 1.0.0 drum hits kept content up to about 3 kHz above the limit.
- WAV through a pipe: a length of 0 in the header no longer gives "the file contains no audio"; everything up to the end is read.
- Albums stay gapless when the sample rate is changed (`--rate`, or input above 48 kHz).

Without these options and up to 48 kHz the sound is the same as in 1.0.0, bit by bit.

## 1.0.0 (2026-12-29)

First public version: library, command-line program, wrapper for FFmpeg.
