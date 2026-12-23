"""Check visible option effects against Gource 0.56's documented CLI."""

import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as ET
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent
APP = ROOT / "bloodline"
ENV = dict(os.environ, TZ="UTC", SDL_VIDEODRIVER="dummy", SDL_RENDER_DRIVER="software")


def command(*args, data=None, env=ENV, timeout=30):
    result = subprocess.run(
        list(map(str, args)),
        check=False,
        input=data,
        capture_output=True,
        env=env,
        timeout=timeout,
    )
    if result.returncode:
        raise RuntimeError(
            f"{args}: {(result.stdout[-800:] + result.stderr[-800:]).decode(errors='replace')}"
        )
    return result.stdout


def image(path):
    def chunk(tag, data):
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data))
        )

    header = struct.pack(">IIBBBBB", 24, 24, 8, 2, 0, 0, 0)
    rows = (b"\0" + b"\xff\xff\xee" * 24) * 24
    path.write_bytes(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", header)
        + chunk(b"IDAT", zlib.compress(rows))
        + chunk(b"IEND", b"")
    )


def render_stream(path, *args, seconds=1.2, fps=25):
    out = command(
        APP, "-384x240", "-r", fps, "-t", seconds, "-s", 1, "-o", "-", *args, path
    )
    header = b"P6\n384 240\n255\n"
    stride = len(header) + 384 * 240 * 3
    assert out and len(out) % stride == 0, f"invalid PPM stream for {args}"
    assert all(out.startswith(header, i) for i in range(0, len(out), stride))
    return out


def log_formats(reference):
    fixtures = {
        "custom": ("1300000000|Ann|A|a/one.py", "1300000000|Ann|A|/a/one.py"),
        "git": (
            "user:Ann\n1300000000\n:000000 100644 0000000 e69de29 A\ta/one.py",
            "1300000000|Ann|A|/a/one.py",
        ),
        "hg": ("1300000000 -3600|Ann|A|a/one.py", "1300000000|Ann|A|/a/one.py"),
        "bzr": (
            "    2 Joe Bloggs\t2009-08-21 [merge]\n      second\n      A  new.txt\n",
            "1250812800|Joe Bloggs|A|/new.txt",
        ),
        "svn": (
            (
                '<?xml version="1.0"?>\n<log>\n<logentry revision="1">\n<author>bob</author>\n'
                '<date>2010-01-20T08:35:18.022581Z</date>\n<paths>\n<path kind="file" action="A">/file.sh</path>\n'
                "</paths>\n</logentry>\n</log>"
            ),
            "1263976518|bob|A|/file.sh",
        ),
        "cvs2cl": (
            (
                '<?xml version="1.0"?>\n<changelog>\n<entry>\n<isoDate>2005-07-11T09:42:10Z</isoDate>\n'
                "<author>kim</author>\n<file>\n<name>src/a.c</name>\n<cvsstate>Exp</cvsstate>\n"
                "<revision>1.2</revision>\n</file>\n</entry>\n</changelog>"
            ),
            "1121074930|kim|M|/src/a.c",
        ),
    }
    for fmt, (text, expected) in fixtures.items():
        for tool in [APP, reference] if reference else [APP]:
            data = command(
                tool,
                "--log-format",
                fmt,
                "--output-custom-log",
                "-",
                "-",
                data=(text + "\n").encode(),
            )
            assert data == (expected + "\n").encode(), (tool, fmt, data)
    print("Input logs:", ", ".join(fixtures))


def compare_frames(reference, example):
    # Compare a complete frame without depending on font rasterisation or layout.
    hidden = (
        "date,tree,files,users,usernames,dirnames,filenames,bloom,root,progress,mouse"
    )
    args = [
        "-384x240",
        "-r",
        25,
        "-s",
        1,
        "-t",
        0.2,
        "--background-colour",
        "215481",
        "--hide",
        hidden,
        "-o",
        "-",
        example,
    ]
    pixels = bytes.fromhex("215481") * (384 * 240)
    for tool in [APP, reference]:
        data = command(tool, *args, env=dict(os.environ, TZ="UTC"))
        assert data.split(maxsplit=4)[:4] == [b"P6", b"384", b"240", b"255"]
        assert data[-len(pixels) :] == pixels
    print("Matched 384x240 background with scene hidden")


def check(directory, reference):
    passed = set()
    gaps = {}
    # Nested paths, an extensionless file and a burst of changes exercise the
    # directory labels, file-extension fallback and action queue respectively.
    example = directory / "test.log"
    example.write_text(
        "1767225600|Ada|A|LICENSE\n"
        "1767225600|Ada|A|README.md\n"
        "1767225600|Ada|A|src/main.blood\n"
        + "".join(f"1767225600|Ada|A|src/lib/file{i}.blood\n" for i in range(12))
        + "1767247200|Lin|A|tests/main.blood\n"
        "1767254400|Lin|M|src/lib/file1.blood\n"
        "1767276000|Ada|D|src/lib/file2.blood\n"
        "1767312000|Ada|M|README.md\n"
    )
    captions = directory / "test.captions"
    captions.write_text("1767225600|First commit\n1767247200|Tests\n")

    def stream(*args, **kwargs):
        return render_stream(example, *args, **kwargs)

    def record(name, condition, reason="same output"):
        if condition:
            passed.add(name)
        else:
            gaps[name] = reason

    def custom(*args):
        return command(APP, "--output-custom-log", "-", *args)

    record("help", b"viewport" in command(APP, "-H"))
    expected = (
        b"\n".join(
            row.replace(b"|A|", b"|A|/")
            .replace(b"|M|", b"|M|/")
            .replace(b"|D|", b"|D|/")
            for row in example.read_bytes().splitlines()
        )
        + b"\n"
    )
    log_formats(reference)
    actual = custom(example)
    exported = directory / "export.log"
    command(APP, "--output-custom-log", exported, example)
    if reference:
        assert command(reference, "--output-custom-log", "-", example) == expected
        compare_frames(reference, example)
    record("output-custom-log", actual == expected == exported.read_bytes())
    record("path", custom("--path", example) == expected)
    record(
        "log-format",
        command(
            APP,
            "--log-format",
            "custom",
            "--output-custom-log",
            "-",
            "-",
            data=example.read_bytes(),
        )
        == expected,
    )
    for option, value, term, wanted in [
        ("file-filter", r"\.blood$", b".blood", False),
        ("file-show-filter", r"\.blood$", b".blood", True),
        ("user-filter", "^Ada$", b"|Ada|", False),
        ("user-show-filter", "^Ada$", b"|Ada|", True),
        ("start-date", "2026-01-01 05:00", b"1767225600|", False),
        ("stop-date", "2026-01-01 05:00", b"1767225600|", True),
    ]:
        data = custom("--" + option, value, example)
        if reference and option != "stop-date":
            assert (
                command(
                    reference, "--output-custom-log", "-", "--" + option, value, example
                )
                == data
            ), option
        rows = data.splitlines()
        if option in ("start-date", "stop-date"):
            record(
                option,
                bool(rows)
                and all(
                    (int(row.split(b"|")[0]) < 1767243600) == wanted for row in rows
                ),
            )
        else:
            record(option, bool(rows) and all((term in row) == wanted for row in rows))

    repo = directory / "repo"
    command("git", "init", "-q", "-b", "main", repo)
    for index in (1, 2):
        (repo / "file.txt").write_text(str(index))
        command("git", "-C", repo, "add", "file.txt")
        env = dict(
            ENV,
            GIT_AUTHOR_DATE=f"@176722560{index} +0000",
            GIT_COMMITTER_DATE=f"@176722570{index} +0000",
        )
        command(
            "git",
            "-C",
            repo,
            "-c",
            "user.name=Lin",
            "-c",
            "user.email=test@example.org",
            "-c",
            "commit.gpgSign=false",
            "commit",
            "-qm",
            "example",
            env=env,
        )
        if index == 1:
            command("git", "-C", repo, "branch", "early")
    log = custom(repo)
    assert log == b"1767225701|Lin|A|/file.txt\n1767225702|Lin|M|/file.txt\n", log
    if reference:
        assert command(reference, "--output-custom-log", "-", repo) == log
    assert b"0 of 1 (0.0%)" in command(APP, "--survival", repo)
    assert b"1 of 1 (100.0%)" in command(
        APP, "--survival", "--git-branch", "early", repo
    )
    record("author-time", custom("--author-time", repo).startswith(b"1767225601|"))
    record(
        "git-branch", custom("--git-branch", "early", repo) == log.splitlines(True)[0]
    )
    record("log-command", b"git log" in command(APP, "--log-command", "git"))
    skew = directory / "skew.history"
    skew.write_text("1234567890|Lin|A|a\n1234567880|Lin|A|b\n")
    record(
        "no-time-travel", custom("--no-time-travel", skew).count(b"1234567890|") == 2
    )

    config = directory / "test.conf"
    command(APP, "--save-config", config, "--title", "Mercury", example)
    record("save-config", "Mercury" in config.read_text())
    record(
        "load-config",
        command(APP, "--load-config", config, "--output-custom-log", "-") == expected,
    )
    base = stream()
    assert base == stream(), "seeded renders differ"
    stride = 384 * 240 * 3 + len(b"P6\n384 240\n255\n")
    record("viewport", base.startswith(b"P6\n384 240\n255\n"))
    record(
        "output-ppm-stream",
        len(set(base[-stride:])) > 32 and base[:stride] != base[-stride:],
    )
    record(
        "stop-at-time",
        len(base) == stride * 30 and len(stream(seconds=0.2)) == stride * 5,
    )
    record("output-framerate", len(stream(fps=30)) == stride * 36)
    record("seconds-per-day", stream("-s", 50) != base)
    blank = stream(
        "--hide", "date,tree,files,users,usernames,dirnames,filenames,bloom,root"
    )
    record("hide", blank[-384 * 240 * 3 :] == bytes.fromhex("0b1020") * (384 * 240))
    picture = directory / "Ada.png"
    image(picture)
    font = next(
        (
            p
            for p in (
                Path("/System/Library/Fonts/Monaco.ttf"),
                Path("/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf"),
            )
            if p.exists()
        ),
        None,
    )
    effects = {
        "start-position": "0.6",
        "stop-position": "0.25",
        "realtime": None,
        "time-scale": "2",
        "file-idle-time": "0.2",
        "file-idle-time-at-end": "0.05",
        "elasticity": "1",
        "background-colour": "215481",
        "background-image": picture,
        "logo": picture,
        "title": "Solar",
        "font-scale": "1.7",
        "font-size": "28",
        "file-font-size": "26",
        "dir-font-size": "22",
        "user-font-size": "22",
        "font-colour": "ff0000",
        "key": None,
        "date-format": "%Y",
        "follow-user": "Ada",
        "highlight-dirs": None,
        "highlight-user": "Ada",
        "highlight-users": None,
        "filename-colour": "ff00ff",
        "dir-colour": "ffff00",
        "dir-name-position": "0.95",
        "file-extensions": None,
        "user-image-dir": directory,
        "default-user-image": picture,
        "fixed-user-size": None,
        "crop": "vertical",
        "padding": "1.8",
        "bloom-multiplier": "2",
        "bloom-intensity": "0.1",
        "max-files": "2",
        "max-file-lag": "0.01",
        "max-user-speed": "1",
        "user-friction": "0.1",
        "user-scale": "2",
        "camera-mode": "track",
        "hash-seed": "99",
        "caption-file": captions,
        "multi-sampling": None,
    }
    if font:
        effects["font-file"] = font
    for name, val in effects.items():
        args = ["--" + name] + ([] if val is None else [val])
        record(name, stream(*args) != base)
    for name, val, extra in [
        # Force nested labels to draw even if the collision filter would hide them.
        ("dir-name-depth", "1", ["--highlight-dirs"]),
        ("logo-offset", "40x30", ["--logo", picture]),
        ("colour-images", None, ["--default-user-image", picture]),
        ("highlight-colour", "00ff00", ["--highlight-users"]),
        ("file-extension-fallback", None, ["--file-extensions"]),
        ("caption-size", "24", ["--caption-file", captions]),
        ("caption-colour", "00ff00", ["--caption-file", captions]),
        ("caption-duration", "0.1", ["--caption-file", captions]),
        ("caption-offset", "16", ["--caption-file", captions]),
        ("auto-skip-seconds", "0.1", ["--realtime"]),
        ("loop", None, ["--loop-delay-seconds", "0.05"]),
        ("loop-delay-seconds", "0.05", ["--loop"]),
    ]:
        args = ["--" + name] + ([] if val is None else [val])
        record(name, stream(*extra, *args) != stream(*extra))
    record(
        "filename-time",
        stream("--filename-time", 2, seconds=2.5) != stream(seconds=2.5),
    )
    png = directory / "frame.png"
    command(APP, "--output", png, "--transparent", example)
    record("transparent", png.read_bytes()[25] == 6)
    svg = directory / "replay.svg"
    command(APP, "--output", svg, "--duration", 5, example)
    assert (
        ET.parse(svg).getroot().tag.endswith("svg") and b"<animate" in svg.read_bytes()
    )
    if shutil.which("ffmpeg") and shutil.which("ffprobe"):
        movie = directory / "clip.mp4"
        command(APP, "-384x240", "--output", movie, "--duration", 2, "-r", 25, example)
        assert (
            command(
                "ffprobe",
                "-v",
                "error",
                "-show_entries",
                "stream=nb_frames",
                "-of",
                "csv=p=0",
                movie,
            ).strip()
            == b"50"
        )
    # Stop-at-end should override a later cutoff once all changes have played.
    end = stream("--stop-at-end", seconds=6)
    record("stop-at-end", 3 * 25 * stride <= len(end) < 6 * 25 * stride)
    command(APP, "-384x240", "--stop-at-end", "-s", "0.1", example)
    print("Seeded render SHA256", hashlib.sha256(base).hexdigest())
    return passed, gaps


def controls():
    """Run the companion tests instead of counting the presence of flags."""
    window = command("make", "-C", ROOT, "window-test", timeout=300)
    assert b"SDL window, input and screenshot checks passed" in window
    command("make", "-C", ROOT, "test", timeout=300)
    return {
        "window-position",
        "frameless",
        "fullscreen",
        "windowed",
        "selection-colour",
        "disable-auto-rotate",
        "disable-input",
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--reference", type=Path, help="Gource 0.56 executable")
    parser.add_argument("--manual", type=Path, help="Gource 0.56 README.md")
    parser.add_argument(
        "--controls",
        action="store_true",
        help="Include the SDL and Blood control tests",
    )
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temp:
        passed, gaps = check(Path(temp), args.reference)
    if args.controls:
        passed.update(controls())
    print("Verified", len(passed), "options")
    if args.manual:
        section = args.manual.read_text().split("Git, Bazaar")[0]
        names = set(re.findall(r"^ +(?:-\S+, )?--([\w-]+)", section, re.MULTILINE))
        assert len(names) == 91 and passed <= names
        print("No automated check:", ", ".join(sorted(names - passed - gaps.keys())))
    if gaps:
        raise SystemExit(f"Unconfirmed effects: {gaps}")
