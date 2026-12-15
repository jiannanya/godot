"""Exercise the engine in isolated temporary projects, without game assets or a display capture."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def run(engine, script, driver=None, threshold=0):
    with tempfile.TemporaryDirectory(prefix="godot-phase1-") as tmp:
        project = Path(tmp)
        shutil.copyfile(Path(__file__).with_name(script), project / script)
        if script == "oracle.gd":
            shader = Path(__file__).resolve().parents[3] / "servers/rendering/renderer_rd/shaders/instance_cull.glsl"
            shutil.copyfile(shader, project / "kernel.txt")
        (project / "project.godot").write_text(
            'config_version=5\n[application]\nconfig/name="Engine phase one tests"\n'
            '[display]\nwindow/size/viewport_width=64\nwindow/size/viewport_height=64\n'
            '[rendering]\nrenderer/rendering_method="forward_plus"\n'
            f'geometry/instance_culling/min_instances={threshold}\n',
            encoding="utf-8",
        )
        log = project / "test.log"
        args = [str(engine), "--path", tmp, "--log-file", str(log), "--audio-driver", "Dummy",
                "--script", "res://" + script, "--quit-after", "900", "--verbose"]
        options = {}
        if driver:
            args += ["--rendering-driver", driver, "--rendering-method", "forward_plus", "--disable-vsync"]
        else:
            args += ["--headless"]
        if os.name == "nt":
            startup = subprocess.STARTUPINFO()
            startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
            startup.wShowWindow = subprocess.SW_HIDE
            options["startupinfo"] = startup
            if driver:
                args += ["--position", "-200,0"]
        proc = subprocess.run(args, cwd=tmp, capture_output=True, timeout=120, **options)
        output = (proc.stdout + proc.stderr).decode("utf-8", errors="replace")
        if log.exists():
            output += "\n" + log.read_text(encoding="utf-8", errors="replace")
        results = [s[7:] for s in output.splitlines() if s.startswith("RESULT ")]
        if script == "streaming.gd":
            # This fixture deliberately requests a missing resource, then repairs it.
            output = output.replace("ERROR: Cannot open file 'res://intentionally_missing.tres'.", "")
            output = output.replace("ERROR: Failed loading resource: res://intentionally_missing.tres.", "")
        if proc.returncode or not results or "ERROR:" in output or "leaked at exit" in output:
            errors = [s for s in output.splitlines() if "ERROR" in s or "error" in s]
            raise RuntimeError(f"{script} failed ({proc.returncode})\n{errors[:6]}\n{output[-2500:]}")
        result = json.loads(results[0])
        if driver and (result["driver"] != driver or ("GPU instance culling:" in output) != bool(threshold)):
            raise RuntimeError(f"Unexpected driver or GPU path for {driver}, threshold {threshold}\n{output[-2000:]}")
        return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engine", type=Path)
    parser.add_argument("--drivers", nargs="*", default=["vulkan", "d3d12"])
    parser.add_argument("--bench", type=int, default=0, metavar="ROUNDS")
    args = parser.parse_args()
    engine = args.engine.resolve(strict=True)
    print("streaming:", run(engine, "streaming.gd"), flush=True)
    for driver in args.drivers:
        print("kernel:", run(engine, "oracle.gd", driver), flush=True)
        reference = run(engine, "gpu.gd", driver)
        culled = run(engine, "gpu.gd", driver, 64)
        if reference["hashes"] != culled["hashes"]:
            raise RuntimeError(f"{driver} direct and indirect images differ: {reference} {culled}")
        print(f"{driver}: {len(reference['hashes'])} images match", flush=True)
        for i in range(args.bench):
            for threshold in ((0, 64) if i % 2 == 0 else (64, 0)):
                result = run(engine, "bench.gd", driver, threshold)
                print(json.dumps({"round": i + 1, "threshold": threshold, **result}), flush=True)
