# amber

> **AI-assisted project.** This codebase was created with [Claude](https://claude.com/claude-code)
> (Anthropic), directed and reviewed by a human author.
> I've run the converter end to end against real 2003-era Flash and against
> real-world FLV in all three of its common codecs, and checked the output is
> frame-accurate by decoding it again and comparing pixels. **The plugin has been
> confirmed working in Resolume Arena on Apple Silicon.** Its Intel slice has
> never been run in an Intel Resolume. The Windows build loads and registers in
> Arena on a virtual machine with software rendering, but Arena stops drawing
> once a movie opens there; the cause isn't known yet.

Legacy Flash content, made playable in Resolume.

**Video:** [What it does, in 25 seconds](https://www.youtube.com/watch?v=vNWyO8A20Fk)

The [project page](https://stoatworks-labs.com/software/amber/) has the downloads, the [user guide](https://stoatworks-labs.com/software/amber/guide/) and the video.

Resolume won't open `.swf` or `.flv`, so a decade and a half of VJ loops, web
animation and motion tests is sitting in formats nothing on the machine will
play. `amber` converts them into DXV or Hap (the codecs Resolume decodes on the
GPU), keeping the frame rate, transparency and dimensions.

```bash
tools/amber doctor                          # what can this machine do?
tools/amber info  ~/clips/badger.swf        # describe without converting
tools/amber convert ~/clips -o ~/converted  # convert a whole directory
```

```
badger.swf -> badger.mov  544x400 @ 25fps  904 frames  15.2MB  [dxv]  [resized 550x400 -> 544x400 (scale)]
```

![The generated showcase movie rendered by the plugin with a transparent stage, over a grid that shows through between the shapes](docs/hero.png)

<sub>The repo's generated showcase movie (a stepped diagonal of vector rectangles, `tests/fixtures/showcase.swf`), rendered by the plugin class through its `ambergl` harness with the stage transparent, then composited over a grid, which shows through everywhere the shapes aren't. It's generated demonstration content, nobody else's Flash.</sub>

<!-- downloads:start -->

## Download

**[v0.1.4](https://github.com/stoatworks-labs/amber/releases/tag/v0.1.4)** — prebuilt for macOS and Windows. Pick your platform:

<details>
<summary><b>macOS</b> — Universal (Apple Silicon + Intel)</summary>

| Build | Download | Size |
| --- | --- | --- |
| Universal (Apple Silicon + Intel) · .dmg disk image | [`amber-0.1.4-macos-universal.dmg`](https://github.com/stoatworks-labs/amber/releases/download/v0.1.4/amber-0.1.4-macos-universal.dmg) | 24 MB |
| Universal (Apple Silicon + Intel) · .zip archive | [`amber-0.1.4-macos-universal.zip`](https://github.com/stoatworks-labs/amber/releases/download/v0.1.4/amber-0.1.4-macos-universal.zip) | 22 MB |

</details>

<details>
<summary><b>Windows</b> — x64</summary>

| Build | Download | Size |
| --- | --- | --- |
| x64 · .zip archive | [`amber-0.1.4-windows-x86_64.zip`](https://github.com/stoatworks-labs/amber/releases/download/v0.1.4/amber-0.1.4-windows-x86_64.zip) | 6.7 MB |

</details>

All builds, checksums and release notes: [github.com/stoatworks-labs/amber/releases](https://github.com/stoatworks-labs/amber/releases).

macOS builds are signed and notarised and open normally. The Windows builds are unsigned, so SmartScreen warns once.

<!-- downloads:end -->

## What it handles

| Input | Path |
|---|---|
| `.flv` — Sorenson Spark, VP6, VP6-with-alpha, H.264, Screen Video | decoded by ffmpeg, transcoded directly |
| a `vp6a` test file, if you need one | `tools/make_vp6a.py in.flv out.flv` |
| `.swf` — vector Flash, ActionScript 1/2/3 | rendered by [Ruffle](https://ruffle.rs), then muxed |

Output is chosen from what the source needs:

| Profile | When | Notes |
|---|---|---|
| `dxv` | default for opaque content | Resolume's own codec, GPU-decoded |
| `hap_alpha` | default when the source has alpha | GPU-decoded, alpha byte-exact |
| `hap_q` | on request | 46.8 dB vs DXV's 45.0, worst-case error halved, ~80% larger |
| `prores4444` | alpha fallback where Hap is unavailable | CPU-decoded, much larger |

## Installing

The converter bundles nothing. It drives your own ffmpeg and your own build of
Ruffle's exporter as separate processes, so there's no LGPL linking question to
answer. (The live plugin is another matter: Ruffle is compiled into it. See
[Licence](#licence).)

```bash
brew install ffmpeg-full
```

`ffmpeg-full` rather than `ffmpeg`: plain Homebrew ffmpeg has the DXV encoder
but **not** the Hap encoder, so transparent content would have nowhere to go.
`tools/amber doctor` tells you which one it found and what it can do.

For `.swf` support you also need Ruffle's exporter, which Ruffle doesn't ship
in its releases:

```bash
git clone --depth 1 https://github.com/ruffle-rs/ruffle ~/Documents/Amber/ruffle-src
cd ~/Documents/Amber/ruffle-src && cargo build --release --package=exporter
```

amber finds it there automatically. `.flv` conversion works without it.

## Four things worth knowing before you convert a library

**DXV can't carry transparency.** ffmpeg's DXV encoder offers just the one
format, `dxt1`, whose own help text reads "Normal Quality, No Alpha". Hand it an
image with alpha and it doesn't warn you, it just returns every pixel opaque.
Since VP6-alpha exists for transparent overlay loops in the first place, amber
refuses to send alpha content to DXV and routes it to Hap Alpha instead.
`--flatten` overrides this if you actually want the alpha gone.

**DXV silently corrupts any width that isn't a multiple of 16.** The encoder
returns success, writes a plausible file and records the right dimensions, and
the picture inside is sheared diagonally. That would be a corner case, except
that **550×400 is the default Flash stage size**, so the naive pipeline mangles a
large fraction of all Flash ever made. amber measures the constraint and works
around it, and `tests/test_amber.py` re-measures it on every run so the day
ffmpeg fixes it is noticed rather than assumed.

For `.swf` this costs nothing at all: Flash is vector, so Ruffle just
rasterises straight to a legal size. For `.flv` the frames are raster and have
to be resampled (`--fit scale`, the default) or padded (`--fit pad`).

**DXV blocks up on smooth gradients.** It's DXT1 at a fixed 4:1, so skies and
soft falloffs show visible 4x4 blocking. Measured against a lossless reference
on gradient-heavy 720p footage: DXV 45.0 dB with a worst-case error of 44,
`hap_q` 46.8 dB with a worst-case error of 19 (for about 80% more file). Reach
for `--profile hap_q` when the content is gradient-heavy and the disk can take
it. Plain `--profile hap` is pointless: identical quality to DXV, 27% bigger.

**DXV files are large.** 28 seconds of 3840x2160 came out at 1.4GB. That's the
codec working as intended (it trades size for GPU-decodable playback), but plan
your disk space before converting a library.

## The live plugin

`.swf` files can also be played **live on a Resolume layer**, with the timeline
and ActionScript actually running, rather than converted ahead of time. amber
builds an FFGL `FF_SOURCE` that embeds [Ruffle](https://ruffle.rs).

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
cmake --install build     # -> ~/Library/Graphics/FreeFrame Plug-Ins
```

Parameters: **Movie** (the .swf), **Run**, **Restart**, **Speed**, **Scaling**
(Fit / Fill / Stretch), **Smoothing**, **Transparent**.

**Transparent is on by default**, and it's what makes Flash usable as an
overlay: Ruffle implements Flash's own `wmode=transparent`, so everything the
movie doesn't draw comes through clear and the layers underneath show. Turn it
off to get the movie's declared stage colour behind it instead.

**Partly transparent pixels come through at the strength the movie drew them.**
Resolume reads a source's pixels as straight colour, and up to v0.1.3 Amber
handed it premultiplied ones, so the alpha was applied twice: a white shape at
50% over black read 64 of 255 in Arena 7.29 instead of 128. v0.1.4 hands over
straight colour and reads 127. Filtering happens on premultiplied texels, so a
scaled edge over transparency keeps its colour instead of picking up a dark
fringe.

**Amber only renders when the stage has changed.** Each render is Ruffle drawing
the stage and the whole frame coming back across the bus to go up again as a
texture. Resolume draws one instant several times (preview, output, thumbnail)
and a 25 fps movie has no new frame on more than half of a 60 Hz output's
frames, so from v0.1.4 those reuse the last picture: badger.swf rendered 50
times in 120 host frames where it used to render 120.

**Confirmed working in Resolume Arena on Apple Silicon.** Three limits are worth
knowing before you rely on it:

- **There's no audio.** FFGL has no audio path at all, so a live Flash
  clip is silent no matter what it contains. The converter has the same limit.
- **Ruffle runs in Resolume's process.** Every call into it is guarded, which
  turns most bad content into a black layer rather than a crash, but a guard
  isn't a process boundary, and content that hard-crashes Ruffle takes Resolume
  down with it. There isn't an out-of-process helper here yet, like the one
  [cartridge](https://github.com/stoatworks-labs/cartridge) grew for this very
  reason.
- **Only the Apple Silicon slice has played a movie in a host.** The bundle is
  universal, but the Intel slice hasn't been loaded into a Resolume yet. The
  Windows DLL loads in Resolume Arena 7.27.1 on a Windows virtual machine with
  software rendering (no graphics card), registers, and lists every control
  as declared. Once a movie opens, Arena stops drawing: its REST API still
  answers but thumbnails time out and the process goes idle. v0.1.3 does the
  same, the cause isn't known yet, and it hasn't been tried on a Windows PC
  with a real graphics card.

Live playback is `.swf` only; `.flv` goes through the converter.

**Only the plugin can do transparency, not the converter.** The converter drives
Ruffle's `exporter` binary, which has no background option and always renders
opaque, so `.swf` files needing a transparent background have to be played live
rather than converted. That's a gap in the exporter's CLI rather than in
Ruffle, and the converter says so instead of quietly handing back an opaque clip.

## Verification

```bash
tools/verify.sh                                  # converter + fixtures, then the alpha checks
./build/ambergl ~/clips/badger.swf               # plugin, in a real GL context
oxbow probe build/Amber.bundle                   # plugin, in a real FFGL host
```

The codec-constraint tests re-derive the DXV and Hap dimension rules from the
real encoder rather than asserting a table against itself. `ambergl` covers the
render path and the double-render guard; `oxbow probe` covers registration,
which a directly-linked harness cannot see.

`ambergl --alpha` (run by `verify.sh` once `build/ambergl` exists) measures the
output against `tests/fixtures/half-alpha.swf` and `shape.swf`: white at 50% and
red at 25% come out straight, a scaled soft edge keeps its colour, a host's
blend state neither changes the picture nor is left changed, renders follow the
movie's frame rate rather than the host's, and an opaque frame is exactly what
v0.1.3 drew. `--alpha-negative` runs the same checks against v0.1.3's drawing
and fails five of them.

## Credits

The demonstration footage shows short clips of **"Badgers"** by **Jonti Picking
— Weebl** ([the original](https://www.youtube.com/watch?v=EIyixC9NsLI),
[his channel](https://www.youtube.com/@MrWeebl)), used to show what amber does
with real period Flash. It isn't included here and isn't redistributed.

## Licence

amber's own code is MIT, see [LICENSE](LICENSE).

The plugin has other people's code compiled into it as well: Ruffle (MIT or
Apache-2.0, your choice) and the Rust crates it and wgpu pull in, the Noto Sans
fallback font Ruffle carries (SIL Open Font License 1.1), the Resolume FFGL SDK
(BSD-3-Clause) and, in the Windows build, GLEW. Their licence texts are in
[THIRD-PARTY-NOTICES.txt](THIRD-PARTY-NOTICES.txt), and the build copies that
file into `Amber.bundle` so it travels with the plugin.
`scripts/third-party-notices.py` writes it from the Cargo lockfile, so run that
whenever the Ruffle pin moves. [ATTRIBUTIONS.md](ATTRIBUTIONS.md) says who did
what.

The converter ships no third-party code, and amber bundles no Flash content and
no part of ffmpeg.
