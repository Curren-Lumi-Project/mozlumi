"""Package a private macOS model over the pinned runtime, leaving other OSes alone."""

import hashlib
from pathlib import Path
import shutil
import sys

MODEL = "curren-v1-small-Q5_K_M.gguf"
SHA256 = "3315908e950d630f6184740b5231d35afda1e4bb7875fda69b114d0babdecf20"
SOURCE = "https://huggingface.co/Miwa-Keita/zenz-v3.2-small"
LICENSE = "https://creativecommons.org/licenses/by-sa/4.0/"
CHANGE = ("Curren v1 was fine-tuned from Miwa-Keita/zenz-v3.2-small for "
          "Mozlumi to correct typing errors. The model weights were modified.")
NOTICE = f"""Curren v1 small (Q5_K_M)
{CHANGE}
Original model by Miwa-Keita: {SOURCE}
Original revision: 2f5133077880a21e1da9f347b42c32b96d829fb4
Included model: models/{MODEL}
Both the original model and Curren v1 are licensed under
Creative Commons Attribution-ShareAlike 4.0 International (CC BY-SA 4.0).
{LICENSE}
"""


def replace_once(text, begin, end, replacement):
    i = text.index(begin)
    j = text.index(end, i)
    if text.count(begin) != 1:
        raise ValueError(f"Ambiguous section: {begin}")
    return text[:i] + replacement + text[j:]


def assets(base, notices, credits):
    # Preserve the build identity of the executable. The original model pin
    # records the upstream runtime inputs, not a second packaged GGUF.
    fields = {
        "model_repository": "local/curren-v1-small",
        "model_revision": SHA256,
        "model_remote_file": MODEL,
        "model_output_file": MODEL,
        "model_sha256": SHA256,
    }
    lines = base.read_text().splitlines()
    for key, value in fields.items():
        index, = [i for i, s in enumerate(lines) if s.startswith(key + "=")]
        lines[index] = "runtime_input_" + lines[index]
        lines.append(f"{key}={value}")
    yield "BUILD-CONTRACT.txt", "\n".join(lines) + "\n"
    yield "licenses/curren-v1.txt", NOTICE
    text = replace_once(notices.read_text(), "## Zenz v3.2 small GGUF",
                        "## llama.cpp / ggml runtime", "## " + NOTICE + "\n")
    yield "licenses/THIRD_PARTY_NOTICES.md", text.replace(
        "the bundled Zenz GGUF model", "the bundled Curren GGUF model")
    yield "credits_en.html", replace_once(
        credits.read_text(), '<span class="title">Zenz v3.2 small GGUF</span>',
        '</div>\n</div>', f'''<span class="title">Curren v1 small GGUF</span>
<span class="homepage"><a href="{SOURCE}">Original model</a></span>
<div class="licence">
<p>{CHANGE}</p>
<p>Original model by Miwa-Keita: <a href="{SOURCE}">{SOURCE}</a></p>
<p>Original model and Curren v1: <a href="{LICENSE}">Creative Commons Attribution-ShareAlike 4.0 International (CC BY-SA 4.0)</a></p>
''')


def check_model(path):
    if path.name != MODEL or hashlib.sha256(path.read_bytes()).hexdigest() != SHA256:
        raise ValueError("Unexpected Curren v1 filename or SHA-256")


def main():
    mode, src, base, notices, credits, dest = sys.argv[1:]
    src, dest = Path(src), Path(dest)
    if mode not in ("stage", "verify"):
        raise ValueError("Expected stage or verify")
    check_model(src)
    model = dest / "models" / MODEL
    if mode == "stage":
        model.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, model)
    elif list(dest.parent.rglob("*.gguf")) != [model]:
        raise ValueError("Expected exactly one packaged GGUF")
    check_model(model)
    for name, text in assets(Path(base), Path(notices), Path(credits)):
        path = dest / name
        if mode == "stage":
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(text.encode())
        elif name == "credits_en.html":
            path = dest.parent / name
        if path.read_bytes() != text.encode():
            raise ValueError(f"Unexpected packaged {name}")


if __name__ == "__main__":
    main()
