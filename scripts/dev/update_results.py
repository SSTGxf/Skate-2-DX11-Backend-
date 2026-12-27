#!/usr/bin/env python3
"""Publishes the results of test runs of the game: docs/results and the table in README.md.

Add a run (the log is needed, the statistics are optional):
  python scripts/dev/update_results.py add --log logs/skate2_010.log \
      --stats logs/performance/gpu-20261227-165815-313d4c.json --build 538262f \
      --note "What was seen"
The .csv beside the .json is added too. Names of audio devices and folders of the user are
removed. Without arguments, the table is made again from docs/results/runs.json.
"""

import argparse
import csv
import gzip
import json
import re
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RESULTS = ROOT / "docs" / "results"
RUNS = RESULTS / "runs.json"
BEGIN, END = "<!-- results:begin -->", "<!-- results:end -->"
# Frames with this many draws are considered to be gameplay: menus have about 1,200.
GAMEPLAY_DRAWS = 3500


def redact(text):
    text = re.sub(r"(audio endpoint )'[^']*'", r"\1'(removed)'", text)
    return re.sub(r"(?i)([a-z]:\\users\\)[^\\\s'\"]+", r"\1(removed)", text)


def collapse(text):
    """Keeps the first of many similar lines in a row, such as errors of each draw."""
    lines, last, repeated = [], None, 0
    for line in text.splitlines() + [None]:
        kind = None if line is None else re.sub(r"^\[[^\]]*\]|[0-9A-Fa-f]*[0-9][0-9A-Fa-f]*", "", line)
        if kind == last and line is not None:
            repeated += 1
            if repeated < 5:
                lines.append(line)
            continue
        if repeated >= 5:
            lines.append(f"({repeated - 4} more similar lines removed)")
        last, repeated = kind, 0
        if line is not None:
            lines.append(line)
    return "\n".join(lines) + "\n"


def low_1_percent(times):
    slowest = sorted(times)[-max(len(times) // 100, 1):]
    return 1000.0 * len(slowest) / sum(slowest)


def read_log(text):
    def find(pattern, default=None):
        match = re.search(pattern, text)
        return match.group(1) if match else default

    return {
        "date": find(r"\[(\d{4}-\d\d-\d\d \d\d:\d\d)"),
        "gpu": find(r"DXGI adapter: (.*?) \(vendor"),
        "api": "DX11" if "graphics backend 'd3d11'" in text else "DX12",
        "mode": find(r"Skate 2 frame-rate mode: (\S+)"),
        "scale": find(r"draw_resolution_scale_x=(\d)", "1"),
        "clean_exit": "Execution complete" in text,
        "gpu_errors": len(re.findall(r"\[error\] \[gpu\]", text)),
    }


def add(arguments):
    text = collapse(redact(Path(arguments.log).read_text(encoding="utf-8", errors="replace")))
    run = read_log(text)
    name = re.sub(r"[^0-9]", "", run["date"])
    name = f"{name[:8]}-{name[8:]}-{run['api'].lower()}"
    start = re.search(r"\d\d:\d\d:(\d\d)", text).group(1)
    if any(r["name"] == name and r.get("second", start) != start for r in load()):
        name += "-" + start
    run["second"] = start
    run.update(name=name, build=arguments.build, note=arguments.note)
    RESULTS.mkdir(parents=True, exist_ok=True)
    (RESULTS / f"{name}.log").write_text(text, encoding="utf-8", newline="\n")
    if arguments.stats:
        stats = Path(arguments.stats)
        summary = json.loads(stats.read_text(encoding="utf-8"))
        shutil.copyfile(stats, RESULTS / f"{name}.json")
        frames = summary["guest_frame_time"]
        run["average_fps"] = frames["average_fps"]
        run["low_1_percent_fps"] = frames["low_1_percent_fps"]
        run["failed_draws"] = summary["totals"]["failed_draws"]
        table = stats.with_suffix(".csv")
        if table.is_file():
            with open(table, "rb") as source, open(RESULTS / f"{name}.csv.gz", "wb") as target:
                # Without the time and the name, for the same bytes each time.
                with gzip.GzipFile("", "wb", 9, target, 0) as compressed:
                    shutil.copyfileobj(source, compressed)
            with open(table, newline="") as source:
                times = [float(row["frame_ms"]) for row in csv.DictReader(source)
                         if int(row["draws"]) > GAMEPLAY_DRAWS]
            if len(times) >= 300:
                run["gameplay_fps"] = 1000.0 * len(times) / sum(times)
                run["gameplay_low_1_percent_fps"] = low_1_percent(times)
    runs = [r for r in load() if r["name"] != name] + [run]
    runs.sort(key=lambda r: r["name"])
    RUNS.write_text(json.dumps(runs, indent=2, ensure_ascii=False) + "\n", encoding="utf-8",
                    newline="\n")


def load():
    return json.loads(RUNS.read_text(encoding="utf-8")) if RUNS.is_file() else []


def make_table():
    lines = ["| Run | GPU | API, scale, mode | Average FPS | Gameplay FPS (1% low) | Build | Notes | Files |",
             "| --- | --- | --- | --- | --- | --- | --- | --- |"]
    for run in reversed(load()):
        name = run["name"]
        average = f"{run['average_fps']:.1f}" if "average_fps" in run else "not recorded"
        gameplay = "-"
        if "gameplay_fps" in run:
            gameplay = f"**{run['gameplay_fps']:.1f}** ({run['gameplay_low_1_percent_fps']:.1f})"
        files = [f"[{label}](docs/results/{name}{suffix})" for label, suffix in
                 (("log", ".log"), ("stats", ".json"), ("frames", ".csv.gz"))
                 if (RESULTS / f"{name}{suffix}").is_file()]
        gpu = re.sub(r"^(AMD Radeon|NVIDIA GeForce) ", "", run["gpu"])
        mode = {"60": "60 FPS", "original": "30 FPS"}.get(run["mode"], run["mode"])
        lines.append(f"| {run['date']} | {gpu} | {run['api']}, {run['scale']}×, {mode} | {average} | "
                     f"{gameplay} | {run['build']} | {run['note']} | {', '.join(files)} |")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser()
    commands = parser.add_subparsers(dest="command")
    add_parser = commands.add_parser("add")
    add_parser.add_argument("--log", required=True)
    add_parser.add_argument("--stats")
    add_parser.add_argument("--build", required=True)
    add_parser.add_argument("--note", default="")
    arguments = parser.parse_args()
    if arguments.command == "add":
        add(arguments)
    readme = ROOT / "README.md"
    data = readme.read_bytes().decode("utf-8")
    newline = "\r\n" if "\r\n" in data else "\n"
    data = data.replace("\r\n", "\n")
    if BEGIN not in data or END not in data:
        sys.exit("README.md has no place for the results")
    head, rest = data.split(BEGIN, 1)
    tail = rest.split(END, 1)[1]
    data = f"{head}{BEGIN}\n{make_table()}\n{END}{tail}"
    readme.write_bytes(data.replace("\n", newline).encode("utf-8"))


if __name__ == "__main__":
    main()
