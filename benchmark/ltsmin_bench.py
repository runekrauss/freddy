#!/usr/bin/env python3
"""Benchmark FrEDDY through LTSmin and fail on performance regressions.

LTSmin reaches FrEDDY through MetaDD: LTSmin's symbolic tools take
--vset=metadd, and MetaDD uses FrEDDY when METADD_BACKEND=freddy. This script
builds MetaDD and LTSmin against a FrEDDY source tree, runs AIGER circuits
through aiger2lts-sym and compares CPU time and peak memory with an earlier
run.

Commands:
  build    clone or update MetaDD and LTSmin and build them against FrEDDY
  run      run the circuits and write a results file
  compare  compare a results file with a baseline
  check    build, run and compare with the previous run in one go
  ab       build and run a base commit and this tree side by side, compare
           them (what CI uses: both run on the same machine)

Exit codes: 0 pass, 1 regression or wrong result, 2 setup or usage error.
Needs only the Python standard library; Linux only (wait4, /proc).
"""
from __future__ import annotations

import argparse
import json
import math
import os
import platform
import re
import shutil
import statistics
import subprocess
import sys
import tempfile
import threading
import time
from datetime import datetime, timezone
from pathlib import Path

FORMAT = 1
FREDDY_ROOT = Path(__file__).resolve().parent.parent
DEFAULT_WORK_DIR = Path(os.environ.get("XDG_CACHE_HOME") or Path.home() / ".cache") / "freddy-ltsmin-bench"
DEFAULT_METADD_REPO = "git@github.com:totalwert/MetaDD.git"
DEFAULT_LTSMIN_REPO = "git@github.com:totalwert/ltsmin.git"
# Circuits from the HWMCC'11 benchmark set, kept next to this script.
DEFAULT_CIRCUIT_DIR = Path(__file__).resolve().parent / "circuits"
DEFAULT_CIRCUITS = ["eijks208o", "pdtvisrethersqo4", "pdtvisvending01"]

# The settings LTSmin's MetaDD benchmarks give FrEDDY with GC and reordering
# off (contrib/metadd_ltsmin_bench.py, --features off), FrEDDY's fastest mode:
# its reordering is slow, and GC slows it down too. FrEDDY has no GC switch;
# it collects once its heap estimate passes heap_mem_limit, so a limit it
# never reaches (1 PiB) turns GC off. utable_size_hint is left to MetaDD
# (2500): it is a minimum per variable, not a global budget. A missing file
# would leave MetaDD's own defaults, among them a 400 KB heap limit that makes
# FrEDDY collect almost constantly.
DEFAULT_FREDDY_CONFIG = {
    "cache_size_hint": "131072",
    "init_var_cap": "100",
    "heap_mem_limit": str(1 << 50),
    "reordering": "false",
}

STATES_RE = re.compile(r"state space has ([0-9.eE+-]+) states")
REACH_RE = re.compile(r"reachability took ([\d.]+) real ([\d.]+) user ([\d.]+) sys")
ACTIVITY_RE = re.compile(r"(\d+) reordering\(s\), (\d+) collection\(s\)")


class SetupError(Exception):
    """A problem that says nothing about FrEDDY's performance (exit code 2)."""


def log(msg: str) -> None:
    print(msg, file=sys.stderr, flush=True)


def sh(cmd: list, cwd: Path | None = None) -> None:
    cmd = [str(c) for c in cmd]
    log("+ " + " ".join(cmd))
    code = subprocess.run(cmd, cwd=cwd).returncode
    if code != 0:
        raise SetupError(f"exit code {code}: {' '.join(cmd)}")


def git_out(repo: Path, *args: str) -> str | None:
    r = subprocess.run(["git", "-C", str(repo), *args], text=True, capture_output=True)
    return r.stdout.strip() if r.returncode == 0 else None


def read_json(path: Path) -> dict:
    try:
        return json.loads(Path(path).read_text())
    except (OSError, ValueError) as e:
        raise SetupError(f"cannot read {path}: {e}") from e


def write_json(path: Path, data: dict) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, indent=2) + "\n")


# ---------------------------------------------------------------- build ---

def checkout(repo: str, ref: str, dest: Path) -> str:
    """Clone or update repo into dest, check out ref detached, return the commit."""
    if Path(repo).expanduser().is_dir():
        repo = str(Path(repo).expanduser().resolve())
    if not (dest / ".git").exists():
        dest.parent.mkdir(parents=True, exist_ok=True)
        sh(["git", "clone", "--quiet", "--no-checkout", repo, dest])
    else:
        sh(["git", "-C", dest, "remote", "set-url", "origin", repo])
    # Fetching the ref by name covers branches, tags, HEAD and (on GitHub)
    # full commit ids; anything else must already be in the fetched history.
    if subprocess.run(["git", "-C", str(dest), "fetch", "--quiet", "--tags", "origin", ref]).returncode == 0:
        target = "FETCH_HEAD"
    else:
        sh(["git", "-C", dest, "fetch", "--quiet", "--tags", "origin"])
        target = ref
    sh(["git", "-C", dest, "checkout", "--quiet", "--force", "--detach", target])
    return git_out(dest, "rev-parse", "HEAD")


def build_metadd(src: Path, freddy: Path, jobs: int) -> None:
    build = src / "build"
    # A FrEDDY copy MetaDD once downloaded itself. LTSmin's configure puts it
    # on the include path, so if it were left here, LTSmin could compile
    # against it instead of the tree under test.
    shutil.rmtree(build / "_deps" / "freddy-src", ignore_errors=True)
    # FETCHCONTENT_SOURCE_DIR_FREDDY makes MetaDD use this tree instead of the
    # FrEDDY commit its CMakeLists.txt pins.
    sh(["cmake", "-S", src, "-B", build, "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_TESTING=OFF",
        f"-DFETCHCONTENT_SOURCE_DIR_FREDDY={freddy}"])
    sh(["cmake", "--build", build, "--parallel", str(jobs)])


def build_ltsmin(src: Path, metadd: Path, freddy: Path, jobs: int) -> Path:
    # ltl2ba is not optional: configure.ac includes it with AC_CONFIG_SUBDIRS.
    sh(["git", "-C", src, "submodule", "update", "--init", "--quiet", "ltl2ba"])
    if not (src / "configure").exists():
        sh(["./ltsminreconf"], cwd=src)
    # LTSmin's configure expects FrEDDY's headers where MetaDD downloads them
    # (build/_deps/freddy-src), which the source override leaves empty.
    # --without-spins: configure enables the SpinS front end wherever Java and
    # Ant are installed, as on GitHub's runners, and then needs the spins
    # submodule, which the benchmark does not check out.
    options = [f"--with-metadd-dir={metadd}", f"CPPFLAGS=-I{freddy / 'include'}", "--without-spins"]
    status = src / "config.status"
    if not status.exists() or not all(o in status.read_text(errors="replace") for o in options):
        sh(["./configure", *options], cwd=src)
    binary = src / "src" / "pins2lts-sym" / "aiger2lts-sym"
    # vset_metadd.cpp includes FrEDDY's headers through MetaDD, so its object
    # holds FrEDDY template code too. make does not recompile it when only
    # CPPFLAGS change (another --freddy-dir), and the linker would then mix two
    # FrEDDY versions; recompile it every time. libMetaDD.a, the other FrEDDY
    # code, reaches the binary through -lMetaDD, which make does not track
    # either, so relink the binary every time too.
    vset = src / "src" / "vset-lib"
    for stale in [*vset.glob("libvset_la-vset_metadd.*o"), vset / "libvset.la", binary]:
        stale.unlink(missing_ok=True)
    sh(["make", f"-j{jobs}"], cwd=src)
    if not binary.exists():
        raise SetupError(f"LTSmin built, but {binary} is missing")
    return binary


def freddy_info(freddy: Path) -> dict:
    return {
        "dir": str(freddy),
        "commit": git_out(freddy, "rev-parse", "HEAD"),
        "subject": git_out(freddy, "log", "-1", "--format=%s"),
        # Modified tracked files: the run did not measure the commit alone.
        "dirty": bool(git_out(freddy, "status", "--porcelain", "--untracked-files=no")),
    }


def do_build(a: argparse.Namespace, freddy_dir: str | Path | None = None) -> dict:
    work = Path(a.work_dir).expanduser().resolve()
    freddy = Path(freddy_dir or a.freddy_dir).expanduser().resolve()
    if not (freddy / "include" / "freddy").is_dir():
        raise SetupError(f"{freddy} is not a FrEDDY source tree")
    metadd_dir, ltsmin_dir = work / "metadd", work / "ltsmin"
    metadd_commit = checkout(a.metadd_repo, a.metadd_ref, metadd_dir)
    ltsmin_commit = checkout(a.ltsmin_repo, a.ltsmin_ref, ltsmin_dir)
    build_metadd(metadd_dir, freddy, a.jobs)
    binary = build_ltsmin(ltsmin_dir, metadd_dir, freddy, a.jobs)
    compiler = subprocess.run(["c++", "--version"], text=True, capture_output=True).stdout.splitlines()
    info = {
        "freddy": freddy_info(freddy),
        "metadd": {"repo": a.metadd_repo, "commit": metadd_commit},
        "ltsmin": {"repo": a.ltsmin_repo, "commit": ltsmin_commit},
        "compiler": compiler[0] if compiler else None,
        "ltsmin_bin": str(binary),
    }
    write_json(work / "build.json", info)
    log(f"Built aiger2lts-sym against FrEDDY {info['freddy']['commit'][:10]}"
        f"{' (modified)' if info['freddy']['dirty'] else ''}: {binary}")
    return info


def load_build(work_dir: str) -> dict:
    path = Path(work_dir).expanduser() / "build.json"
    if not path.exists():
        raise SetupError(f"no build found ({path} missing); run the build command first")
    return read_json(path)


# ------------------------------------------------------------------ run ---

def machine_info() -> dict:
    model = None
    try:
        with open("/proc/cpuinfo") as f:
            for line in f:
                if line.startswith("model name"):
                    model = line.split(":", 1)[1].strip()
                    break
    except OSError:
        pass
    return {
        "cpu_model": model or platform.processor() or "unknown",
        "cpus": os.cpu_count(),
        "os": f"{platform.system()} {platform.release()}",
    }


def resolve_circuits(names: list[str] | None, circuit_dir: str | None) -> dict[str, Path]:
    """Map circuit name to file. Entries are files, directories or bare names."""
    base = Path(circuit_dir).expanduser() if circuit_dir else None
    out: dict[str, Path] = {}
    for entry in names or DEFAULT_CIRCUITS:
        p = Path(entry).expanduser()
        if p.is_dir():
            files = sorted(f for f in p.iterdir() if f.suffix in (".aig", ".aag"))
            if not files:
                raise SetupError(f"no .aig/.aag files in {p}")
        elif p.is_file():
            files = [p]
        else:
            if base is None:
                raise SetupError(f"circuit {entry!r} not found; give a path or --circuit-dir")
            files = [f for f in (base / f"{entry}.aig", base / f"{entry}.aag", base / entry) if f.is_file()][:1]
            if not files:
                raise SetupError(f"circuit {entry!r} not found in {base}")
        for f in files:
            out[f.stem] = f.resolve()
    return out


def lace_args(binary: Path) -> list[str]:
    # With Sylvan support, LTSmin starts one Lace worker per core even for
    # --vset=metadd; idle workers would add to the measured CPU time.
    r = subprocess.run([str(binary), "--help"], text=True, capture_output=True, timeout=60)
    return ["--lace-workers=1"] if "--lace-workers" in r.stdout + r.stderr else []


def run_one(binary: Path, circuit: Path, config: dict, extra: list[str],
            timeout: float, cpu: int | None) -> dict:
    with tempfile.TemporaryDirectory(prefix="freddy-bench-") as d:
        # MetaDD reads FrEDDY's settings from ./config/freddy.conf.
        (Path(d) / "config").mkdir()
        (Path(d) / "config" / "freddy.conf").write_text("".join(f"{k}={v}\n" for k, v in config.items()))
        env = {**os.environ, "METADD_BACKEND": "freddy"}
        cmd = [str(binary), "--vset=metadd", *extra, str(circuit)]
        pin = (lambda: os.sched_setaffinity(0, {cpu})) if cpu is not None else None
        start = time.monotonic()
        proc = subprocess.Popen(cmd, cwd=d, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, errors="replace", preexec_fn=pin)
        timed_out = threading.Event()

        def kill() -> None:
            timed_out.set()
            proc.kill()

        timer = threading.Timer(timeout, kill)
        timer.start()
        try:
            output = proc.stdout.read()
            _, status, usage = os.wait4(proc.pid, 0)
        finally:
            timer.cancel()
        wall = time.monotonic() - start
    code = os.waitstatus_to_exitcode(status)
    proc.returncode = code  # reaped by wait4 above
    states = STATES_RE.search(output)
    reach = REACH_RE.search(output)
    activity = ACTIVITY_RE.search(output)
    if timed_out.is_set():
        result = "timeout"
    elif code != 0:
        result = f"exit {code}" if code > 0 else f"signal {-code}"
    elif not states:
        result = "no result"
    else:
        result = "ok"
    run = {
        "status": result,
        "cpu_s": round(usage.ru_utime + usage.ru_stime, 3),
        "user_s": round(usage.ru_utime, 3),
        "sys_s": round(usage.ru_stime, 3),
        "wall_s": round(wall, 3),
        "max_rss_kb": usage.ru_maxrss,
        "states": states.group(1) if states else None,
        "reach_cpu_s": round(float(reach.group(2)) + float(reach.group(3)), 3) if reach else None,
        "reorderings": int(activity.group(1)) if activity else None,
        "collections": int(activity.group(2)) if activity else None,
    }
    if result != "ok":
        run["output_tail"] = output.splitlines()[-20:]
    return run


def summarize(runs: list[dict]) -> dict:
    ok = [r for r in runs if r["status"] == "ok"]
    if len(ok) != len(runs):
        return {"status": next(r["status"] for r in runs if r["status"] != "ok")}
    if len({r["states"] for r in ok}) > 1:
        return {"status": "inconsistent states"}
    cpu = [r["cpu_s"] for r in ok]
    return {
        "status": "ok",
        "states": ok[0]["states"],
        "cpu_median": statistics.median(cpu),
        "cpu_min": min(cpu),
        "cpu_max": max(cpu),
        "rss_median_kb": statistics.median(r["max_rss_kb"] for r in ok),
        "wall_median": statistics.median(r["wall_s"] for r in ok),
    }


def parse_config(pairs: list[str] | None) -> dict:
    config = dict(DEFAULT_FREDDY_CONFIG)
    for pair in pairs or []:
        key, sep, value = pair.partition("=")
        if not sep or not key:
            raise SetupError(f"--config expects KEY=VALUE, got {pair!r}")
        config[key.strip()] = value.strip()
    return config


def run_suite(a: argparse.Namespace, entries: list[tuple[str, Path, dict | None]]) -> dict[str, dict]:
    """Run every circuit with each (label, binary, build info); results per label.

    The runs are interleaved: each round runs every circuit once with every
    binary, so slow drift on the machine (thermals, other load) spreads over
    all circuits and binaries instead of hitting one.
    """
    if a.cpu is not None and a.cpu not in os.sched_getaffinity(0):
        raise SetupError(f"CPU {a.cpu} is not available to this process")
    circuits = resolve_circuits(a.circuits, a.circuit_dir)
    config = parse_config(a.config)
    suite = []
    for label, binary, build in entries:
        if not os.access(binary, os.X_OK):
            raise SetupError(f"{binary} is not an executable")
        extra = lace_args(binary)
        results = {
            "format": FORMAT,
            "created": datetime.now(timezone.utc).isoformat(timespec="seconds"),
            "machine": machine_info(),
            "build": build or {"ltsmin_bin": str(binary)},
            "settings": {
                "freddy_config": config,
                "ltsmin_args": ["--vset=metadd", *extra],
                "repetitions": a.repetitions,
                "warmup": a.warmup,
                "timeout_s": a.timeout,
                "cpu": a.cpu,
            },
            "circuits": {name: {"path": str(path), "runs": []} for name, path in circuits.items()},
        }
        suite.append((label, binary, extra, results))

    rounds = a.warmup + a.repetitions
    total, done = rounds * len(circuits) * len(suite), 0
    failed: set[tuple[str, str]] = set()
    for rnd in range(rounds):
        warm = rnd < a.warmup
        for name, path in circuits.items():
            for label, binary, extra, results in suite:
                done += 1
                # One crash or timeout already decides the circuit; repeating
                # it would only spend up to --timeout per round.
                if (label, name) in failed:
                    continue
                run = run_one(binary, path, config, extra, a.timeout, a.cpu)
                which = "warm-up" if warm else f"run {rnd - a.warmup + 1}/{a.repetitions}"
                log(f"[{done}/{total}] {f'{label}: ' if label else ''}{name} {which}: {run['status']}, "
                    f"CPU {run['cpu_s']:.2f} s, peak {run['max_rss_kb'] / 1024:.0f} MiB")
                if run["status"] != "ok":
                    failed.add((label, name))
                # A failed warm-up still counts: there will be no other run.
                if not warm or run["status"] != "ok":
                    results["circuits"][name]["runs"].append(run)
    out = {}
    for label, _, _, results in suite:
        for entry in results["circuits"].values():
            entry["summary"] = summarize(entry["runs"])
        out[label] = results
    return out


def do_run(a: argparse.Namespace, build: dict | None) -> dict:
    if a.ltsmin_bin:
        binary = Path(a.ltsmin_bin).expanduser().resolve()
    elif build:
        binary = Path(build["ltsmin_bin"])
    else:
        raise SetupError("no LTSmin binary: run the build command or pass --ltsmin-bin")
    return run_suite(a, [("", binary, build)])[""]


# -------------------------------------------------------------- compare ---

def geomean(values: list[float]) -> float | None:
    return math.exp(sum(math.log(v) for v in values) / len(values)) if values else None


def change(ratio: float | None) -> str:
    return "-" if ratio is None else f"{(ratio - 1) * 100:+.1f}%"


def same_states(a: str, b: str) -> bool:
    try:
        return math.isclose(float(a), float(b), rel_tol=1e-9)
    except (TypeError, ValueError):
        return a == b


def compare(base: dict, cur: dict, a: argparse.Namespace) -> dict:
    for name, data in (("baseline", base), ("current run", cur)):
        if data.get("format") != FORMAT:
            raise SetupError(f"{name} has results format {data.get('format')}, expected {FORMAT}")
    for key in ("freddy_config", "ltsmin_args"):
        if base["settings"].get(key) != cur["settings"].get(key):
            raise SetupError(f"baseline and current run differ in {key}: "
                             f"{base['settings'].get(key)} vs {cur['settings'].get(key)}")
    missing = [n for n in base["circuits"] if n not in cur["circuits"]]
    if missing:
        raise SetupError(f"circuits from the baseline missing in this run: {', '.join(missing)}")

    failures, warnings, rows = [], [], []
    if base["machine"]["cpu_model"] != cur["machine"]["cpu_model"]:
        warnings.append(f"the baseline ran on {base['machine']['cpu_model']}, this run on "
                        f"{cur['machine']['cpu_model']}; CPU times from different processors "
                        "are not comparable")
    for part, label in (("metadd", "MetaDD"), ("ltsmin", "LTSmin")):
        old = base["build"].get(part, {}).get("commit")
        new = cur["build"].get(part, {}).get("commit")
        if old and new and old != new:
            warnings.append(f"{label} changed since the baseline ({old[:10]} -> {new[:10]}); "
                            "differences need not come from FrEDDY")
    if cur["build"].get("freddy", {}).get("dirty"):
        warnings.append("FrEDDY had uncommitted changes in this run")

    cpu_limit, mem_limit = 1 + a.cpu_threshold / 100, 1 + a.mem_threshold / 100
    cpu_ratios, mem_ratios, compared = [], [], 0
    for name, b_entry in base["circuits"].items():
        b, c = b_entry["summary"], cur["circuits"][name]["summary"]
        row = {"circuit": name, "base": b, "cur": c, "cpu_ratio": None, "mem_ratio": None, "note": ""}
        rows.append(row)
        if b["status"] != "ok":
            row["note"] = f"baseline {b['status']}; not compared"
            continue
        if c["status"] != "ok":
            row["note"] = c["status"]
            failures.append(f"{name}: {c['status']}, while the baseline finished")
            continue
        compared += 1
        if not same_states(b["states"], c["states"]):
            row["note"] = "wrong state count"
            failures.append(f"{name}: {c['states']} states, the baseline found {b['states']}")
        row["cpu_ratio"] = c["cpu_median"] / b["cpu_median"] if b["cpu_median"] > 0 else None
        row["mem_ratio"] = c["rss_median_kb"] / b["rss_median_kb"]
        mem_ratios.append(row["mem_ratio"])
        gated = row["cpu_ratio"] is not None and b["cpu_median"] >= a.min_cpu
        if gated:
            cpu_ratios.append(row["cpu_ratio"])
        elif row["cpu_ratio"] is not None and row["cpu_ratio"] > cpu_limit \
                and c["cpu_median"] - b["cpu_median"] >= a.min_cpu:
            # Too short to average in, but slower by more than noise can explain.
            row["note"] = row["note"] or "short, but much slower"
            failures.append(f"{name}: CPU time {change(row['cpu_ratio'])} "
                            f"({b['cpu_median']:.2f} s -> {c['cpu_median']:.2f} s)")
        else:
            row["note"] = row["note"] or f"under {a.min_cpu:g} s; CPU time not averaged"
        if a.per_circuit:
            if gated and row["cpu_ratio"] > cpu_limit:
                failures.append(f"{name}: CPU time {change(row['cpu_ratio'])}, limit +{a.cpu_threshold:g}%")
            if row["mem_ratio"] > mem_limit:
                failures.append(f"{name}: peak memory {change(row['mem_ratio'])}, limit +{a.mem_threshold:g}%")

    cpu_all, mem_all = geomean(cpu_ratios), geomean(mem_ratios)
    if cpu_all is not None and cpu_all > cpu_limit:
        failures.append(f"CPU time {change(cpu_all)} over all circuits, limit +{a.cpu_threshold:g}%")
    if mem_all is not None and mem_all > mem_limit:
        failures.append(f"peak memory {change(mem_all)} over all circuits, limit +{a.mem_threshold:g}%")
    if cpu_all is None and compared:
        warnings.append("no circuit was long enough for the CPU time check (see --min-cpu)")
    return {"failures": failures, "warnings": warnings, "rows": rows, "cpu_all": cpu_all, "mem_all": mem_all}


def fmt_cpu(s: dict) -> str:
    return f"{s['cpu_median']:.2f} s" if s.get("status") == "ok" else s.get("status", "-")


def fmt_mem(s: dict) -> str:
    return f"{s['rss_median_kb'] / 1024:.0f} MiB" if s.get("status") == "ok" else "-"


def report(result: dict, a: argparse.Namespace, base: dict, cur: dict) -> int:
    passed = not result["failures"]
    header = ["circuit", "CPU before", "CPU now", "change", "memory before", "memory now", "change", "note"]
    table = [[r["circuit"], fmt_cpu(r["base"]), fmt_cpu(r["cur"]), change(r["cpu_ratio"]),
              fmt_mem(r["base"]), fmt_mem(r["cur"]), change(r["mem_ratio"]), r["note"]] for r in result["rows"]]
    table.append(["all (geometric mean)", "", "", change(result["cpu_all"]), "", "", change(result["mem_all"]), ""])
    widths = [max(len(str(row[i])) for row in [header, *table]) for i in range(len(header))]
    for row in [header, *table]:
        print("  ".join(str(v).ljust(w) for v, w in zip(row, widths)).rstrip())
    print()
    for w in result["warnings"]:
        print(f"warning: {w}")
    verdict = "PASS" if passed else "FAIL"
    limits = f"limits: CPU time +{a.cpu_threshold:g}%, peak memory +{a.mem_threshold:g}%"
    print(f"{verdict} ({limits})")
    for f in result["failures"]:
        print(f"  - {f}")

    if a.summary:
        freddy = cur["build"].get("freddy", {})
        old = base["build"].get("freddy", {})
        lines = [f"### FrEDDY LTSmin benchmark: {'✅ pass' if passed else '❌ fail'}", "",
                 f"FrEDDY `{(freddy.get('commit') or '?')[:10]}` against the baseline from "
                 f"`{(old.get('commit') or '?')[:10]}` ({base.get('created', '?')}), {limits}.", "",
                 "| " + " | ".join(header) + " |", "|" + "---|" * len(header)]
        lines += ["| " + " | ".join(str(v) for v in row) + " |" for row in table]
        lines += [""] + [f"- ⚠️ {w}" for w in result["warnings"]] + [f"- ❌ {f}" for f in result["failures"]] + [""]
        with open(a.summary, "a") as f:
            f.write("\n".join(lines) + "\n")
    return 0 if passed else 1


# ------------------------------------------------------------- commands ---

def cmd_build(a: argparse.Namespace) -> int:
    do_build(a)
    return 0


def cmd_run(a: argparse.Namespace) -> int:
    if a.build_info:
        # The binary was built elsewhere, e.g. copied to a benchmark machine.
        build = read_json(a.build_info)
        if a.ltsmin_bin:
            build["ltsmin_bin"] = str(Path(a.ltsmin_bin).expanduser().resolve())
    else:
        build = None if a.ltsmin_bin else load_build(a.work_dir)
    results = do_run(a, build)
    out = Path(a.output or Path(a.work_dir).expanduser() / "last-run.json")
    write_json(out, results)
    log(f"Results written to {out}")
    bad = [n for n, e in results["circuits"].items() if e["summary"]["status"] != "ok"]
    if bad:
        log(f"Not ok: {', '.join(bad)}")
    return 0


def cmd_compare(a: argparse.Namespace) -> int:
    base, cur = read_json(a.baseline), read_json(a.current)
    return report(compare(base, cur, a), a, base, cur)


def cmd_check(a: argparse.Namespace) -> int:
    work = Path(a.work_dir).expanduser()
    build = load_build(a.work_dir) if a.skip_build else do_build(a)
    results = do_run(a, build)
    out = Path(a.output or work / "last-run.json")
    write_json(out, results)
    log(f"Results written to {out}")
    baseline = Path(a.baseline or work / "baseline.json")
    if not baseline.exists():
        write_json(baseline, results)
        print(f"No baseline at {baseline} yet; saved this run as the baseline. Nothing to compare.")
        return 0
    base = read_json(baseline)
    code = report(compare(base, results, a), a, base, results)
    if code == 0 and a.update_baseline:
        write_json(baseline, results)
        log(f"Baseline updated: {baseline}")
    return code


def base_tree(freddy: Path, ref: str, dest: Path) -> Path:
    """Check out FrEDDY commit ref as a worktree of the repository at freddy."""
    commit = git_out(freddy, "rev-parse", "--verify", "--quiet", f"{ref}^{{commit}}")
    if not commit:
        raise SetupError(f"{ref!r} is not a commit in {freddy}")
    # A fresh worktree every time: one left over from an earlier run may
    # belong to another clone (a restored CI cache) and not work here.
    shutil.rmtree(dest, ignore_errors=True)
    sh(["git", "-C", freddy, "worktree", "prune"])
    sh(["git", "-C", freddy, "worktree", "add", "--quiet", "--force", "--detach", dest, commit])
    return dest


def cmd_ab(a: argparse.Namespace) -> int:
    if a.ltsmin_bin:
        raise SetupError("ab builds both binaries itself; --ltsmin-bin is not supported here")
    work = Path(a.work_dir).expanduser().resolve()
    out = Path(a.output_dir).expanduser().resolve() if a.output_dir else work / "ab"
    head_dir = Path(a.freddy_dir).expanduser().resolve()
    trees = {"base": base_tree(head_dir, a.base, work / "ab-base-src"), "head": head_dir}
    builds = {}
    for label, tree in trees.items():
        info = do_build(a, tree)
        # The next build overwrites the binary in the work directory.
        dest = out / label
        dest.mkdir(parents=True, exist_ok=True)
        shutil.copy2(info["ltsmin_bin"], dest / "aiger2lts-sym")
        info["ltsmin_bin"] = str(dest / "aiger2lts-sym")
        write_json(dest / "build.json", info)
        builds[label] = info
    results = run_suite(a, [(label, Path(info["ltsmin_bin"]), info) for label, info in builds.items()])
    for label, data in results.items():
        write_json(out / f"{label}.json", data)
    log(f"Results written to {out}/base.json and {out}/head.json")
    return report(compare(results["base"], results["head"], a), a, results["base"], results["head"])


def positive(kind):
    def parse(text: str):
        value = kind(text)
        if value <= 0:
            raise argparse.ArgumentTypeError(f"must be positive, got {text}")
        return value
    return parse


def main(argv: list[str] | None = None) -> int:
    work = argparse.ArgumentParser(add_help=False)
    work.add_argument("--work-dir", default=str(DEFAULT_WORK_DIR),
                      help="where MetaDD and LTSmin are cloned and built (default: %(default)s)")

    build = argparse.ArgumentParser(add_help=False)
    g = build.add_argument_group("build")
    g.add_argument("--freddy-dir", default=str(FREDDY_ROOT),
                   help="FrEDDY source tree to build against (default: this repository)")
    g.add_argument("--metadd-repo", default=os.environ.get("FREDDY_BENCH_METADD_REPO", DEFAULT_METADD_REPO),
                   help="MetaDD git URL or local path (env FREDDY_BENCH_METADD_REPO, default: %(default)s)")
    g.add_argument("--metadd-ref", default="HEAD", help="MetaDD branch, tag or commit (default: the remote's HEAD)")
    g.add_argument("--ltsmin-repo", default=os.environ.get("FREDDY_BENCH_LTSMIN_REPO", DEFAULT_LTSMIN_REPO),
                   help="LTSmin git URL or local path (env FREDDY_BENCH_LTSMIN_REPO, default: %(default)s)")
    g.add_argument("--ltsmin-ref", default="HEAD", help="LTSmin branch, tag or commit (default: the remote's HEAD)")
    g.add_argument("-j", "--jobs", type=positive(int), default=os.cpu_count() or 1,
                   help="parallel build jobs (default: %(default)s)")

    run = argparse.ArgumentParser(add_help=False)
    g = run.add_argument_group("run")
    g.add_argument("--ltsmin-bin", help="use this aiger2lts-sym instead of the built one")
    g.add_argument("--circuit-dir", default=os.environ.get("FREDDY_BENCH_CIRCUIT_DIR", str(DEFAULT_CIRCUIT_DIR)),
                   help="directory for circuits given by name "
                        "(env FREDDY_BENCH_CIRCUIT_DIR, default: %(default)s)")
    g.add_argument("--circuits", nargs="+", metavar="CIRCUIT",
                   help="circuit names, .aig/.aag files or directories of them "
                        f"(default: {' '.join(DEFAULT_CIRCUITS)})")
    g.add_argument("-n", "--repetitions", type=positive(int), default=3,
                   help="runs per circuit; the median counts (default: %(default)s)")
    g.add_argument("--warmup", type=int, default=0, help="unmeasured rounds before the runs (default: %(default)s)")
    g.add_argument("--timeout", type=positive(float), default=600, help="seconds per run (default: %(default)s)")
    g.add_argument("--cpu", type=int, help="pin every run to this CPU (recommended on a busy machine)")
    g.add_argument("--config", nargs="+", metavar="KEY=VALUE",
                   help="override FrEDDY settings in MetaDD's freddy.conf "
                        f"(defaults: {' '.join(f'{k}={v}' for k, v in DEFAULT_FREDDY_CONFIG.items())})")

    gate = argparse.ArgumentParser(add_help=False)
    g = gate.add_argument_group("compare")
    g.add_argument("--cpu-threshold", type=positive(float), default=10,
                   help="fail if CPU time grows by more than this many percent (default: %(default)s)")
    g.add_argument("--mem-threshold", type=positive(float), default=10,
                   help="fail if peak memory grows by more than this many percent (default: %(default)s)")
    g.add_argument("--min-cpu", type=float, default=0.5,
                   help="leave circuits faster than this many seconds out of the CPU time check, "
                        "as their timing is mostly noise (default: %(default)s)")
    g.add_argument("--per-circuit", action="store_true",
                   help="also fail if a single circuit exceeds a limit, not only the mean over all")
    g.add_argument("--summary", metavar="FILE",
                   help="append a Markdown report to FILE, e.g. $GITHUB_STEP_SUMMARY")

    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0],
                                epilog="Run '%(prog)s COMMAND --help' for the options of a command.")
    sub = p.add_subparsers(dest="command", required=True)
    sp = sub.add_parser("build", parents=[work, build], help="build MetaDD and LTSmin against FrEDDY")
    sp.set_defaults(func=cmd_build)
    sp = sub.add_parser("run", parents=[work, run], help="run the circuits, write a results file")
    sp.add_argument("-o", "--output", help="results file (default: WORK_DIR/last-run.json)")
    sp.add_argument("--build-info", metavar="FILE",
                    help="build.json of the build that made --ltsmin-bin, to record its commits")
    sp.set_defaults(func=cmd_run)
    sp = sub.add_parser("compare", parents=[gate], help="compare results with a baseline")
    sp.add_argument("baseline", help="results file of the earlier run")
    sp.add_argument("current", help="results file of the run to check")
    sp.set_defaults(func=cmd_compare)
    sp = sub.add_parser("check", parents=[work, build, run, gate],
                        help="build, run and compare with the baseline")
    sp.add_argument("--baseline", help="baseline results file; created from this run if missing "
                                       "(default: WORK_DIR/baseline.json)")
    sp.add_argument("-o", "--output", help="results file of this run (default: WORK_DIR/last-run.json)")
    sp.add_argument("--skip-build", action="store_true", help="use the existing build in WORK_DIR")
    sp.add_argument("--update-baseline", action="store_true",
                    help="make this run the new baseline if it passes")
    sp.set_defaults(func=cmd_check)
    sp = sub.add_parser("ab", parents=[work, build, run, gate],
                        help="build and run a base commit and this tree on this machine, compare them")
    sp.add_argument("--base", required=True, metavar="REF",
                    help="FrEDDY commit, branch or tag to compare --freddy-dir with, e.g. main or HEAD^1")
    sp.add_argument("--output-dir", help="where the binaries and results go (default: WORK_DIR/ab)")
    sp.set_defaults(func=cmd_ab)

    a = p.parse_args(argv)
    try:
        return a.func(a)
    except SetupError as e:
        log(f"error: {e}")
        return 2
    except KeyboardInterrupt:
        log("interrupted")
        return 2


if __name__ == "__main__":
    sys.exit(main())
