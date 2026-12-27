#!/usr/bin/env python3
"""Compare Pigeon against current Wren and sibling bytecode VMs.

Scripts come from Pigeon's test/benchmark (*.pg, *.lua, *.py, *.rb) and
Wren's test/benchmark (*.wren). Each trial is a fresh process. The script
under test times itself and prints `elapsed: <seconds>`. We keep the best
of N trials (default 10), matching Wren/Pigeon's historical harness.

Example:

  python3 bench/run_vm_compare.py \\
      --pigeon-test /tmp/vm-bench/pigeon-rel/bin/pigeon_test \\
      --wren-test /tmp/vm-bench/wren/bin/wren_test \\
      --pigeon-src /path/to/Pigeon \\
      --wren-src /tmp/vm-bench/wren \\
      --markdown /tmp/vm-bench/vm.md --json /tmp/vm-bench/vm.json
"""
from __future__ import annotations

import argparse
import json
import math
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

NUM_TRIALS = 10

# Expected stdout plus an elapsed line. Copied from Pigeon util/benchmark.py.
BENCHMARKS = [
    ("api_call", "true"),
    ("api_foreign_method", "100000000"),
    (
        "binary_trees",
        """stretch tree of depth 13 check: -1
8192 trees of depth 4 check: -8192
2048 trees of depth 6 check: -2048
512 trees of depth 8 check: -512
128 trees of depth 10 check: -128
32 trees of depth 12 check: -32
long lived tree of depth 12 check: -1""",
    ),
    (
        "binary_trees_gc",
        """stretch tree of depth 13 check: -1
8192 trees of depth 4 check: -8192
2048 trees of depth 6 check: -2048
512 trees of depth 8 check: -512
128 trees of depth 10 check: -128
32 trees of depth 12 check: -32
long lived tree of depth 12 check: -1""",
    ),
    ("delta_blue", "14065400"),
    (
        "fib",
        """317811
317811
317811
317811
317811""",
    ),
    ("fibers", "4999950000"),
    ("for", "499999500000"),
    (
        "method_call",
        """true
false""",
    ),
    ("map_numeric", "2000001000000"),
    ("map_string", "12799920000"),
    ("string_equals", "3000000"),
]


def elapsed_re(body: str) -> re.Pattern[str]:
    return re.compile(body + r"\n" + r"elapsed: (\d+\.\d+)", re.MULTILINE)


def score(time: float) -> float:
    return 1000.0 / time


def stddev(times: list[float]) -> float:
    mean = sum(times) / len(times)
    return math.sqrt(sum((t - mean) ** 2 for t in times) / len(times))


def which(cmd: str) -> str | None:
    return shutil.which(cmd)


class Language:
    def __init__(self, name: str, argv: list[str], ext: str, script_dir: Path):
        self.name = name
        self.argv = argv
        self.ext = ext
        self.script_dir = script_dir

    def script(self, bench: str) -> Path:
        return self.script_dir / f"{bench}{self.ext}"

    def available(self) -> bool:
        exe = self.argv[0] if self.argv else ""
        return bool(exe) and (Path(exe).exists() or shutil.which(exe) is not None)


def run_trial(lang: Language, bench: str, pattern: re.Pattern[str]) -> float | None:
    path = lang.script(bench)
    # Foreign Benchmark.* methods bind by module name. Absolute paths become
    # the module name and miss the harness; run from the language repo root.
    cwd = None
    arg = str(path)
    repo = lang.script_dir.parent.parent
    try:
        arg = str(path.relative_to(repo))
        cwd = str(repo)
    except ValueError:
        pass
    try:
        out = subprocess.check_output(
            lang.argv + [arg],
            universal_newlines=True,
            stderr=subprocess.STDOUT,
            cwd=cwd,
        )
    except FileNotFoundError:
        print(f"  missing interpreter: {lang.argv[0]}", file=sys.stderr)
        return None
    except subprocess.CalledProcessError as exc:
        print(f"  {lang.name} {bench} failed:\n{exc.output}", file=sys.stderr)
        return None
    match = pattern.match(out)
    if not match:
        print(f"  {lang.name} {bench} unexpected output:\n{out}", file=sys.stderr)
        return None
    return float(match.group(1))


def run_language(
    lang: Language,
    bench: str,
    pattern: re.Pattern[str],
    trials: int,
) -> dict | None:
    path = lang.script(bench)
    if not path.exists():
        print(f"{bench:18} {lang.name:16} no {path.name}")
        return None
    if not lang.available():
        print(f"{bench:18} {lang.name:16} interpreter missing")
        return None
    print(f"{bench:18} {lang.name:16}", end=" ", flush=True)
    times: list[float] = []
    for _ in range(trials):
        t = run_trial(lang, bench, pattern)
        if t is None:
            print("FAIL")
            return None
        times.append(t)
        print(".", end="", flush=True)
    best = min(times)
    print(f"  {best:7.4f}s  σ={stddev(times):.4f}")
    return {
        "times": times,
        "best": best,
        "stddev": stddev(times),
        "score": score(best),
    }


def languages_from_args(args: argparse.Namespace) -> list[Language]:
    pigeon_bench = Path(args.pigeon_src) / "test" / "benchmark"
    wren_bench = Path(args.wren_src) / "test" / "benchmark"
    langs = [
        Language("pigeon", [args.pigeon_test], ".pg", pigeon_bench),
        Language("wren", [args.wren_test], ".wren", wren_bench),
        Language("lua", [args.lua], ".lua", pigeon_bench),
        Language("luajit (-joff)", [args.luajit, "-joff"], ".lua", pigeon_bench),
        Language("luajit", [args.luajit], ".lua", pigeon_bench),
        Language("python3", [args.python], ".py", pigeon_bench),
        Language("ruby", [args.ruby], ".rb", pigeon_bench),
    ]
    if args.language:
        wanted = set(args.language)
        langs = [l for l in langs if l.name in wanted]
    return langs


def markdown_table(bench: str, results: dict[str, dict]) -> str:
    rows = sorted(results.items(), key=lambda kv: kv[1]["best"])
    fastest = rows[0][1]["best"]
    pigeon = results.get("pigeon", {}).get("best")
    lines = [
        f"### {bench}",
        "",
        "| Runtime | Best (s) | vs fastest | vs pigeon | σ |",
        "| --- | ---: | ---: | ---: | ---: |",
    ]
    for name, r in rows:
        vs_fast = r["best"] / fastest
        vs_p = (r["best"] / pigeon) if pigeon else float("nan")
        lines.append(
            f"| {name} | {r['best']:.4f} | {vs_fast:.2f}× | {vs_p:.2f}× | {r['stddev']:.4f} |"
        )
    lines.append("")
    return "\n".join(lines)


def html_chart(bench: str, title: str, results: dict[str, dict]) -> str:
    if not results:
        return ""
    highest = max(r["best"] for r in results.values())
    order = sorted(results.items(), key=lambda kv: kv[1]["best"])
    lines = [f"<h3>{title}</h3>", '<table class="chart">']
    for name, r in order:
        width = int(round(100 * r["best"] / highest))
        css = "chart-bar pigeon" if name == "pigeon" else "chart-bar"
        lines.append("  <tr>")
        lines.append(
            f'    <th>{name}</th><td><div class="{css}" '
            f'style="width: {width}%;">{r["best"]:.2f}s&nbsp;</div></td>'
        )
        lines.append("  </tr>")
    lines.append("</table>")
    return "\n".join(lines)


def parse_args() -> argparse.Namespace:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--pigeon-test", required=True)
    p.add_argument("--wren-test", required=True)
    p.add_argument("--pigeon-src", required=True)
    p.add_argument("--wren-src", required=True)
    p.add_argument("--lua", default=which("lua") or "lua")
    p.add_argument("--luajit", default=which("luajit") or "luajit")
    p.add_argument("--python", default=sys.executable)
    p.add_argument("--ruby", default=which("ruby") or "ruby")
    p.add_argument("--trials", type=int, default=NUM_TRIALS)
    p.add_argument("--benchmark", default="all")
    p.add_argument("-l", "--language", action="append")
    p.add_argument("--json")
    p.add_argument("--markdown")
    p.add_argument("--html")
    return p.parse_args()


def main() -> int:
    args = parse_args()
    langs = languages_from_args(args)
    all_results: dict[str, dict[str, dict]] = {}
    md_parts: list[str] = []
    html_parts: list[str] = []
    titles = {
        "method_call": "Method Call",
        "delta_blue": "DeltaBlue",
        "binary_trees": "Binary Trees",
        "fib": "Recursive Fibonacci",
    }

    for name, body in BENCHMARKS:
        if args.benchmark not in ("all", name):
            continue
        pattern = elapsed_re(body)
        bench_results: dict[str, dict] = {}
        for lang in langs:
            result = run_language(lang, name, pattern, args.trials)
            if result:
                bench_results[lang.name] = result
        all_results[name] = bench_results
        if bench_results:
            md_parts.append(markdown_table(name, bench_results))
            if name in titles:
                html_parts.append(html_chart(name, titles[name], bench_results))

    payload = {
        "trials": args.trials,
        "pigeon_test": args.pigeon_test,
        "wren_test": args.wren_test,
        "results": all_results,
    }
    if args.json:
        Path(args.json).write_text(json.dumps(payload, indent=2) + "\n")
        print(f"wrote {args.json}")
    if args.markdown:
        Path(args.markdown).write_text("\n".join(md_parts) + "\n")
        print(f"wrote {args.markdown}")
    if args.html:
        Path(args.html).write_text("\n".join(html_parts) + "\n")
        print(f"wrote {args.html}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
