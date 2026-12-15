"""Use a fresh, isolated copy of Ridgeline for an application-level RD benchmark."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("editor", type=Path)
    parser.add_argument("game", type=Path, help="Source directory containing project.godot")
    parser.add_argument("--drivers", nargs="+", choices=["vulkan", "d3d12", "metal"], default=["vulkan", "d3d12"])
    parser.add_argument("--device", type=int, default=0)
    parser.add_argument("--full", action="store_true", help="Test all regions on subsequent drivers, too")
    args = parser.parse_args()
    if not (args.game / "code/review.gd").is_file() or not args.editor.is_file():
        parser.error("Check the Godot editor and game source directories")
    sandbox = Path(tempfile.mkdtemp(prefix="ridgeline-rd-"))
    print(f"Isolated copy and logs: {sandbox}", file=sys.stderr)
    game = sandbox / "game"
    shutil.copytree(args.game, game, ignore=shutil.ignore_patterns(".godot", ".git"))
    review = game / "code/review.gd"
    original = review.read_text(encoding="utf-8")
    start = original.index("func benchmark():")
    end = original.index("func clip(", start)
    patch = Path(__file__).with_name("ridgeline_benchmark.gd.inc").read_text(encoding="utf-8")
    review.write_text(original[:start] + patch + "\n" + original[end:], encoding="utf-8")
    project = game / "project.godot"
    config = project.read_text(encoding="utf-8")
    if 'config/name="Ridgeline"' not in config:
        raise ValueError("Expected the Ridgeline v6 project")
    project.write_text(config.replace('config/name="Ridgeline"', 'config/name="Ridgeline RD Benchmark"'), encoding="utf-8")
    env = os.environ.copy()
    for key in ("APPDATA", "LOCALAPPDATA", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "RIDGE_PROOF"):
        env[key] = str(sandbox / key)
        Path(env[key]).mkdir()
    options = {}
    if os.name == "nt":
        startup = subprocess.STARTUPINFO()
        startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startup.wShowWindow = subprocess.SW_HIDE
        options["startupinfo"] = startup

    def execute(label: str, extra: list[str]) -> list[str]:
        output_file = sandbox / (label + ".log")
        command = [str(args.editor.resolve()), "--path", str(game), "--audio-driver", "Dummy",
                   "--log-file", str(output_file), *extra]
        with (sandbox / (label + ".stdio")).open("wb") as log:
            proc = subprocess.run(command, env=env, stdout=log, stderr=subprocess.STDOUT,
                                  timeout=720, cwd=sandbox, **options)
        lines = output_file.read_text(encoding="utf-8", errors="replace").splitlines()
        errors = [line for line in lines if "ERROR:" in line]
        if proc.returncode or errors:
            raise RuntimeError(f"{output_file} exit={proc.returncode}, first errors: {errors[:5]}")
        return lines

    execute("import", ["--headless", "--import"])
    for index, driver in enumerate(args.drivers):
        short = index > 0 and not args.full
        extra = ["--resolution", "1920x1080", "--rendering-method", "forward_plus", "--gpu-index", str(args.device),
                 "--rendering-driver", driver, "--disable-vsync", "--fixed-fps", "60", "--quit-after", "5200"]
        if os.name == "nt":
            extra += ["--position", "-2000,0"]
        lines = execute(driver, extra + ["--", "--review", "--bench"] + (["--short-probe"] if short else []))
        rows = [json.loads(line.removeprefix("RIDGE_PROBE ")) for line in lines if line.startswith("RIDGE_PROBE ")]
        if len(rows) != (3 if short else 11) or any(row["driver"] != driver for row in rows):
            raise RuntimeError(f"Unexpected driver or incomplete run, see {sandbox / (driver + '.log')}")
        for row in rows:
            print(json.dumps(row), flush=True)


if __name__ == "__main__":
    main()
