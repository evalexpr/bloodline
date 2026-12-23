# ![Bloodline](assets/header.svg)

Watch a Git repository grow. Replay its history in a window, embed a looping SVG in your README, or export a movie. Use `--survival` to see how much of the original code remains.

![Animated replay of the Blood language repository, showing contributors and the files they changed.](examples/blood.svg)

**[anomalyco/blood](https://github.com/anomalyco/blood/tree/ae26e3e532f8cb28273ee1872f1f5991891d5377)** · 979 commits · 11,240 file changes · 20 seconds. [Open the animation](https://raw.githubusercontent.com/evalexpr/bloodline/main/examples/blood.svg)

```sh
./bloodline --title my-project --duration 20 --hide filenames --output history.svg .
```

Bloodline is an independent [Gource](https://github.com/acaudwell/Gource) rewrite in [Blood](https://github.com/anomalyco/blood). Blood handles the CLI, history, simulation, camera, drawing decisions and SVG export. C connects it to the platform libraries.

## Build

Install [Blood 0.0.19](https://github.com/anomalyco/blood/releases/tag/v0.0.19) and Clang 16 or later. Keep the `blood` executable beside its `std-store` directory. Blood is in pre-alpha. Other compiler versions can break the build.

On Apple Silicon with macOS 15 or later:

```sh
brew install pkgconf sdl2-compat cairo freetype jpeg-turbo ffmpeg
```

On Ubuntu 24.04 with an x86-64-v3 CPU:

```sh
sudo apt-get install clang make pkg-config libsdl2-dev libcairo2-dev libfreetype6-dev libjpeg-dev fonts-dejavu-core ffmpeg
```

Build the executable and play the small [Orbit sample](examples/orbit.svg). MP4 export and the test suite need FFmpeg.

```sh
make
./bloodline --key --caption-file examples/orbit.captions examples/orbit.history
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
./bloodline --duration 20 --title Orbit --output orbit.svg examples/orbit.history
./bloodline -1280x720 --duration 20 -r 30 --output movie.mp4 .
./bloodline --transparent --output snapshot.png .
./bloodline -640x360 -s 1 -r 25 -o replay.ppm examples/orbit.history
```

The window, PNG, MP4, and PPM stream share one renderer. Video export uses a fixed time step. `-o -` writes P6 frames to stdout. `--duration` spreads changes across the clip and reserves the final 15% for the last actions. `--stop-at-time` cuts the replay short.

The SVG is a looping, script-free summary for READMEs. It uses a fixed layout and samples large histories. It shows up to 400 files, 220 directories, 14 contributors, and 300 beams. It omits captions, image overlays, and interactive camera settings. Use MP4 for a recording of the native renderer.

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

## Sample history

The [Orbit log](examples/orbit.history) describes a fictional repository. It uses Gource's custom format. Each line gives a Unix timestamp, contributor, action, path, and optional RGB colour.

```text
1767225600|Ada|A|src/main.blood
1767247200|Lin|M|src/main.blood|6BCBFF
1767276000|Ada|D|src/main.blood
```

`A` adds a file, `M` modifies it, and `D` deletes it. A [caption file](examples/orbit.captions) pairs each timestamp with a message.

## Compatibility

The target is [Gource 0.56](https://github.com/acaudwell/Gource/tree/gource-0.56). Run `make verify` for the Blood tests, SDL window checks and headless exports. To include reference comparisons, run the following in a graphical session with Gource 0.56 installed:

```sh
mkdir -p out
curl -fsSL https://raw.githubusercontent.com/acaudwell/Gource/gource-0.56/README.md -o out/gource.md
python3 verify.py --controls --reference "$(command -v gource)" --manual out/gource.md
```

The suite checks the effects of **88 of 91** documented long options. Many visual checks change one setting and compare frames against Bloodline's default rendering. The count excludes `--screen`, `--high-dpi` and `--no-vsync`, which depend on the display. It measures option coverage. Gource and Bloodline use different renderers, layouts, colours and timing.

Direct comparisons cover Git, Mercurial, Bazaar, Subversion, cvs2cl and custom log fixtures, file and user filters, a start date, and a solid background frame with the scene hidden. Only Git was tested with a live repository.

- Standard input is buffered until EOF. Filters support a subset of PCRE without lookarounds or backreferences.
- Bloodline reads the first `[display]` and `[gource]` sections of a config. There is no multi-section playlist.
- `--stop-date` trims exported custom logs. Gource 0.56 kept later entries on the sample. `--stop-at-time` ends at the requested time, while Gource can keep drawing until contributors fade.
- `--multi-sampling` uses 16 samples on the edges of small circles and thin lines in software. The native renderer can slow down with thousands of active files.

## License

[GPL-3.0-or-later](LICENSE). Andrew Caudwell created Gource. The survival report draws on [Git of Theseus](https://github.com/erikbern/git-of-theseus).

[Logo](assets/mark.svg) · [Social card](assets/social.png) · Lettering in [Anton](https://fonts.google.com/specimen/Anton) and [IBM Plex Mono](https://fonts.google.com/specimen/IBM+Plex+Mono).
