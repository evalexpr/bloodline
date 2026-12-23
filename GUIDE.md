# Bloodline guide

[README](README.md) · [Build](#build) · [Controls](#play-a-repository) · [Exports](#export-a-replay) · [Survival](#see-how-much-code-survived) · [GitHub Action](#use-github-actions) · [Compatibility](#compatibility)

## Build

Install [Blood 0.0.19](https://github.com/anomalyco/blood/releases/tag/v0.0.19) and Clang 16 or later. Keep `blood` beside its `std-store` directory. Other compiler versions can break the build.

On Apple Silicon with macOS 15 or later:

```sh
brew install pkgconf sdl2-compat cairo freetype jpeg-turbo pcre2 ffmpeg
```

On Ubuntu 24.04 with an x86-64-v3 CPU:

```sh
sudo apt-get install clang make pkg-config libsdl2-dev libcairo2-dev libfreetype6-dev libturbojpeg0-dev libpcre2-dev fonts-dejavu-core ffmpeg
```

Build the executable and replay the current repository. MP4 export and the test suite need FFmpeg.

```sh
make
./bloodline --key .
```

If the compiler is outside `PATH`, run `make BLOOD=/path/to/blood`.

## Play a repository

```sh
./bloodline .
./bloodline --year 2026 --duration 30 --title "Year in review" /path/to/repo
./bloodline --git-branch main --file-filter '(^|/)vendor/' --follow-user Ada .
./bloodline --output-custom-log changes.history .
cat changes.history | ./bloodline --log-format custom -
```

Green beams show additions, amber beams show edits, and red beams show deletions. File colours depend on the extension. Use `--key` to show the legend. Run `./bloodline -H` for all options.

File and user filters use PCRE2. For example, `--file-show-filter '^src/(?!vendor/)'` keeps files under `src/` except those in `src/vendor/`. A file or user must match every show filter and none of the hide filters. Patterns match bytes by default. Start a pattern with `(*UTF)` to match UTF-8 characters.

| Control | Action |
| --- | --- |
| Space, N, Tab | Pause or resume, jump to the next change, cycle contributors |
| Left drag, right drag, wheel | Pan, rotate, zoom |
| V or middle click | Switch between overview and activity tracking |
| Click the timeline | Seek to a position in the history |
| D, F, U | Change the directory, file, and contributor labels |
| G, T, R | Toggle contributors, branches, and root edges |
| K, M, S, C | Toggle the legend or cursor, change colours, show the project name |
| `+` and `-` | Change how fast the history plays |
| `<` and `>` | Change the simulation speed |
| Keypad `+` and `-` | Zoom |
| F12, Alt+Enter, Esc | Save a screenshot, switch fullscreen, quit |

## Export a replay

```sh
./bloodline --duration 20 --hide filenames --output history.svg .
./bloodline -1280x720 --duration 20 -r 30 --output movie.mp4 .
./bloodline --transparent --output snapshot.png .
./bloodline -640x360 --duration 10 -r 25 -o replay.ppm .
```

The window, PNG, MP4, and PPM stream share one renderer. Video export uses a fixed time step. `-o -` writes P6 frames to stdout. `--duration` spreads changes across the clip and reserves the final 15% for the last actions. `--stop-at-time` cuts the replay short.

The SVG is a looping, script-free summary for READMEs. It uses a fixed layout and samples large histories. It shows up to 400 files, 220 directories, 14 contributors, and 300 beams. It omits captions, image overlays, and interactive camera settings. Use MP4 for a recording of the native renderer.

### Recreate the README animation

```sh
git clone https://github.com/anomalyco/blood.git out/blood
git -C out/blood checkout --detach ae26e3e532f8cb28273ee1872f1f5991891d5377
./bloodline --title anomalyco/blood --background-colour 101010 --duration 20 \
  --hide filenames --dir-name-depth 1 --output out/blood.svg out/blood
```

## See how much code survived

```sh
./bloodline --survival .
./bloodline --survival --start-date 2026-01-01 --git-branch main .
```

The report compares the first commit on the first-parent chain with the target. `--start-date` changes the baseline to the last first-parent commit before that date. Git counts unchanged lines in text files and follows detected renames. A deleted line that later returns can count as surviving. Code moved between files can count as lost.

## Use GitHub Actions

These steps write `bloodline.svg` in an Ubuntu x86-64 runner's workspace. They do not push commits. Use a full checkout so Git can read earlier commits.

```yaml
steps:
  - uses: actions/checkout@v6
    with:
      fetch-depth: 0
  - uses: evalexpr/bloodline@main
    with:
      duration: 15
      title: My project
```

Pin the action to a reviewed commit for repeatable builds. Check the generated file before sharing it. A replay can contain contributor names and paths to deleted files.

## Compatibility

The target is [Gource 0.56](https://github.com/acaudwell/Gource/tree/gource-0.56). Run `make verify` for the Blood tests, SDL window checks and headless exports. To include reference comparisons, run the following in a graphical session with Gource 0.56 installed:

```sh
mkdir -p out
curl -fsSL https://raw.githubusercontent.com/acaudwell/Gource/gource-0.56/README.md -o out/gource.md
python3 verify.py --controls --reference "$(command -v gource)" --manual out/gource.md
```

The suite checks the effects of **88 of 91** documented long options. Many visual checks change one setting and compare frames against Bloodline's default rendering. The count excludes `--screen`, `--high-dpi` and `--no-vsync`, which depend on the display. It measures option coverage. Gource and Bloodline use different renderers, layouts, colours and timing.

Direct comparisons cover Git, Mercurial, Bazaar, Subversion, cvs2cl and custom log fixtures, file and user filters, start and stop dates, and a solid background frame with the scene hidden. Only Git was tested with a live repository.

- Bloodline buffers standard input until EOF. When a user filter excludes a commit in piped input, Bloodline continues to export later matches. Gource 0.56 can stop at that commit.
- Bloodline reads the first `[display]` and `[gource]` sections of a config. There is no multi-section playlist.
- `--stop-date` sets the exact cutoff for playback. As in Gource, `--output-custom-log` keeps later rows from a saved log or standard input. For a Git repository, it passes a date to `git log --until` and rounds a time after midnight up to the next day. Check the last exported timestamp before sharing a log.
- `--stop-at-time` ends at the requested time, while Gource can keep drawing until contributors fade.
- `--multi-sampling` uses 16 samples on the edges of small circles and thin lines in software. The native renderer can slow down with thousands of active files.

## Implementation and credits

Bloodline’s application code and window tests are written in Blood. The [canvas](canvas.blood) uses [direct bindings](native.blood) to SDL2 for windows and input, Cairo for drawing and PNGs, FreeType for fonts, and TurboJPEG for JPEGs. MP4 export streams RGB frames to FFmpeg.

[GPL-3.0-or-later](LICENSE). Andrew Caudwell created Gource. The survival report draws on [Git of Theseus](https://github.com/erikbern/git-of-theseus).

[Logo](assets/mark.svg) · [Social card](assets/social.png) · Lettering in [Anton](https://fonts.google.com/specimen/Anton) and [IBM Plex Mono](https://fonts.google.com/specimen/IBM+Plex+Mono).
