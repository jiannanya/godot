"""Run each synthetic test in a fresh Godot process, emitting one JSON object per run."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


ROOT = Path(__file__).resolve().parent
GPU = ("direct", "shadows", "batch", "grid", "ssr", "fog", "sdfgi", "sdfgi_still",
       "sdfgi2", "sdfgi_half", "combined", "fsr2", "tuned")
PHYSICS = ("0", "512", "2048", "8192")


def run(engine: Path, case: str, device: int, driver: str) -> dict:
    mode = "physics" if case in PHYSICS else ("rd" if case == "indirect" else "gpu")
    command = [str(engine), "--fixed-fps", "60", "--audio-driver", "Dummy", "--quit-after", "900"]
    if mode == "physics":
        command += ["--headless", "--disable-render-loop"]
    else:
        command += ["--rendering-method", "forward_plus", "--gpu-index", str(device), "--disable-vsync"]
        if driver != "auto":
            command += ["--rendering-driver", driver]
        if os.name == "nt":
            command += ["--position", "-200,0"]
    options = {}
    if os.name == "nt":
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = subprocess.SW_HIDE
        options["startupinfo"] = startup
    with tempfile.TemporaryDirectory() as tmp:
        project = Path(tmp) / "probe"
        project.mkdir()
        for filename in ("project.godot", "probe.tscn", "probe.gd"):
            shutil.copyfile(ROOT / "probe" / filename, project / filename)
        if case in ("sdfgi_half", "tuned"):
            with (project / "project.godot").open("a", encoding="utf-8") as config:
                config.write("\nglobal_illumination/gi/use_half_resolution=true\n")
        # The export template expects the editor's cache. This project has no global classes.
        (project / ".godot").mkdir()
        (project / ".godot" / "global_script_class_cache.cfg").write_text("list=[]\n", encoding="utf-8")
        log = Path(tmp) / "probe.log"
        command += ["--path", str(project), "--log-file", str(log), "--", mode, case]
        proc = subprocess.run(command, capture_output=True, timeout=120, **options)
        output = (proc.stdout + proc.stderr).decode("utf-8", errors="replace")
        if log.exists():
            output += "\n" + log.read_text(encoding="utf-8", errors="replace")
        lines = [line for line in output.splitlines() if line.startswith("PROBE ")]
        if proc.returncode or not lines or "ERROR:" in output:
            raise RuntimeError(f"{case} failed ({proc.returncode})\n{output[-4000:]}")
        for line in set(output.splitlines()):
            if "WARNING:" in line:
                print(line, file=sys.stderr)
        row = json.loads(lines[-1][6:])
        if row["case"] != case or row["mode"] != mode:
            raise ValueError("Probe returned unexpected parameters")
        if mode != "physics" and (row["renderer"] != "forward_plus" or
                                  (driver != "auto" and row["driver"] != driver)):
            raise RuntimeError(f"Renderer or driver fallback detected: {row}")
        return row


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engine", type=Path)
    parser.add_argument("--device", type=int, default=0)
    parser.add_argument("--driver", choices=("auto", "vulkan", "d3d12", "metal"), default="auto")
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--cases", nargs="+", choices=GPU + PHYSICS + ("indirect",), default=GPU + PHYSICS)
    args = parser.parse_args()
    if args.rounds <= 0 or not args.engine.is_file():
        parser.error("Specify an engine binary and a positive round count")
    for i in range(args.rounds):
        for case in (args.cases if i % 2 == 0 else reversed(args.cases)):
            row = run(args.engine.resolve(), case, args.device, args.driver)
            print(json.dumps({"round": i + 1, **row}), flush=True)


if __name__ == "__main__":
    main()
