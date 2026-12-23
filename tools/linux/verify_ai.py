"""Only for the disposable Debian install test, never the user's session."""
import os
from pathlib import Path
import signal
import socket
import stat
import struct
import subprocess
import time

LIB = Path("/usr/lib/mozlumi")
SOCK = Path(os.environ["XDG_RUNTIME_DIR"]) / "mozlumi_zenz/scorer.sock"


def pids(binary):
    result = []
    for link in Path("/proc").glob("[0-9]*/exe"):
        try:
            if link.readlink() == LIB / binary:
                result.append(int(link.parent.name))
        except (FileNotFoundError, PermissionError, ProcessLookupError):
            continue
    return result


def wait_for_exit(*names):
    for _ in range(100):
        if not any(pids(name) for name in names):
            return
        time.sleep(.05)
    raise RuntimeError(f"orphaned process: {names}")


def request(kind, prompt, draft=""):
    prompt, draft = prompt.encode(), draft.encode()
    header = struct.pack("<IHHIIIII", 0x315A4E5A, 1, kind, 72, 4000, 256,
                         len(prompt), len(draft))
    with socket.socket(socket.AF_UNIX) as client:
        client.settimeout(6)
        client.connect(str(SOCK))
        client.sendall(header + prompt + draft)
        with client.makefile("rb") as stream:
            fields = struct.unpack("<IHHIIIII", stream.read(28))
            assert fields[:4] == (0x315A4E5A, 1, 2, 72)
            _, _, _, _, status, latency, size, debug_size = fields
            value = stream.read(size)
            debug = stream.read(debug_size).decode()
            print(debug, latency, "ms", flush=True)
            assert status == 0 and len(value) == size and size > 0
            return debug


def check_runtime():
    assert stat.S_IMODE(SOCK.parent.stat().st_mode) == 0o700
    assert stat.S_IMODE(SOCK.stat().st_mode) == 0o600
    assert request(3, "\uee02\uee00ニホンゴ\uee01", "日本語") == "spec_generate"
    batch = "\uee0fZTB1\uee02\uee00\uee0eハル\uee01春\uee0eハル\uee01貼る"
    assert request(4, batch).startswith("typo_batch_2_of_2_spec")


if __name__ == "__main__":
    assert os.getuid() != 0 and Path.home() == Path("/home/ime-test")
    children = ("mozc_zenz_scorer", "mozc_zenz_guard", "llama-server")
    wait_for_exit(*children, "mozlumi_server")
    with subprocess.Popen(["/out/installed_server_probe"], text=True,
                          env=dict(os.environ, MOZLUMI_PROBE_AI="1"),
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE) as probe:
        for target in ("mozc_zenz_scorer", "mozlumi_server"):
            for line in probe.stdout:
                print(line, end="", flush=True)
                if line.strip() == "AI_READY":
                    break
            else:
                raise RuntimeError("No AI response from installed converter")
            check_runtime()
            for program in (*children, "mozlumi_server"):
                assert len(pids(program)) == 1, program
            pid, = pids(target)
            os.kill(pid, signal.SIGKILL)
            wait_for_exit(*children)
            print(target, "killed, cleanup OK", flush=True)
            print("continue", file=probe.stdin, flush=True)
        assert probe.wait(timeout=10) == 0
