"""Fails when a module's objects read a header from a module it must not know about, nested includes included.

    check_layers.py                     checks the debug build
    check_layers.py --config packaged   the non-editor side; #if WILL_EDITOR code only counts in builds that compile it
    check_layers.py --update-baseline   accepts the current state of that config

Reads what the compiler recorded in the last build (ninja -t deps), so it compiles nothing and sees through macros and #if.
It cannot see a function declared by hand instead of included.

layer_baseline.json holds the violations that already exist, per config. A header not listed fails; a listed one that is gone is dropped from the file.
"""
import argparse
import collections
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BASELINE = Path(__file__).resolve().parent / "layer_baseline.json"

LOW = ["core", "platform", "utils"]
ALLOWED = {
    "core": [],
    "platform": ["core"],
    "utils": ["core", "platform"],
    "physics": LOW,
    "render": LOW,
    "audio": LOW + ["render", "asset-load"],
    "asset-load": LOW + ["render", "audio"],
    "editor": LOW + ["render", "asset-load", "audio"],
    "engine": LOW + ["physics", "render", "asset-load", "audio", "editor"],
    "game": LOW + ["physics", "render", "asset-load", "audio", "editor", "engine"],
}

# Core reads this one through CORE_ALLOC_TAGS_DIR on purpose, so every module does.
ALLOWED_HEADERS = {"engine/memory/alloc_tags.h"}

OBJECT = re.compile(r"(?:^|/)src/([^/]+)/CMakeFiles/\1\.dir/(.+)\.obj$")
HEADER = re.compile(r"(?:^|/)src/([^/]+)/(.+)$")
DEPS_ENTRY = re.compile(r"^(\S.*\.obj): #deps \d+, deps mtime \d+ \((VALID|STALE)\)")
BUILD_LINE = re.compile(r"^build (\S+\.obj)\s*:")


def ninja_program(build):
    cache = build / "CMakeCache.txt"
    if not cache.exists():
        return None
    found = re.search(r"^CMAKE_MAKE_PROGRAM:[^=]*=(.+)$", cache.read_text(errors="replace"), re.M)
    return found[1].strip() if found else None


def expected_objects(build):
    """@return the module objects the current build.ninja produces"""
    objects = set()
    with open(build / "build.ninja", encoding="utf-8", errors="replace") as lines:
        for line in lines:
            built = BUILD_LINE.match(line)
            if built and OBJECT.search(built[1]) and OBJECT.search(built[1])[1] in ALLOWED:
                objects.add(built[1])
    return objects


def read_violations(build, ninja):
    """@return ({module: {forbidden header: [sources]}}, objects with current records)"""
    text = subprocess.run([ninja, "-C", str(build), "-t", "deps"], capture_output=True, text=True, errors="replace", check=True).stdout
    violations = collections.defaultdict(lambda: collections.defaultdict(list))
    recorded = set()
    module = source = None
    for line in text.splitlines():
        entry = DEPS_ENTRY.match(line)
        if entry:
            found = OBJECT.search(entry[1].replace(chr(92), "/"))
            module, source = (found[1], found[2]) if found and found[1] in ALLOWED and entry[2] == "VALID" else (None, None)
            if module:
                recorded.add(entry[1].replace(chr(92), "/"))
            continue
        if module is None:
            continue
        header = HEADER.search(line.strip().replace(chr(92), "/").lower())
        if not header or header[1] not in ALLOWED or header[1] == module or header[1] in ALLOWED[module]:
            continue
        name = f"{header[1]}/{header[2]}"
        if name not in ALLOWED_HEADERS:
            violations[module][name].append(source)
    return violations, recorded


def load_baseline():
    return json.loads(BASELINE.read_text()) if BASELINE.exists() else {}


def save_baseline(baseline):
    BASELINE.write_text(json.dumps(baseline, indent=1, sort_keys=True) + "\n", newline="\n")


def check(build, config, update=False, baseline_data=None, save=True):
    """@return {"result", "reason", "output", "layers"} in the shape run_stress.py reports"""
    ninja = ninja_program(build)
    if ninja is None or not (build / "build.ninja").exists():
        return {"result": "fail", "reason": f"{build} is not configured"}
    violations, recorded = read_violations(build, ninja)
    unbuilt = expected_objects(build) - recorded
    if unbuilt:
        sample = ", ".join(sorted(unbuilt)[:3])
        return {"result": "fail", "reason": f"{len(unbuilt)} objects have no current record, build first: {sample}"}

    baseline = load_baseline() if baseline_data is None else baseline_data
    if config not in baseline and not update:
        return {"result": "fail", "reason": f"no baseline for {config}, run check_layers.py --config {config} --update-baseline"}
    known = {} if update else baseline[config]

    new = []
    for module, headers in sorted(violations.items()):
        for name, sources in sorted(headers.items()):
            if name not in known.get(module, []):
                more = f" and {len(sources) - 1} more" if len(sources) > 1 else ""
                new.append(f"{module} must not read {name}, read by {sources[0]}{more}")

    current = {module: sorted(headers) for module, headers in sorted(violations.items())}
    summary = " ".join(f"{module}={len(headers)}" for module, headers in current.items()) or "none"
    report = {"layers": summary}
    if new and not update:
        shown = "\n".join(f"     {line}" for line in new[:40])
        extra = f"\n     and {len(new) - 40} more" if len(new) > 40 else ""
        report.update(result="fail", reason=f"{len(new)} new layering violations", output=shown + extra)
        return report

    if update or current != known:
        gone = sum(len(headers) for headers in known.values()) - sum(len(headers) for headers in current.values())
        baseline[config] = current
        if save:
            save_baseline(baseline)
        if gone > 0 and not update:
            report["layers"] += f"  ({gone} fixed, baseline updated)"
    report["result"] = "pass"
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--config", default="debug", help="cmake-build-<config>-visual-studio")
    parser.add_argument("--update-baseline", action="store_true")
    args = parser.parse_args()
    report = check(ROOT / f"cmake-build-{args.config}-visual-studio", args.config, args.update_baseline)
    print(f"{report['result'].upper()} {args.config}: violations {report.get('layers', '')}")
    if report["result"] == "fail":
        print(f"     {report.get('reason', '')}")
        if "output" in report:
            print(report["output"])
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
