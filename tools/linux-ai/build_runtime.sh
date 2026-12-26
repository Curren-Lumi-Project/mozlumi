#!/usr/bin/env bash
set -euo pipefail

root=$(cd "$(dirname "$0")/../.." && pwd)
out="$root/out/linux-ai-runtime"
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
mac="$root/src/mac/installer/zenz_runtime/build_universal_runtime.zsh"
cd "$root"
[[ $(uname -sm) == 'Linux x86_64' ]]
mkdir -p "$out"
python3 tools/zenz_runtime/fetch_model.py

# Read the pinned Mac contract without sourcing a platform-specific script.
python3 - "$mac" "$scratch" <<'PY'
import hashlib
import json
import re
from pathlib import Path
import sys

mac, scratch = map(Path, sys.argv[1:])
source = mac.read_text()
lock = json.loads(Path("src/zenz_runtime/llama_runtime.lock.json").read_text())

def mac_value(name):
    return re.search(r'^' + name + r'="([^"]+)"$', source, re.M)[1]

def pin(path, expected, name):
    actual = hashlib.file_digest(Path(path).open("rb"), "sha256").hexdigest()
    if actual != expected.lower():
        raise SystemExit(f"SHA-256 mismatch: {name}")
    print(f"{name}={actual}")

upstream = lock["macos"]["upstream"]
if (mac_value("LLAMA_TAG"), mac_value("LLAMA_COMMIT")) != (
    "v0.7.0", "620d2225cc436ab0b001e3200e590e3b286ef9ab"
):
    raise SystemExit("Unexpected llama.cpp revision")
for key in ("repository", "tag", "commit"):
    if upstream[key] != mac_value("LLAMA_" + key.upper()):
        raise SystemExit(f"Mac lock mismatch: {key}")
(scratch / "upstream").write_text("\n".join(upstream[key] for key in (
    "repository", "tag", "commit"
)) + "\n")
patches = []
for name, mac_hash in (("tokenizer", "PATCH_SHA256"),
                       ("spec_v1", "SPEC_PATCH_SHA256"),
                       ("dual_liveness", "DUAL_LIVENESS_PATCH_SHA256")):
    patch = lock["patches"][name]
    pin(patch["file"], mac_value(mac_hash), name)
    if patch["sha256"].lower() != mac_value(mac_hash):
        raise SystemExit(f"Mac lock mismatch: {name}")
    if name != "dual_liveness":
        patches.append(str(Path(patch["file"]).resolve()))
(scratch / "patches").write_text("\n".join(patches) + "\n")
model = lock["model"]
pin(model["windows_file"], model["sha256"], "model")
if model["sha256"].lower() != mac_value("MODEL_SHA256"):
    raise SystemExit("Mac model lock mismatch")
(scratch / "model").write_text(str(Path(model["windows_file"]).resolve()) + "\n")
options = re.search(r'^COMMON_ARGS=\(\n(.*?)^\)$', source, re.M | re.S)[1].split()
for key in ("METAL", "ACCELERATE"):
    options[options.index(f"-DGGML_{key}=ON")] = f"-DGGML_{key}=OFF"
if "-DGGML_NATIVE=OFF" not in options:
    raise SystemExit("Expected GGML_NATIVE=OFF")
(scratch / "cmake-args").write_text("\n".join(options) + "\n")
files = {"src/llama-vocab.cpp": "PATCHED_SOURCE_SHA256",
         "tools/server/server.cpp": "SPEC_SERVER_SHA256",
         "tools/server/server-mozlumi.h": "SPEC_HEADER_SHA256"}
(scratch / "patched.sha256").write_text("".join(
    f"{mac_value(key)}  {path}\n" for path, key in files.items()
))
PY
mapfile -t upstream < "$scratch/upstream"
mapfile -t options < "$scratch/cmake-args"
source="$scratch/llama.cpp"
git clone --depth 1 --branch "${upstream[1]}" "${upstream[0]}" "$source"
[[ $(git -C "$source" rev-parse HEAD) == "${upstream[2]}" ]]
# Pin the full upstream tree (paths, modes and blob IDs) before patching.
git -C "$source" ls-tree -r --full-tree HEAD | sha256sum > "$scratch/tree.sha256"
grep -Fx '41d7b2f2a97d3f9afcf8fda5a5bea1ae577294ea5c250b31789cdfc9941683ca  -' "$scratch/tree.sha256"
cmake -S "$source" -B "$scratch/build" "${options[@]}" \
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
while IFS= read -r patch; do
  git -C "$source" apply --check "$patch"
  git -C "$source" apply "$patch"
done < "$scratch/patches"
(cd "$source" && sha256sum -c "$scratch/patched.sha256")
cmake --build "$scratch/build" --target llama-server --parallel "${JOBS:-2}"

install -m 755 "$scratch/build/bin/llama-server" "$out/llama-server"
install -m 644 "$source/LICENSE" "$out/llama.cpp-LICENSE.txt"
(
  cd "$out"
  sha256sum llama-server > llama-server.sha256
  {
    printf 'llama.cpp %s %s\n' "${upstream[1]}" "${upstream[2]}"
    printf '%s\n' "${options[@]}"
    printf 'dual_liveness=verified_but_macos_only\n'
    grep -E '^GGML_(SSE42|AVX|AVX2|BMI2|FMA|F16C):BOOL=' "$scratch/build/CMakeCache.txt"
    grep -oE -- '-m(sse4\.2|avx2?|bmi2|fma|f16c)( |")' "$scratch/build/compile_commands.json" |
      tr -d ' "' | sort -u
    file ./llama-server
    ldd ./llama-server
  } | tee runtime-build.txt
)
smoke="$scratch/smoke"
mkdir "$smoke"
cp "$out/llama-server" "$root/tools/linux-ai/"{bench.py,run.sh,smoke.tsv} "$smoke/"
cp "$(cat "$scratch/model")" "$smoke/"
(cd "$smoke" && ./run.sh --smoke && cat result.txt)
if ! (cd "$smoke" && python3 -B bench.py --probe-avx2) 2>&1 | tee -a "$out/runtime-build.txt"; then
  printf '%s\n' 'QEMU Haswell,-avx2: inconclusive; runtime artifact retained' |
    tee -a "$out/runtime-build.txt"
fi
