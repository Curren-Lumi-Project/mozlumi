#!/usr/bin/env python3
"""Stage the locked GGUF atomically. Never use an unverified local model."""
from __future__ import annotations

import argparse
import os
from pathlib import Path
import sys
import tempfile
from urllib.request import urlopen

from runtime_lock import ROOT, LockError, read_lock, require, verify_model


def fetch(model: dict, destination: Path) -> None:
    url = ("https://huggingface.co/" + model["repository"] + "/resolve/" +
           model["revision"] + "/" + model["remote_file"] + "?download=true")
    destination.parent.mkdir(parents=True, exist_ok=True)
    if destination.exists() or destination.is_symlink():
        verify_model(destination, model)
        return
    with tempfile.TemporaryDirectory(dir=destination.parent) as directory:
        partial = Path(directory) / "model.part"
        with urlopen(url, timeout=120) as response, partial.open("xb") as output:
            require(response.geturl().startswith("https://"), "insecure model redirect")
            while chunk := response.read(1024 * 1024):
                require(output.tell() + len(chunk) <= model["size"], "oversized model")
                output.write(chunk)
        verify_model(partial, model)
        os.replace(partial, destination)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--directory", type=Path, help="override the Windows staging directory")
    parser.add_argument("--check", action="store_true", help="verify without downloading")
    args = parser.parse_args()
    model = read_lock(ROOT)["model"]
    path = (args.directory / model["file"] if args.directory
            else ROOT / model["windows_file"])
    if not args.check:
        fetch(model, path)
    verify_model(path, model)
    print(f'{model["repository"]}@{model["revision"]} {model["file"]} '
          f'{model["size"]} SHA256={model["sha256"].lower()}')


if __name__ == "__main__":
    try:
        main()
    except (LockError, OSError, ValueError, KeyError) as exc:
        sys.exit(f"Model staging failed: {exc}")
