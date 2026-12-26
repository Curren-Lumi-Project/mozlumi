"""Windows CI: audit both workers before exporting a new x64 binary."""
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import secrets
import socket
import subprocess as sp
import time

from fetch_model import fetch
from runtime_lock import ROOT, read_lock

lock = read_lock(ROOT)
w = lock["windows"]
up = w["upstream"]
root = Path(os.environ["RUNNER_TEMP"]) / "llama"
build = root.parent / "llama-build"
out = Path("out/windows-x64-runtime")
out.mkdir(parents=True, exist_ok=True)


def pin(data, expected):
    actual = hashlib.sha256(data).hexdigest()
    if actual != expected.lower():
        raise ValueError(f"SHA256 {actual} != {expected}")
    print("verified", actual)


def run(*args):
    sp.run(args, check=True)


assert up == lock["macos"]["upstream"]
run("git", "-c", "core.autocrlf=false", "clone", "--depth", "1", "--branch",
    up["tag"], up["repository"], root)
assert sp.check_output(["git", "rev-parse", "HEAD"], cwd=root).decode().strip() == up["commit"]
pin(sp.check_output(["git", "ls-tree", "-r", "--full-tree", "HEAD"], cwd=root),
    "41d7b2f2a97d3f9afcf8fda5a5bea1ae577294ea5c250b31789cdfc9941683ca")
for key in ("tokenizer", "dual_liveness", "spec_v1"):
    item = lock["patches"][key]
    patch = Path(item["file"]).resolve()
    pin(patch.read_bytes(), item["sha256"])
    run("git", "-C", root, "-c", "core.autocrlf=false", "apply", patch)
for name, key in [("src/llama-vocab.cpp", "patched_vocab_sha256"),
                  ("tools/server/main.cpp", "patched_main_sha256"),
                  ("tools/server/server.cpp", "patched_server_sha256"),
                  ("tools/server/server-mozlumi.h", "spec_header_sha256")]:
    pin((root / name).read_bytes(), lock["macos"][key])
model = Path(lock["model"]["windows_file"]).resolve()
fetch(lock["model"], model)
pin(model.read_bytes(), lock["model"]["sha256"])
old = Path(w["x64"]["path"]).resolve()
pin(old.read_bytes(), w["x64"]["sha256"])
flags = "BUILD_SHARED_LIBS GGML_NATIVE GGML_OPENMP GGML_BLAS GGML_CPU_KLEIDIAI GGML_CUDA GGML_VULKAN GGML_METAL GGML_BACKEND_DL LLAMA_BUILD_UI LLAMA_USE_PREBUILT_UI LLAMA_OPENSSL LLAMA_BUILD_TESTS LLAMA_BUILD_EXAMPLES LLAMA_BUILD_MTMD"
run("cmake", "-S", root, "-B", build, "-G", "Visual Studio 17 2022", "-A", "x64",
    "-DCMAKE_CXX_FLAGS=/utf-8 /EHsc", "-DLLAMA_BUILD_SERVER=ON",
    *["-D" + name + "=OFF" for name in flags.split()])
run("cmake", "--build", build, "--config", "Release", "--target", "llama-server",
    "--parallel", "3")
exe = next(build.rglob("llama-server.exe"))
vs = sp.check_output([r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe",
                      "-latest", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                      "-property", "installationPath"], text=True).strip()
dump = sorted(Path(vs).glob("VC/Tools/MSVC/*/bin/Hostx64/x64/dumpbin.exe"))[-1]


def audit(path, spec):
    pe = sp.check_output([dump, "/headers", "/imports", path], text=True, errors="replace")
    assert "8664 machine (x64)" in pe
    imports = sorted(set(re.findall(r"(?im)^\s*([\w.-]+\.dll)\s*$", pe.lower())))
    assert imports and not any(s.startswith(("llama", "ggml")) for s in imports)
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    key = secrets.token_hex(24)
    log = root.parent / ("new.log" if spec else "old.log")
    env = os.environ.copy()
    if spec:
        env["MOZLUMI_SPEC_V1"] = "1"
    with log.open("wb") as stream:
        proc = sp.Popen([path, "-m", model, "--host", "127.0.0.1", "--port", str(port),
                         "--parallel", "1", "-t", "4", "-c", "512", "--cache-ram", "0",
                         "--api-key", key], env=env, stdout=stream, stderr=stream)
        try:
            for _ in range(240):
                assert proc.poll() is None
                try:
                    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=2)
                    conn.request("GET", "/health")
                    if conn.getresponse().status == 200:
                        break
                except OSError:
                    pass
                time.sleep(.25)
            else:
                raise RuntimeError("health timeout")
            addresses = sp.check_output(["pwsh", "-NoProfile", "-Command",
                f"(Get-NetTCPConnection -State Listen -OwningProcess {proc.pid}).LocalAddress"],
                text=True).split()
            assert addresses == ["127.0.0.1"], addresses
            if spec:
                conn = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
                conn.request("POST", "/mozlumi/v1/generate", json.dumps(dict(
                    prompt="\uee02\uee00アサ\uee01", draft="朝", timeout_ms=2000)),
                    {"Authorization": "Bearer " + key, "Content-Type": "application/json"})
                response = conn.getresponse()
                assert response.status == 200 and "content" in json.loads(response.read())
        finally:
            proc.kill()
            proc.wait()
    # CPU reporting varies across releases. Inspect the shipped PE code
    # itself, including 256-bit integer operations specific to AVX2.
    code = sp.check_output(["llvm-objdump", "-d", "--no-show-raw-insn", path],
                           text=True, errors="replace").lower()
    flags = {}
    for name, pattern in {
        "AVX2": r"\bvpmadd(?:ubsw|wd)\b[^\n]*ymm",
        "FMA": r"\bvfmadd\w+",
        "F16C": r"\bvcvt(?:ph2ps|ps2ph)\b",
        "BMI2": r"\b(?:pdep|pext|shlx|shrx|sarx|mulx|rorx|bzhi)[lq]?\b",
        "SSE4.2": r"\b(?:pcmp[ei]str[im]|pcmpgtq|crc32\w*)\b",
    }.items():
        flags[name] = len(re.findall(pattern, code))
    print(path.name, imports, addresses, flags)
    assert all(flags.values()), flags
    return dict(imports=imports, listener=addresses, cpu=flags,
                sha256=hashlib.sha256(path.read_bytes()).hexdigest())


before = audit(old, False)
after = audit(exe, True)
assert before["cpu"].keys() == after["cpu"].keys()
assert set(after["imports"]) <= set(before["imports"])
(out / "audit.json").write_text(json.dumps(dict(before=before, after=after), indent=2))
(out / exe.name).write_bytes(exe.read_bytes())
(out / "llama-server.exe.sha256").write_text(after["sha256"] + "  llama-server.exe\n")
print("x64 verified", after["sha256"])
