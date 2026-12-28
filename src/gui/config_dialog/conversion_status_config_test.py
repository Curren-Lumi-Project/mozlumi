# Copyright 2026
# Licensed under the same terms as Mozc.

import os
from pathlib import Path
import sys
import shutil


def main():
    binary = Path(sys.argv[1]).absolute()
    plugin = Path(sys.argv[2]).absolute()
    env = dict(os.environ,
               DYLD_FRAMEWORK_PATH=str(plugin.parents[2] / "lib"),
               MOZLUMI_QT_OFFSCREEN_PLUGIN=str(plugin))
    # Exercise bundle-relative model and notice discovery without looking
    # at an installed input method or loading actual model weights.
    resources = Path(env["TEST_TMPDIR"]) / "Contents" / "Resources"
    app = resources / "ConfigDialog.app" / "Contents" / "MacOS"
    app.mkdir(parents=True)
    runtime = resources / "ZenzRuntime"
    (runtime / "models").mkdir(parents=True)
    name = "curren-v2-small-Q5_K_M.gguf"
    (runtime / "models" / name).touch()
    (runtime / "BUILD-CONTRACT.txt").write_text(
        "model_repository=Curren-Lumi-Project/curren-v2-small-gguf\n"
        f"model_output_file={name}\n", encoding="utf-8")
    (resources / "credits_en.html").touch()
    local = app / "ConfigDialog"
    shutil.copy2(binary, local)
    os.execve(local, [str(local), *sys.argv[3:]], env)


if __name__ == "__main__":
    main()
