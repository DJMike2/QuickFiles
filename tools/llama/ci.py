"""Native server checks for the Portable inference workflow."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

from tools.benchmark_llama import CASES


def fetch_model(path, url, sha256, timeout):
    subprocess.run(["curl", "-qfsSL", "--retry", "3", "--max-time", str(timeout),
                    "-o", path, url], check=True)
    with path.open("rb") as stream:
        if hashlib.file_digest(stream, "sha256").hexdigest() != sha256:
            raise ValueError(f"Checksum mismatch for {path.name}")
    print("Verified", path.name, flush=True)


def smoke_test(server, backend, temp):
    model = temp / "stories260K.gguf"
    fetch_model(model, "https://huggingface.co/ggml-org-dev/stories260K/resolve/"
                "4fb9893521c60d5a5aea336c7d60e1c09dd39d4c/stories260K.gguf",
                "270cba1bd5109f42d03350f60406024560464db173c0e387d91f0426d3bd256d", 30)

    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    base = f"http://127.0.0.1:{port}"
    layers = "99" if backend == "metal" else "0"
    command = [server, "--model", model, "--host", "127.0.0.1", "--port", str(port),
               "--ctx-size", "512", "--parallel", "1", "--n-gpu-layers", layers]
    with subprocess.Popen(command, cwd=server.parent) as process:
        try:
            deadline = time.monotonic() + 90
            while time.monotonic() < deadline:
                if process.poll() is not None:
                    raise SystemExit(f"Server exited during startup ({process.returncode})")
                try:
                    with urllib.request.urlopen(base + "/health", timeout=2) as response:
                        if json.load(response)["status"] == "ok":
                            break
                except urllib.error.HTTPError as error:
                    if error.code != 503:
                        raise
                except (urllib.error.URLError, TimeoutError):
                    pass  # The listener may still be starting.
                time.sleep(0.5)
            else:
                raise TimeoutError("Server did not become ready")

            payload = {"prompt": "Once upon a time", "n_predict": 8, "temperature": 0, "stream": False}
            request = urllib.request.Request(base + "/completion", data=json.dumps(payload).encode(),
                                             headers={"Content-Type": "application/json"})
            with urllib.request.urlopen(request, timeout=30) as response:
                result = json.load(response)
            if result["timings"]["predicted_n"] < 1 or not result["content"].strip():
                raise SystemExit(f"Empty completion: {result}")
            print("Completion:", repr(result["content"]))
        finally:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()


def benchmark_summary(records, backend, logs):
    # A Metal build can complete requests on CPU when no usable GPU is found.
    expected = ["cpu", "metal"] if backend == "metal" else ["default"]
    if [row["variant"] for row in records] != expected:
        raise ValueError("Missing or unexpected benchmark variants")
    lines = [
        "### Qwen3.5-4B Q6_K on " + os.environ.get("RUNNER_OS", sys.platform),
        "",
        "One warm batch, sequential requests, prompt caching enabled. Throughput includes prompt processing.",
        "",
        "| Backend | Valid descriptions | Batch time | Output tokens/s | GPU layers |",
        "| --- | ---: | ---: | ---: | ---: |",
    ]
    for row in records:
        name = row["variant"]
        results = row["results"]
        if row["concurrency"] != 1 or len(results) != len(CASES) or not all(item["valid"] for item in results):
            raise ValueError(f"Incomplete or invalid file descriptions for {name}")
        layers = "CPU build"
        if backend == "metal":
            placements = re.findall(r"offloaded (\d+)/(\d+) layers to GPU", logs.get(name, ""))
            if not placements or (int(placements[-1][0]) > 0) != (name == "metal"):
                raise ValueError(f"Could not confirm layer placement for {name}")
            layers = "/".join(placements[-1])
        label = "Metal" if name == "metal" else "CPU"
        lines.append(f"| {label} | {len(results)}/{len(CASES)} | {row['elapsed_seconds']:.2f} s "
                     f"| {row['completion_tokens_per_second']:.2f} | {layers} |")
    if "Apple Paravirtual device" in logs.get("metal", ""):
        lines.extend(["", "This runner uses a virtual Apple GPU. Measure Metal speed on a physical Mac."])
    return "\n".join(lines)


def benchmark(server, backend, model, projector, temp):
    output = temp / "qwen.jsonl"
    command = [sys.executable, "tools/benchmark_llama.py", "--binary", server, "--backend", backend,
               "--model", model, "--mmproj", projector, "--rounds", "1", "--cache-prompt", "--output", output]
    if backend == "metal":
        command += ["--variants", Path(__file__).with_name("metal-variants.json")]
    logs = {}
    try:
        subprocess.run(command, check=True)
    finally:
        for log in temp.glob("qwen-0-*.log"):
            print(log.name)
            text = log.read_text(encoding="utf-8", errors="replace")
            logs[log.stem.removeprefix("qwen-0-")] = text
            for line in text.splitlines():
                if any(word in line.lower() for word in ("offloaded", "device", "error", "failed", "eval time =")):
                    print(line)
    rows = [json.loads(line) for line in output.read_text().splitlines()]
    summary = benchmark_summary(rows, backend, logs)
    print(summary)
    if path := os.environ.get("GITHUB_STEP_SUMMARY"):
        with open(path, "a", encoding="utf-8") as stream:
            print(summary, file=stream)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("backend", choices=("cpu", "metal"))
    parser.add_argument("--qwen", action="store_true", help="Download the QuickFiles model and time file descriptions")
    args = parser.parse_args()
    exe = "llama-server.exe" if os.name == "nt" else "llama-server"
    builds = list(Path("build/llama").resolve().glob(f"*-{args.backend}-*/bin/{exe}"))
    if len(builds) != 1:
        raise SystemExit(f"Expected one {args.backend} server under build/llama, found {len(builds)}")
    server = builds[0]
    backend = server.with_name("quickfiles-backend.txt").read_text(encoding="ascii").strip()
    if backend != args.backend:
        raise SystemExit(f"Unexpected backend tag: {backend!r}")
    if sys.platform == "darwin":
        arch = "arm64" if backend == "metal" else "x86_64"
        subprocess.run(["lipo", server, "-verify_arch", arch], check=True)

    with tempfile.TemporaryDirectory(dir=os.environ.get("RUNNER_TEMP")) as directory:
        temp = Path(directory)
        if not args.qwen:
            smoke_test(server, backend, temp)
            return
        if backend == "metal":
            subprocess.run([server, "--list-devices"], check=True)
            subprocess.run(["sysctl", "hw.memsize", "hw.logicalcpu", "kern.hv_vmm_present"])
        model = json.loads(Path("models/settings.json").read_text(encoding="utf-8"))["model"]
        for info in (model, model["mmproj"]):
            fetch_model(temp / info["filename"], info["url"], info["sha256"], 600)
        benchmark(server, backend, temp / model["filename"], temp / model["mmproj"]["filename"], temp)


if __name__ == "__main__":
    main()
