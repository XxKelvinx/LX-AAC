# Changelog

## Unreleased

- Help and README say that `-q` takes steps in between, such as `-q 2.5`.

## 1.1.2 (2027-01-02)

- `--tag NAME=VALUE` adds any tag, as often as you like. Thanks to Squeller for the idea.
- Options can be written as `--option=value` too.
- The program is a quarter smaller, about as small as 1.0.0, and as fast as before. Thanks to C. R. Helmrich for noticing.

The sound is the same as in 1.1.1, bit by bit.

## 1.1.1 (2027-01-02)

- High bitrates: the highs above 14 kHz are coded instead of being replaced by noise, with bits that the rest did not need.
  The change sets in at about 110 kbit/s and is complete from about 170 kbit/s on.
- From 150 kbit/s on (stereo) the default mode leaves out the finer points of the model and of the search, which no longer pay
  there: 10 to 35 % faster.
- The automatic lowpass stays at 19.5 kHz from 128 to 256 kbit/s and rises above that; before it was 23 kHz from 192 on.
- Noise substitution (PNS) judges how much a band really is noise. Pure noise is now mostly left to the decoder: white noise
  needs about 60 instead of 140 kbit/s at `-q 3`, with the same level, liveliness and width. Blocks around attacks always keep
  their real sound; noise that both channels share is substituted only where it is well masked, because FFmpeg
  plays it too wide. Thanks to C. R. Helmrich for the idea.
- `--slow` meets the bitrate better in short recordings.

## 1.1.0 (2027-01-01)

- Music with heavy bass: no more fluttering noise around the beats. Thanks to Squeller for the report and the sample.
- Low chords that pulse no longer throb; they were mistaken for drum hits.
- No bits are spent on side signals and very quiet bands that nobody can hear, so there are more for the rest.
  48 and 64 kbit/s gain most, and `-b 48` no longer gives files up to 10 % too large.
- Faster: the default mode by about 20 %, `--slow` by about 50 % (AVX2, one core).
- `--slow` chooses block lengths better.
- `-q` gives files as large as before on average; single files can differ.

## 1.0.2 (2026-12-31)

- Tonal music (brass, harpsichord, ringing guitars) is cleaner at the same size, most of all below 1 kHz. Low tones were taken
  for noise there and got too few bits. Thanks to C. R. Helmrich for the hint.
- `-q` gives tonal music more bits than before; on average the files stay as large as they were.

## 1.0.1 (2026-12-30)

- `--lowpass` cuts at the same frequency everywhere. In 1.0.0 drum hits kept content up to about 3 kHz above the limit.
- WAV through a pipe: a length of 0 in the header no longer gives "the file contains no audio"; everything up to the end is read.
- Albums stay gapless when the sample rate is changed (`--rate`, or input above 48 kHz).

Without these options and up to 48 kHz the sound is the same as in 1.0.0, bit by bit.

## 1.0.0 (2026-12-29)

First public version: library, command-line program, wrapper for FFmpeg.
