#!/usr/bin/env python3
"""Measure the loopback HTTP spec-v1 worker, without using an IME profile."""

import argparse
import csv
import ctypes
import hashlib
import http.client
import json
import math
import os
from pathlib import Path
import platform
import resource
import secrets
import signal
import socket
import statistics
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent
MODEL = "zenz-v3.2-small-Q5_K_M.gguf"
CONTEXT = "\uee02"
READING = "\uee00"
OUTPUT = "\uee01"
CPU_FLAGS = {"sse4_2", "avx", "avx2", "fma", "f16c", "bmi2"}
# The score request forces the reading and lets the model generate the value.
TYPO_READINGS = ["デンシャア", "デンシャ", "デンシヤ", "デンジャ", "テンシャ"]
INTERRUPTED = False


class HttpError(RuntimeError):
    def __init__(self, message, status):
        super().__init__(message)
        self.status = status


class ServerExit(RuntimeError):
    def __init__(self, status):
        super().__init__(f"llama-server exited with status {status}")
        self.status = status


def request_stop(_signum, _frame):
    global INTERRUPTED
    INTERRUPTED = True


def check_interrupt():
    if INTERRUPTED:
        raise InterruptedError("Measurement interrupted")


def input_path(name):
    path = ROOT / name
    if not path.is_file() or path.is_symlink():
        raise ValueError(f"Expected a regular file in this folder: {name}")
    return path


def verify_inputs():
    for name in ("llama-server", MODEL):
        expected, recorded_name = input_path(name + ".sha256").read_text().split()
        with input_path(name).open("rb") as stream:
            actual = hashlib.file_digest(stream, "sha256").hexdigest()
        if recorded_name != name or actual != expected.lower():
            raise ValueError(f"SHA-256 mismatch: {name}")


def available_memory():
    for line in Path("/proc/meminfo").read_text().splitlines():
        if line.startswith("MemAvailable:"):
            return int(line.split()[1])
    raise ValueError("Cannot determine available RAM from /proc/meminfo")


def check_memory():
    if available_memory() < 500 * 1024:
        raise ValueError("At least 500 MiB of available memory is required")


def cpu_flags():
    processors = [
        set(line.partition(":")[2].split())
        for line in Path("/proc/cpuinfo").read_text().splitlines()
        if line.partition(":")[0].strip() == "flags"
    ]
    return set.intersection(*processors) if processors else set()


def load_cases(name, expected):
    with input_path(name).open(encoding="utf-8", newline="") as stream:
        cases = list(csv.reader(stream, delimiter="\t", quoting=csv.QUOTE_NONE))
    if len(cases) != expected or len({row[0] for row in cases if row}) != expected:
        raise ValueError(f"Expected {expected} unique case IDs in {name}")
    for row in cases:
        if (len(row) != 5 or not all(row[:4]) or not row[1].startswith(CONTEXT)
                or row[1].count(READING) != 1 or not row[1].endswith(OUTPUT)):
            raise ValueError(f"Bad case format in {name}")
    if not any(row[4] for row in cases):
        raise ValueError("Missing two-candidate ranking cases")
    return cases


def rss_kib(pid):
    for line in Path(f"/proc/{pid}/status").read_text().splitlines():
        if line.startswith("VmRSS:"):
            return int(line.split()[1])
    raise ValueError("Cannot measure llama-server RSS")


class Server:
    def __init__(self, threads, scratch, prefix=()):
        port_socket = socket.socket()
        with port_socket:
            port_socket.bind(("127.0.0.1", 0))
            self.port = port_socket.getsockname()[1]
        self.secret = secrets.token_hex(32)
        self.log = scratch / "server.log"
        args = [*prefix, str(input_path("llama-server")), "-m", str(input_path(MODEL)),
                "-c", "512", "-t", str(threads), "--cache-ram", "0",
                "--host", "127.0.0.1", "--port", str(self.port), "--api-key", self.secret]
        env = {"PATH": "/usr/bin:/bin", "HOME": str(scratch), "TMPDIR": str(scratch),
               "XDG_CACHE_HOME": str(scratch), "XDG_CONFIG_HOME": str(scratch),
               "XDG_DATA_HOME": str(scratch), "LC_ALL": "C.UTF-8", "MOZLUMI_SPEC_V1": "1"}
        parent = os.getpid()
        libc = ctypes.CDLL(None)

        def die_with_parent():
            # Linux PR_SET_PDEATHSIG also covers abrupt termination of bench.py.
            # The PID check closes the race before the signal is installed.
            if libc.prctl(1, signal.SIGKILL, 0, 0, 0) or os.getppid() != parent:
                os._exit(125)

        self.started = time.perf_counter()
        with self.log.open("wb") as log:
            self.process = subprocess.Popen(
                args, cwd=scratch, env=env, stdin=subprocess.DEVNULL,
                stdout=log, stderr=log, start_new_session=True, preexec_fn=die_with_parent,
            )

    def __enter__(self):
        return self

    def __exit__(self, _kind, _value, _traceback):
        if self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()

    def call(self, path, payload=None, timeout=4):
        method, body = "GET", None
        if payload is not None:
            method = "POST"
            body = json.dumps(payload, ensure_ascii=False, separators=(",", ":")).encode()
        headers = {"Authorization": f"Bearer {self.secret}", "Connection": "close",
                   "User-Agent": "mozc_zenz_scorer/1.0",
                   "Content-Type": "application/json; charset=utf-8"}
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=timeout)
        try:
            connection.request(method, path, body, headers)
            response = connection.getresponse()
            if response.status != 200:
                raise HttpError(f"HTTP {response.status}", response.status)
            raw = response.read(1_048_577)
            if len(raw) > 1_048_576:
                raise HttpError("HTTP response exceeds 1 MiB", response.status)
            try:
                data = json.loads(raw)
            except (ValueError, UnicodeError) as exc:
                raise HttpError("Invalid JSON in HTTP response", response.status) from exc
            if not isinstance(data, dict):
                raise HttpError("Expected a JSON object in HTTP response", response.status)
            return data
        finally:
            connection.close()

    def ensure_running(self):
        status = self.process.poll()
        if status is not None:
            raise ServerExit(status)

    def wait_ready(self):
        while time.perf_counter() - self.started < 90:
            check_interrupt()
            self.ensure_running()
            try:
                if self.call("/health", timeout=0.25).get("status") == "ok":
                    self.ensure_running()
                    return (time.perf_counter() - self.started) * 1000
            except (OSError, HttpError, http.client.HTTPException):
                pass
            time.sleep(0.02)
        raise TimeoutError("llama-server did not become ready within 90 s")

    def diagnostics(self):
        return "\n".join(
            self.log.read_text(errors="replace").replace(self.secret, "[redacted]")
            .splitlines()[-20:]
        )


def generate(server, prompt, draft, budget):
    response = server.call("/mozlumi/v1/generate", {
        "timeout_ms": budget, "prompt": prompt, "draft": draft,
    })
    content = response.get("content")
    if not isinstance(content, str):
        raise HttpError("Missing spec-v1 generated text", 200)
    end = min((i for i, char in enumerate(content)
               if char in "\r\n" or "\uee00" <= char <= "\uee0f"), default=len(content))
    return content[:end].strip(" \t\r\n\f\v")[:256]


def score(server, prefix, candidates, budget):
    response = server.call("/mozlumi/v1/score", {
        "timeout_ms": budget,
        "jobs": [{"prompt": prefix, "forced": candidate} for candidate in candidates],
    })
    scores = response.get("results")
    if not isinstance(scores, list) or len(scores) != len(candidates):
        raise HttpError("Unexpected spec-v1 score count", 200)
    if not all(isinstance(s, dict) and s.get("ok") is True and isinstance(s.get("value"), str)
               and all(isinstance(s.get(key), (float, int)) and math.isfinite(s[key])
                       for key in ("forced_logprob", "value_logprob")) for s in scores):
        raise HttpError("Invalid spec-v1 score", 200)
    return scores


def measure(server, case, request, strict):
    check_interrupt()
    server.ensure_running()
    start = time.perf_counter()
    try:
        result = {"response": request()}
    except (HttpError, OSError, http.client.HTTPException) as exc:
        server.ensure_running()
        if strict:
            raise
        status = exc.status if isinstance(exc, HttpError) else None
        kind = "timeout" if status == 408 or isinstance(exc, TimeoutError) else "error"
        result = {"failure": {"kind": kind, "http_status": status, "message": str(exc)}}
    elapsed = (time.perf_counter() - start) * 1000
    server.ensure_running()
    return {"case": case, "ms": elapsed, **result}


def stats(rows):
    times = sorted(row["ms"] for row in rows)
    return {"count": len(times), "mean_ms": statistics.mean(times),
            "median_ms": statistics.median(times),
            "p95_ms": times[math.ceil(len(times) * 0.95) - 1],
            "max_ms": times[-1], "over_1500_ms": sum(t > 1500 for t in times),
            "timed_out": sum(row.get("failure", {}).get("kind") == "timeout" for row in rows),
            "errors": sum(row.get("failure", {}).get("kind") == "error" for row in rows)}


def benchmark(threads, cases, scratch, smoke, production_budget):
    check_memory()
    generation_ms, score_ms = (1000, 699) if production_budget else (2000, 2000)
    with Server(threads, scratch) as server:
        try:
            startup = server.wait_ready()
            initial = rss_kib(server.process.pid)
            batches = {"generate": [], "rank_2": [], "typo_5": []}
            mismatches = []
            for case, prompt, draft, expected, alternate in cases:
                row = measure(server, case,
                              lambda: generate(server, prompt, draft, generation_ms), smoke)
                batches["generate"].append(row)
                if row.get("response") != expected:
                    mismatches.append({"case": case, "mac": expected,
                                       "linux": row.get("response"),
                                       **({"failure": row["failure"]} if "failure" in row else {})})
                prefix, reading = prompt.split(READING)
                prefix += READING
                if alternate:
                    batches["rank_2"].append(measure(
                        server, case, lambda: score(server, prefix,
                                                    [reading + draft, reading + alternate], score_ms),
                        smoke,
                    ))
                batches["typo_5"].append(measure(
                    server, case, lambda: score(server, CONTEXT + READING,
                                                [r + OUTPUT for r in TYPO_READINGS], score_ms),
                    smoke,
                ))
            check_interrupt()
            return {
                "threads": threads, "startup_ms": startup, "rss_ready_kib": initial,
                "rss_done_kib": rss_kib(server.process.pid),
                "mac_matches": None if smoke else len(cases) - len(mismatches),
                "differences": [] if smoke else mismatches,
                "stats": {name: stats(rows) for name, rows in batches.items()},
                "samples": batches,
            }
        except (ValueError, RuntimeError, OSError, http.client.HTTPException):
            print(server.diagnostics(), file=sys.stderr)
            raise


def probe_avx2(scratch):
    # QEMU linux-user exposes its guest CPUID with AVX2 disabled. If startup
    # alone succeeds, also test actual generation rather than trusting --version.
    check_memory()
    with Server(2, scratch, ("/usr/bin/qemu-x86_64", "-cpu", "Haswell,-avx2")) as server:
        try:
            server.wait_ready()
            generate(server, CONTEXT + READING + "アサノヒカリ" + OUTPUT, "朝の光", 2000)
        except (ServerExit, OSError, HttpError, http.client.HTTPException) as exc:
            time.sleep(0.2)
            status = server.process.poll()
            if status not in (-signal.SIGILL, 128 + signal.SIGILL):
                print(server.diagnostics(), file=sys.stderr)
                raise RuntimeError(f"QEMU probe inconclusive: {exc} (exit {status})") from exc
            print(f"QEMU Haswell,-avx2: SIGILL (exit {status})")
        else:
            print("QEMU Haswell,-avx2: startup and spec-v1 generation succeeded")


def save_result(results, scratch):
    lines = ["Mozlumi Zenz Linux amd64", results["mode"],
             "RSS in MiB, time in ms. P95 uses nearest rank.",
             "2000 ms worker budget unless production budgets selected."]
    for run in results["runs"]:
        lines.extend([
            f"{run['threads']} threads | ready {run['startup_ms']:.1f} ms | "
            f"RSS {run['rss_ready_kib'] / 1024:.1f} -> {run['rss_done_kib'] / 1024:.1f} MiB",
            "phase       n    mean  median     P95     max   >1500 timeout   error",
        ])
        for phase, s in run["stats"].items():
            lines.append(
                f"{phase:9} {s['count']:3d} {s['mean_ms']:7.1f} {s['median_ms']:7.1f} "
                f"{s['p95_ms']:7.1f} {s['max_ms']:7.1f} {s['over_1500_ms']:7d} "
                f"{s['timed_out']:7d} {s['errors']:7d}"
            )
        if run["mac_matches"] is not None:
            lines.append(f"Mac spec-v1 exact matches: {run['mac_matches']}/170 "
                         "(differences in result.json)")
    files = {"result.txt": "\n".join(lines) + "\n",
             "result.json": json.dumps(results, ensure_ascii=False, indent=2) + "\n"}
    for name, content in files.items():
        path = scratch / name
        path.write_text(content, encoding="utf-8")
        path.replace(ROOT / name)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--smoke", action="store_true", help="run five synthetic CI cases")
    modes.add_argument("--probe-avx2", action="store_true", help="CI only, requires QEMU")
    parser.add_argument("--production-budget", action="store_true",
                        help="limit spec-v1 requests to roughly the IME's first-attempt budgets")
    args = parser.parse_args()
    if platform.system() != "Linux" or platform.machine() != "x86_64":
        raise ValueError("This benchmark requires Linux x86_64")
    check_memory()
    flags = cpu_flags()
    if missing := sorted(CPU_FLAGS - flags):
        raise ValueError("Runtime requires these missing CPU flags: " + ", ".join(missing))
    if not (args.smoke or args.probe_avx2):
        verify_inputs()
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    for signum in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
        signal.signal(signum, request_stop)
    with tempfile.TemporaryDirectory(prefix=".bench-", dir=ROOT) as work:
        scratch = Path(work)
        if args.probe_avx2:
            probe_avx2(scratch)
            return
        cases = load_cases("smoke.tsv" if args.smoke else "cases.tsv", 5 if args.smoke else 170)
        runs = []
        for threads in (2, 4):
            check_interrupt()
            print(f"Measuring {threads} threads...", flush=True)
            runs.append(benchmark(threads, cases, scratch, args.smoke, args.production_budget))
        save_result({"mode": "Synthetic smoke" if args.smoke else "170 Mac comparison cases",
                     "production_budget": args.production_budget,
                     "cpu_flags": sorted(flags), "runs": runs}, scratch)
        print("Wrote result.txt and result.json")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, RuntimeError, OSError, http.client.HTTPException) as error:
        sys.exit(str(error))
