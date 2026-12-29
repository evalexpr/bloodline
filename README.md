# ![Bloodline](assets/header.svg)

[![BloodPkg](https://bloodpkg.org/badge/evalexpr/bloodline.svg)](https://bloodpkg.org/pkg/evalexpr/bloodline/)

A [Gource](https://github.com/acaudwell/Gource) rewrite in [Blood](https://github.com/anomalyco/blood). Replay Git history, export an animation, or see how much of the original code survives.

![Contributors building the Blood language repository over time](examples/blood.svg)

[anomalyco/blood](https://github.com/anomalyco/blood/tree/ae26e3e532f8cb28273ee1872f1f5991891d5377) · 979 commits · 11,240 file changes · [20-second replay](https://raw.githubusercontent.com/evalexpr/bloodline/main/examples/blood.svg) · [Recreate it](GUIDE.md#recreate-the-readme-animation)

## Quick start

Install [Blood 0.0.19 and native dependencies](GUIDE.md#build) on macOS or Ubuntu, then run:

```sh
git clone https://github.com/evalexpr/bloodline.git
cd bloodline
make
./bloodline .                                    # Interactive replay
./bloodline --duration 20 --output history.svg . # Looping README animation
./bloodline --duration 20 --output history.mp4 . # Video
./bloodline --output snapshot.png .              # Final frame
./bloodline --survival .                         # Surviving lines
```

[Controls](GUIDE.md#play-a-repository) · [Exports](GUIDE.md#export-a-replay) · [Survival](GUIDE.md#see-how-much-code-survived) · [GitHub Action](GUIDE.md#use-github-actions) · [Gource compatibility](GUIDE.md#compatibility)

---

[GPL-3.0-or-later](LICENSE) · [Credits](GUIDE.md#implementation-and-credits)
