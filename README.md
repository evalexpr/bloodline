# Bloodline

Watch a Git repository grow. Directories branch out, files light up, and contributors move between the files they change.

![Animated history of Orbit. Ada, Lin, and Noor build a small project as its directories grow into branches.](examples/orbit.svg)

Bloodline is an independent [Gource](https://github.com/acaudwell/Gource) rewrite in [Blood](https://github.com/anomalyco/blood). The compatibility target is [Gource 0.56](https://github.com/acaudwell/Gource/tree/gource-0.56).

## Sample history

The [Orbit log](examples/orbit.history) describes a fictional repository. It uses Gource's custom format. Each line gives a Unix timestamp, contributor, action, path, and optional RGB colour.

```text
1767225600|Ada|A|src/main.blood
1767247200|Lin|M|src/main.blood|6BCBFF
1767276000|Ada|D|src/main.blood
```

`A` adds a file, `M` modifies it, and `D` deletes it. A [caption file](examples/orbit.captions) pairs each timestamp with a message.

## License

[GPL-3.0-or-later](LICENSE). Andrew Caudwell created Gource. Bloodline is a separate project.
