# How LX-AAC works

Output is plain MPEG-4 AAC-LC. Everything special is in how the encoder decides.

1. **Transform.** MDCT with 1024 or 8 x 128 lines, sine window. An attack detector chooses short windows and groups them
   around the attack; tonal sound needs a stronger attack, because it needs the resolution of the long window. Low sound that
   only pulses does not count as an attack.
2. **Hearing model.** Energy, spreading, tonality and threshold in quiet give the noise each band may have. Tones get more
   precision than noise; to find them among low notes it looks beyond the narrow bands there. *FEAR*, taken from
   the LX-VOXEL codec, shifts it by how much pressure a band has on the ear. Bands that fluctuate within a block get less
   noise, so that nothing smears. Short windows have very wide low bands; there the model looks inside the band, because bass
   hides noise only close to itself. From about 110 kbit/s on the model counts less and less for bands it would code coarsely, and
   in the end every band has a least precision: bits go where coding is still coarse.
3. **TNS**, decided by calculation instead of a fixed prediction-gain limit: a filter is used when the bits it saves plus the
   pre-echo it avoids are worth more than its side information.
4. **Mid/side** per band, and no bits for a side signal that nobody can hear; **PNS** leaves noise to the
   decoder, with exact energy. A band counts as noise if it has no tones over two blocks, is steady in time and independent in
   both channels; the purer the noise, the sooner it is substituted. Blocks around attacks are never substituted.
5. **Quantiser.** A Viterbi search over all bands finds scalefactors and codebooks *together*: bits for the values, section headers
   and scalefactor differences plus audible distortion. Single values are then moved so that each band keeps its energy. Quiet
   bands are coded sparsely instead of being left out, so there are no holes in the spectrum. From 150 kbit/s on (stereo) fewer
   scalefactors are tried and FEAR is left out: with that many bits neither makes a difference.
6. **Rate control.** A single number shifts the allowed noise of all bands. For whole recordings it is found on a sample, the rest is
   one pass; live it follows the bits already spent. There is no bit-counting loop per frame, which is a large part of the speed.

`--slow` replaces estimates by real coding costs: mid/side and block lengths by Viterbi search, and more than twice as many
scalefactors per band.

## Source

| | |
|---|---|
| `include/lxaac.h` | the interface |
| `src/lxaac.c` | setup, CPU detection, rate control, live and whole-recording encoder |
| `src/core/` | the encoder itself, written once on small vector types (`simd.h`) |
| `src/core_*.c` | compile it for plain C, SSE2, AVX2 and NEON |
| `src/threads.c` | thread pool (Windows, POSIX, or none with `LXAAC_NO_THREADS`) |
| `cli/` | the program: WAV, AIFF, FLAC in, M4A out |

The variants round differently, so their files are not identical bit by bit, but equal in quality and size.

## Tests

```
make test                                               # every variant, thread count, sample rate; a few seconds
python tests/check_cli.py build/lxaac                   # speaker layouts, file names, tags, unusual input
python tests/check_ffmpeg.py build/lxaac                # decodes with FFmpeg and compares with the input
python tests/fuzz_inputs.py build/lxaac *.wav *.flac    # damaged files must not crash it
```
