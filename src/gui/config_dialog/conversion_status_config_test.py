# Copyright 2026
# Licensed under the same terms as Mozc.

import os
from pathlib import Path
import sys


def main():
    binary = Path(sys.argv[1]).absolute()
    plugin = Path(sys.argv[2]).absolute()
    env = dict(os.environ,
               DYLD_FRAMEWORK_PATH=str(plugin.parents[2] / "lib"),
               MOZLUMI_QT_OFFSCREEN_PLUGIN=str(plugin))
    os.execve(binary, [str(binary), *sys.argv[3:]], env)


if __name__ == "__main__":
    main()
