"""Exercise the engine in isolated temporary projects, without game assets or a display capture."""

import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile


def run(engine, script, driver=None, threshold=0, scene=False, hzb=True, prepass=True):
    with tempfile.TemporaryDirectory(prefix="godot-phase1-") as tmp:
        project = Path(tmp)
        shutil.copyfile(Path(__file__).with_name(script), project / script)
        if script == "oracle.gd":
            shader = Path(__file__).resolve().parents[3] / "servers/rendering/renderer_rd/shaders/instance_cull.glsl"
            shutil.copyfile(shader, project / "kernel.txt")
        if script == "scene_oracle.gd":
            shaders = Path(__file__).resolve().parents[3] / "servers/rendering/renderer_rd/shaders"
            for name in ("scene_visibility", "scene_hierarchy"):
                shutil.copyfile(shaders / (name + ".glsl"), project / (name + ".txt"))
        (project / "project.godot").write_text(
            'config_version=5\n[application]\nconfig/name="Engine phase one tests"\n'
            '[display]\nwindow/size/viewport_width=64\nwindow/size/viewport_height=64\n'
            '[rendering]\nrenderer/rendering_method="forward_plus"\n'
            f'geometry/instance_culling/min_instances={threshold}\n'
            f'geometry/gpu_scene/enabled={str(scene).lower()}\n'
            f'geometry/gpu_scene/use_hzb={str(hzb).lower()}\n'
            f'driver/depth_prepass/enable={str(prepass).lower()}\n',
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
        if ("GPU Scene:" in output) != scene or ("current-frame HZB refinement." in output) != (scene and hzb and prepass):
            raise RuntimeError(f"Unexpected GPU Scene or HZB path for {driver}\n{output[-1500:]}")
        if driver and (result["driver"] != driver or ("GPU instance culling:" in output) != bool(threshold)):
            raise RuntimeError(f"Unexpected driver or GPU path for {driver}, threshold {threshold}\n{output[-2000:]}")
        return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engine", type=Path)
    parser.add_argument("--drivers", nargs="*", default=["vulkan", "d3d12"])
    parser.add_argument("--bench", type=int, default=0, metavar="ROUNDS")
    parser.add_argument("--scene-bench", type=int, default=0, metavar="ROUNDS")
    args = parser.parse_args()
    engine = args.engine.resolve(strict=True)
    print("streaming:", run(engine, "streaming.gd"), flush=True)
    for driver in args.drivers:
        print("scene kernel:", run(engine, "scene_oracle.gd", driver), flush=True)
        print("geometry pages:", run(engine, "pages.gd", driver), flush=True)
        baseline = run(engine, "scene.gd", driver)
        for hzb in (False, True):
            scene_result = run(engine, "scene.gd", driver, scene=True, hzb=hzb)
            if scene_result["hashes"] != baseline["hashes"]:
                raise RuntimeError(f"{driver} GPU Scene (HZB={hzb}) image mismatch")
        print(f"{driver}: {len(baseline['hashes'])} GPU Scene images match with and without HZB", flush=True)
        no_depth = run(engine, "scene.gd", driver, prepass=False)
        fallback = run(engine, "scene.gd", driver, scene=True, prepass=False)
        if no_depth["hashes"] != fallback["hashes"]:
            raise RuntimeError(f"{driver} depth-prepass fallback mismatch")
        modes = [(False, False), (True, False), (True, True)]
        for i in range(args.scene_bench):
            for scene, hzb in modes[i % 3:] + modes[:i % 3]:
                result = run(engine, "scene_bench.gd", driver, scene=scene, hzb=hzb)
                print(json.dumps({"round": i + 1, "scene": scene, "hzb": hzb, **result}), flush=True)
        print("kernel:", run(engine, "oracle.gd", driver), flush=True)
        reference = run(engine, "gpu.gd", driver)
        culled = run(engine, "gpu.gd", driver, 64)
        if reference["hashes"] != culled["hashes"]:
            raise RuntimeError(f"{driver} direct and indirect images differ: {reference} {culled}")
        combined = run(engine, "gpu.gd", driver, 64, scene=True)
        if combined["hashes"] != reference["hashes"]:
            raise RuntimeError(f"{driver} mixed MultiMesh and GPU Scene images differ")
        print(f"{driver}: {len(reference['hashes'])} MultiMesh and mixed images match", flush=True)
        for i in range(args.bench):
            for threshold in ((0, 64) if i % 2 == 0 else (64, 0)):
                result = run(engine, "bench.gd", driver, threshold)
                print(json.dumps({"round": i + 1, "threshold": threshold, **result}), flush=True)
