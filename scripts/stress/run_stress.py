"""Runs tests and stresses in sequence, outside the process under test, and reports what each one found.

    run_stress.py quick
    run_stress.py soak --config debug
    run_stress.py slot_pool*3 scene_churn:10m --seed 1284 --max-failures 3
    run_stress.py --serve     boots the headless editor for MCP and leaves it running; add --render for real frames
    run_stress.py --list

An entry is name, *N to repeat it, :20s or :10m to override its budget. Consecutive engine entries share one boot unless --fresh.
Exit code is nonzero if anything failed. Results land in <build>/stress/<timestamp>/; logs and crash folders are kept only on failure.
"""
import argparse
import ctypes
import ctypes.wintypes as wt
import json
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import time
import urllib.error
import urllib.request
from pathlib import Path

import check_layers

ROOT = Path(__file__).resolve().parents[2]
MCP_URL = "http://127.0.0.1:8787/mcp"

# host: tests = Catch2 case in engine-tests, engine = a function below driving the editor over MCP, layers = reads the last build's dependency records.
# needs: none = no device, device = headless, nothing renders, render = a real frame every tick, in a window on the second monitor.
STRESSES = {
    "layers": {"host": "layers", "needs": "none", "budget": 0},
    "unit": {"host": "tests", "needs": "none", "budget": 0, "filter": None},
    "handle_allocator": {"host": "tests", "needs": "none", "budget": 3, "filter": "[handle_allocator]"},
    "slot_pool": {"host": "tests", "needs": "none", "budget": 3, "filter": "[slot_pool]"},
    "id_map": {"host": "tests", "needs": "none", "budget": 3, "filter": "[id_map]"},
    "asset_pool": {"host": "tests", "needs": "none", "budget": 3, "filter": "[asset_pool]"},
    "parallel_for": {"host": "tests", "needs": "none", "budget": 3, "filter": "[parallel_for]"},
    "smoke": {"host": "engine", "needs": "device", "budget": 0},
    "load_churn": {"host": "engine", "needs": "device", "budget": 120},
    "scene_churn": {"host": "engine", "needs": "render", "budget": 480},
    "skin_churn": {"host": "engine", "needs": "device", "budget": 60},
}

PRESETS = {
    "quick": ["layers", "unit", "handle_allocator", "slot_pool", "id_map", "asset_pool", "parallel_for", "smoke"],
    "soak": ["layers", "unit", "handle_allocator:60s", "slot_pool:60s", "id_map:60s", "asset_pool:60s", "parallel_for:60s", "smoke", "load_churn:10m", "skin_churn:5m", "scene_churn:30m"],
}

SMOKE_SCENES = ["sponza_light_swarm", "lighting_lab", "ballance"]
CHURN_SCENES = ["ballance", "ballance_test_course", "prism_run", "demo_gallery", "sponza_light_swarm", "emissive_stress_groups",
                "bistro_daytime_area_lights", "lighting_lab", "military_sandbox", "level0", "study_brutalism"]

SKIN_CHURN_SCENE = "lighting_lab"
SKINNED_MODELS = [("3a042503c365607f", ["Survey", "Walk", "Run", ""]), ("531d8dc3182e90bc", [""]), ("79eb8d5ae81745ba", [""]), ("4329ed0878deb5e1", [""])]

COUNTERS = {
    "access_check": re.compile(r"\[AccessCheck\]"),
    "parallel_wave_pools": re.compile(r"created during a parallel wave"),
    "hazards": re.compile(r"hazard detected"),
    "breakpoints": re.compile(r"Breakpoint hit|Access Violation"),
    "device_faults": re.compile(r"Device fault|VK_ERROR"),
}

# Error lines that are known and accepted. Anything else in the log fails the run. Text after the "[Vulkan]" tag, or the whole line.
KNOWN_ERRORS = [re.compile(p) for p in (
    r"^\s*(\|\||<Application>|<Loader>|<Device>|VK_LAYER_\w+$)",
    r"^\s*(Manifest|Library|Type|Enabled By|Disable Env Var):",
    r"^\s*Using \".*\" with driver",
    r"Inserted device layer",
    r"vkCreateDevice layer callstack setup",
    r"Failed to find vkGetDeviceProcAddr in layer",
    r"Cannot open shader validation cache",
    r"vkCmdDispatch\(\): one or more groupCounts are zero",
    r"This VUID has now been reported",
)]

user32 = ctypes.windll.user32
kernel32 = ctypes.windll.kernel32
psapi = ctypes.windll.psapi
kernel32.OpenProcess.restype = wt.HANDLE
user32.GetForegroundWindow.restype = wt.HWND


class StressFailure(Exception):
    """The engine died, hung or refused a call."""


def console_windows():
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def visit(hwnd, _):
        name = ctypes.create_unicode_buffer(64)
        user32.GetClassNameW(hwnd, name, 64)
        if name.value == "ConsoleWindowClass" and user32.IsWindowVisible(hwnd):
            found.append(hwnd)
        return True

    user32.EnumWindows(visit, 0)
    return found


def secondary_monitor():
    """Work area of the first non-primary monitor, or None."""
    class MonitorInfo(ctypes.Structure):
        _fields_ = [("cbSize", wt.DWORD), ("rcMonitor", wt.RECT), ("rcWork", wt.RECT), ("dwFlags", wt.DWORD)]

    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HMONITOR, wt.HDC, ctypes.POINTER(wt.RECT), wt.LPARAM)
    def visit(monitor, _dc, _rect, _param):
        info = MonitorInfo()
        info.cbSize = ctypes.sizeof(MonitorInfo)
        user32.GetMonitorInfoW(monitor, ctypes.byref(info))
        if not info.dwFlags & 1:
            found.append(info.rcWork)
        return True

    user32.EnumDisplayMonitors(None, None, visit, 0)
    return found[0] if found else None


def mcp_call(tool, args=None, timeout=60):
    body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": tool, "arguments": args or {}}}).encode()
    request = urllib.request.Request(MCP_URL, data=body, headers={"Content-Type": "application/json", "Accept": "application/json,text/event-stream"})
    with urllib.request.urlopen(request, timeout=timeout) as reply:
        return reply.read().decode("utf-8", "replace")


class Engine:
    """The editor in its own console window: on the second monitor, never focused."""

    def __init__(self, build, extra_args):
        self.build = build
        self.extra_args = extra_args
        self.log = build / "logs" / "engine.log"
        self.handle = None
        self.pid = None
        self.log_offset = 0

    @staticmethod
    def running_pids():
        out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq will-engine.exe", "/FO", "CSV", "/NH"], capture_output=True, text=True).stdout
        return [int(m) for m in re.findall(r'"will-engine\.exe","(\d+)"', out)]

    def launch(self, needs):
        before = set(console_windows())
        # conhost keeps the console out of Windows Terminal, which would open on the primary monitor and take focus.
        info = subprocess.STARTUPINFO()
        info.dwFlags = subprocess.STARTF_USESHOWWINDOW
        info.wShowWindow = 4  # SW_SHOWNOACTIVATE
        command = ["conhost.exe", str(self.build / "will-engine.exe"), "--always-parallel", "--unattended" if needs == "render" else "--headless", *self.extra_args]
        subprocess.Popen(command, cwd=self.build, creationflags=subprocess.CREATE_NEW_CONSOLE, startupinfo=info)

        deadline = time.time() + 20
        moved = False
        while time.time() < deadline and (self.pid is None or not moved):
            if not moved:
                fresh = [w for w in console_windows() if w not in before]
                area = secondary_monitor()
                if fresh and area is not None:
                    SWP_NOSIZE, SWP_NOZORDER, SWP_NOACTIVATE = 0x1, 0x4, 0x10
                    user32.SetWindowPos(fresh[0], None, area.left, area.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE)
                moved = bool(fresh) or area is None
            if self.pid is None:
                pids = self.running_pids()
                if pids:
                    self.pid = pids[0]
                    SYNCHRONIZE, PROCESS_QUERY_LIMITED = 0x100000, 0x1000
                    self.handle = kernel32.OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED, False, self.pid)
            time.sleep(0.05)
        if self.pid is None:
            raise StressFailure("will-engine never started")
        self.log_offset = 0
        self.wait_settled(180)
        self.wait_pipelines(60)

    def alive(self):
        return self.handle is not None and kernel32.WaitForSingleObject(self.handle, 0) != 0

    def exit_code(self):
        code = wt.DWORD()
        kernel32.GetExitCodeProcess(self.handle, ctypes.byref(code))
        return code.value

    def private_mb(self):
        class MemoryCounters(ctypes.Structure):
            _fields_ = [("cb", wt.DWORD), ("PageFaultCount", wt.DWORD)] + [(n, ctypes.c_size_t) for n in (
                "PeakWorkingSetSize", "WorkingSetSize", "QuotaPeakPagedPoolUsage", "QuotaPagedPoolUsage", "QuotaPeakNonPagedPoolUsage",
                "QuotaNonPagedPoolUsage", "PagefileUsage", "PeakPagefileUsage", "PrivateUsage")]

        counters = MemoryCounters()
        counters.cb = ctypes.sizeof(MemoryCounters)
        ok = psapi.GetProcessMemoryInfo(wt.HANDLE(self.handle), ctypes.byref(counters), counters.cb)
        return counters.PrivateUsage // (1024 * 1024) if ok else None

    def call(self, tool, args=None, timeout=60):
        if not self.alive():
            raise StressFailure(f"engine died before {tool}, exit code {self.exit_code():#x}")
        try:
            reply = mcp_call(tool, args, timeout)
        except (urllib.error.URLError, TimeoutError, ConnectionError) as error:
            if not self.alive():
                raise StressFailure(f"engine died during {tool}, exit code {self.exit_code():#x}")
            raise StressFailure(f"{tool} got no reply: {error}")
        if re.search(r'"isError"\s*:\s*true', reply):
            raise StressFailure(f"{tool} {args} refused: {reply[:300]}")
        return reply

    def wait_settled(self, seconds):
        deadline = time.time() + seconds
        while time.time() < deadline:
            if not self.alive():
                raise StressFailure(f"engine died waiting to settle, exit code {self.exit_code():#x}")
            try:
                if re.search(r"settled[^a-z]+true", mcp_call("get_engine_status", timeout=10)):
                    return
            except (urllib.error.URLError, TimeoutError, ConnectionError):
                pass
            time.sleep(0.3)
        raise StressFailure(f"not settled after {seconds}s")

    def wait_pipelines(self, seconds):
        """Headless never runs the render graph, so nothing else fails when a pipeline never loads."""
        deadline = time.time() + seconds
        loaded = registered = None
        while time.time() < deadline:
            if not self.alive():
                raise StressFailure(f"engine died waiting for pipelines, exit code {self.exit_code():#x}")
            status = mcp_call("get_engine_status", timeout=10)
            registered = int(re.search(r"pipelinesRegistered[^0-9]+(\d+)", status)[1])
            loaded = int(re.search(r"pipelinesLoaded[^0-9]+(\d+)", status)[1])
            if registered > 0 and loaded == registered:
                return
            time.sleep(0.3)
        raise StressFailure(f"{loaded} of {registered} pipelines loaded after {seconds}s")

    def read_new_log(self):
        """Log text since the last read. Info lines may still be buffered; warnings and errors flush at once."""
        if not self.log.exists():
            return ""
        with open(self.log, "rb") as file:
            file.seek(self.log_offset)
            data = file.read()
        self.log_offset += len(data)
        return data.decode("utf-8", "replace")

    def quit(self, seconds=90):
        """A clean exit, so a shutdown hang or crash fails the run."""
        if not self.alive():
            return
        try:
            mcp_call("exec_console_command", {"command": "quit"}, timeout=10)
        except (urllib.error.URLError, TimeoutError, ConnectionError):
            pass
        deadline = time.time() + seconds
        while time.time() < deadline and self.alive():
            time.sleep(0.2)
        if self.alive():
            self.kill()
            raise StressFailure(f"shutdown hung for {seconds}s")
        if self.exit_code() != 0:
            raise StressFailure(f"shutdown exited with {self.exit_code():#x}")
        self.forget()

    def kill(self):
        if self.alive():
            subprocess.run(["taskkill", "/F", "/PID", str(self.pid)], capture_output=True)
            kernel32.WaitForSingleObject(self.handle, 10000)
        self.forget()

    def forget(self):
        self.pid = None
        self.handle = None


def read_waves(engine):
    """Wave count per phase from a fresh graph dump, or {} if the dump did not appear."""
    started = time.time() - 1
    engine.call("exec_console_command", {"command": "w.system_graph_dump"})
    time.sleep(1)
    waves = {}
    for path in (ROOT / "visualizations").glob("system_graph_*.dot"):
        phase = path.stem.removeprefix("system_graph_")
        if phase != "all" and path.stat().st_mtime >= started:
            found = {int(w) for w in re.findall(r"\\nwave (\d+)", path.read_text(errors="replace"))}
            waves[phase] = len(found)
    return waves


def smoke(engine, budget, rng, note):
    """A few scenes, Simulate and Play in the last one, wave counts while playing."""
    for scene in SMOKE_SCENES:
        engine.call("load_scene", {"name": scene, "discardChanges": True})
        time.sleep(0.5)
        engine.wait_settled(90)
        note(scene)
    engine.call("set_run_mode", {"mode": "simulate"})
    time.sleep(2)
    engine.call("set_run_mode", {"mode": "edit"})
    time.sleep(0.5)
    engine.call("set_run_mode", {"mode": "play"})
    time.sleep(3)
    waves = read_waves(engine)
    engine.call("set_run_mode", {"mode": "edit"})
    return {"waves": waves}


def scene_churn(engine, budget, rng, note):
    """Random scenes at random settle timing, some with a short Simulate or Play."""
    deadline = time.time() + budget
    loads = 0
    while time.time() < deadline:
        scene = rng.choice(CHURN_SCENES)
        roll = rng.randrange(100)
        engine.call("load_scene", {"name": scene, "discardChanges": True})
        loads += 1
        if roll < 60:
            time.sleep(0.5)
            engine.wait_settled(60)
            time.sleep(rng.random() * 2)
            note(f"{scene} settled")
        elif roll < 90:
            delay = rng.random() * 0.4
            time.sleep(delay)
            note(f"{scene} {delay * 1000:.0f}ms")
        else:
            time.sleep(0.5)
            engine.wait_settled(60)
            mode = rng.choice(["simulate", "play"])
            engine.call("set_run_mode", {"mode": mode})
            time.sleep(0.5 + rng.random() * 3)
            engine.call("set_run_mode", {"mode": "edit"})
            note(f"{scene} {mode}")
    return {"loads": loads}


def tool_json(engine, tool, args=None):
    reply = json.loads(engine.call(tool, args, timeout=10))
    return json.loads(reply["result"]["content"][0]["text"])


def store_counts(engine):
    return tool_json(engine, "get_engine_status").get("stores", {})


def resident_skinned(engine):
    return [a["name"] for a in tool_json(engine, "query_assets", {"type": "skinned_model", "limit": 500})["assets"] if a["resident"]]


def wait_released(engine, baseline, seconds=15):
    """Store usage back to the scene's own after every spawned skinned entity is gone, and no skinned model still resident."""
    deadline = time.time() + seconds
    while True:
        counts, resident = store_counts(engine), resident_skinned(engine)
        leaked = {k: (baseline[k], v) for k, v in counts.items() if k != "deformJobs" and k in baseline and v != baseline[k]}
        if not leaked and not resident:
            return
        if time.time() > deadline:
            raise StressFailure(f"skinned entities leaked: stores (before, after) {leaked}, still resident {resident}")
        time.sleep(0.3)


def spawn_skinned(engine, rng, count):
    for _ in range(count):
        model, clips = rng.choice(SKINNED_MODELS)
        reply = engine.call("spawn_entity", {"model": model, "x": rng.uniform(-6, 6), "y": rng.uniform(0, 3), "z": rng.uniform(-6, 6)})
        stable_id = re.search(r'stableId[^0-9a-f]+([0-9a-f]{16})', reply)[1]
        if rng.random() < 0.8:
            fields = [f"clip|{rng.choice(clips)}", f"speed|{struct.unpack('<I', struct.pack('<f', rng.choice([1.0, 2.5, -1.0, 0.0])))[0]:#010x}",
                      f"bLoop|{int(rng.random() < 0.7)}", f"bPaused|{int(rng.random() < 0.15)}"]
            engine.call("set_component", {"stableId": stable_id, "component": "AnimatorComponent", "fields": fields})


def skin_churn(engine, budget, rng, note):
    """Skinned entities spawned in edit, Simulate and Play, torn down by Stop or a scene reload; every teardown must return the stores to the scene's own usage."""
    engine.call("load_scene", {"name": SKIN_CHURN_SCENE, "discardChanges": True})
    time.sleep(0.5)
    engine.wait_settled(90)
    baseline = store_counts(engine)
    if "deformSlotsUsed" not in baseline:
        raise StressFailure("get_engine_status has no stores block; the editor build predates it")
    wait_released(engine, baseline)
    deadline = time.time() + max(budget, 10)
    rounds = 0
    while time.time() < deadline:
        roll = rng.randrange(100)
        if roll < 40:
            mode = rng.choice(["simulate", "play"])
            engine.call("set_run_mode", {"mode": mode})
            spawn_skinned(engine, rng, rng.randint(1, 12))
            time.sleep(rng.random() * 2)
            engine.call("set_run_mode", {"mode": "edit"})
            note(f"{mode} spawn, stop")
        else:
            spawn_skinned(engine, rng, rng.randint(1, 12))
            if roll < 70:
                time.sleep(rng.random() * 1.5)
            engine.call("load_scene", {"name": SKIN_CHURN_SCENE, "discardChanges": True})
            note(f"edit spawn, reload after {'settle' if roll < 70 else 'no wait'}")
        time.sleep(0.5)
        engine.wait_settled(60)
        wait_released(engine, baseline)
        rounds += 1
    return {"rounds": rounds}


ENGINE_STRESSES = {"smoke": smoke, "load_churn": scene_churn, "scene_churn": scene_churn, "skin_churn": skin_churn}


def parse_entry(text):
    if not re.fullmatch(r"\w+(:\d+[sm]|\*\d+)*", text):
        sys.exit(f"bad entry: {text}")
    name = re.match(r"\w+", text).group()
    if name not in STRESSES:
        sys.exit(f"unknown stress {name}, have {', '.join(STRESSES)}")
    repeat = re.search(r"\*(\d+)", text)
    budget = re.search(r":(\d+)([sm])", text)
    seconds = int(budget[1]) * (60 if budget[2] == "m" else 1) if budget else STRESSES[name]["budget"]
    return [{"name": name, "budget": seconds}] * (int(repeat[1]) if repeat else 1)


def expand(names):
    entries = []
    for name in names:
        for text in PRESETS.get(name, [name]):
            entries.extend(parse_entry(text))
    return entries


def run_tests_entry(build, entry, seed):
    spec = STRESSES[entry["name"]]
    exe = build / "tests" / "engine-tests.exe"
    if not exe.exists():
        return {"result": "fail", "reason": f"{exe} is not built"}
    env = dict(os.environ, PATH=f"{build};{os.environ['PATH']}", WILL_STRESS_SECONDS=str(entry["budget"]))
    command = [str(exe), "--rng-seed", str(seed)]
    if spec["filter"]:
        command.append(spec["filter"])
    # Far past the budget: the cases check their own results, this catches a deadlock.
    try:
        done = subprocess.run(command, cwd=exe.parent, env=env, capture_output=True, text=True, errors="replace", timeout=entry["budget"] + 300)
    except subprocess.TimeoutExpired:
        return {"result": "fail", "reason": "timed out, likely deadlocked"}
    if done.returncode == 0:
        return {"result": "pass"}
    output = done.stdout + done.stderr
    return {"result": "fail", "reason": f"exit code {done.returncode & 0xffffffff:#x}", "output": output[-20000:]}


def scan_log(text):
    counters = {name: len(pattern.findall(text)) for name, pattern in COUNTERS.items()}
    new_errors = []
    for line in text.splitlines():
        if "[error]" not in line:
            continue
        message = line.split("[Vulkan]", 1)[1] if "[Vulkan]" in line else line
        if not any(pattern.search(message) for pattern in KNOWN_ERRORS):
            new_errors.append(line[:400])
    return counters, new_errors


def keep_failure(engine, out, label, crash_since):
    """Copies the log and the newest crash folder; returns where they went."""
    time.sleep(2)
    kept = out / label
    kept.mkdir(parents=True, exist_ok=True)
    if engine.log.exists():
        shutil.copy(engine.log, kept / "engine.log")
    crash_root = engine.build / "crash"
    if crash_root.exists():
        folders = [p for p in crash_root.iterdir() if p.is_dir() and p.stat().st_mtime >= crash_since]
        if folders:
            shutil.copytree(max(folders, key=lambda p: p.stat().st_mtime), kept / "crash", dirs_exist_ok=True)
    return str(kept)


def run_engine_entry(engine, entry, seed, out, index):
    started = time.time()
    actions = []
    report = {"result": "pass"}
    try:
        if engine.pid is None:
            boot_started = time.time()
            engine.launch(STRESSES[entry["name"]]["needs"])
            report["boot_seconds"] = round(time.time() - boot_started, 1)
        else:
            engine.read_new_log()
        memory_before = engine.private_mb()
        report.update(ENGINE_STRESSES[entry["name"]](engine, entry["budget"], random.Random(seed), actions.append))
        report["private_mb"] = [memory_before, engine.private_mb()]
    except StressFailure as failure:
        report.update(result="fail", reason=str(failure), last_actions=actions[-8:])

    time.sleep(0.2)
    report["counters"], new_errors = scan_log(engine.read_new_log())
    if new_errors:
        report["new_errors"] = new_errors[:20]
    bad = {k: v for k, v in report["counters"].items() if v}
    if report["result"] == "pass" and (bad or new_errors):
        report.update(result="fail", reason=f"counters {bad}, {len(new_errors)} new error lines")
    if report["result"] == "fail":
        report["kept"] = keep_failure(engine, out, f"{index:02d}_{entry['name']}", started)
        engine.kill()
    return report


def finish_engine(engine, report, out, index, name, started):
    """Clean exit after the last entry on this boot. Its failure belongs to that entry."""
    if engine.pid is None:
        return
    try:
        engine.quit()
    except StressFailure as failure:
        report.update(result="fail", reason=str(failure))
        report["kept"] = keep_failure(engine, out, f"{index:02d}_{name}", started)
        return
    counters, new_errors = scan_log(engine.read_new_log() if engine.log.exists() else "")
    for key, value in counters.items():
        report["counters"][key] += value
    if any(counters.values()) or new_errors:
        report.update(result="fail", reason=f"during shutdown: counters {counters}, {len(new_errors)} new error lines")
        report["new_errors"] = report.get("new_errors", []) + new_errors[:20]
        report["kept"] = keep_failure(engine, out, f"{index:02d}_{name}", started)


def compare_waves(build, waves):
    """@return text of what changed since the last run on this build"""
    if not waves:
        return ""
    path = build / "stress" / "waves.json"
    previous = json.loads(path.read_text()) if path.exists() else {}
    path.write_text(json.dumps(waves))
    changed = [f"{p} {previous[p]} -> {waves[p]}" for p in waves if p in previous and previous[p] != waves[p]]
    return f" CHANGED: {', '.join(changed)}" if changed else ""


def describe(entry, report, seconds):
    line = f"{report['result'].upper():4} {entry['name']:<18} {seconds:6.1f}s  seed {report['seed']}"
    if "boot_seconds" in report:
        line += f"  boot {report['boot_seconds']}s"
    if "loads" in report:
        line += f"  {report['loads']} loads"
    if report.get("private_mb"):
        line += f"  private {report['private_mb'][0]} -> {report['private_mb'][1]} MB"
    if report.get("waves"):
        line += "  waves " + " ".join(f"{p}={n}" for p, n in sorted(report["waves"].items()))
    if report.get("layers"):
        line += f"  violations {report['layers']}"
    return line


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("entries", nargs="*", help="presets or entries, in order")
    parser.add_argument("--config", default="debug", help="cmake-build-<config>-visual-studio")
    parser.add_argument("--seed", type=int, help="replays the action order; thread timing still differs")
    parser.add_argument("--max-failures", type=int, default=1)
    parser.add_argument("--fresh", action="store_true", help="reboot the engine between entries")
    parser.add_argument("--serve", action="store_true", help="boot the headless editor and leave it running")
    parser.add_argument("--render", action="store_true", help="with --serve: render, in a window on the second monitor")
    parser.add_argument("--list", action="store_true")
    parser.add_argument("--engine-arg", action="append", default=[], help="extra launch argument for will-engine, e.g. --engine-arg=--syncval")
    args = parser.parse_args()

    if args.list:
        for name, spec in STRESSES.items():
            print(f"{name:<18} host={spec['host']:<7} needs={spec['needs']:<7} budget={spec['budget']}s")
        for name, entries in PRESETS.items():
            print(f"{name}: {' '.join(entries)}")
        return 0

    build = ROOT / f"cmake-build-{args.config}-visual-studio"
    engine = Engine(build, args.engine_arg)
    entries = expand(args.entries)
    uses_engine = args.serve or any(STRESSES[e["name"]]["host"] == "engine" for e in entries)
    if uses_engine and Engine.running_pids():
        print("will-engine is already running; close it first")
        return 2
    if args.serve:
        engine.launch("render" if args.render else "device")
        print(f"{'rendering' if args.render else 'headless'} editor running, pid {engine.pid}, MCP at {MCP_URL}")
        return 0
    if not entries:
        parser.print_help()
        return 2

    base_seed = args.seed if args.seed is not None else random.randrange(1 << 31)
    out = build / "stress" / time.strftime("%Y%m%d_%H%M%S")
    out.mkdir(parents=True, exist_ok=True)
    print(f"seed {base_seed}, {args.config}, results in {out}", flush=True)

    reports = []
    failures = 0
    run_started = time.time()
    for index, entry in enumerate(entries):
        seed = base_seed + index
        started = time.time()
        if STRESSES[entry["name"]]["host"] == "layers":
            report = check_layers.check(build, args.config)
        elif STRESSES[entry["name"]]["host"] == "tests":
            report = run_tests_entry(build, entry, seed)
        else:
            report = run_engine_entry(engine, entry, seed, out, index)
            following = entries[index + 1] if index + 1 < len(entries) else None
            if args.fresh or following is None or STRESSES[following["name"]]["needs"] != STRESSES[entry["name"]]["needs"]:
                finish_engine(engine, report, out, index, entry["name"], started)
        seconds = time.time() - started
        report.update(name=entry["name"], seed=seed, budget=entry["budget"], seconds=round(seconds, 1))
        reports.append(report)
        print(describe(entry, report, seconds) + compare_waves(build, report.get("waves")), flush=True)
        if report["result"] == "fail":
            failures += 1
            print(f"     {report.get('reason', '')}", flush=True)
            for detail in report.get("last_actions", []) + report.get("new_errors", [])[:8]:
                print(f"     {detail}", flush=True)
            if "output" in report:
                print(report["output"][-3000:], flush=True)
            if "kept" in report:
                print(f"     kept {report['kept']}", flush=True)
            if failures >= args.max_failures:
                break

    engine.kill()
    total = time.time() - run_started
    (out / "summary.json").write_text(json.dumps({"seed": base_seed, "config": args.config, "seconds": round(total, 1), "failures": failures, "entries": reports}, indent=2))
    print(f"{'FAILED' if failures else 'PASSED'}: {len(reports)} of {len(entries)} entries run, {failures} failed, {total:.0f}s")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
