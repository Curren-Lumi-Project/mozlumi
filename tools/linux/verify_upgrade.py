"""Debian CI only. Never install the prototype outside the test container."""
import hashlib
import os
from pathlib import Path
import pwd
import runpy
import shutil
import subprocess
import sys
import tempfile
import time

home = Path("/home/ime-test")
profile = home / ".config/mozlumi"
user = pwd.getpwnam("ime-test")
assert os.getuid() == 0 and Path("/out/installed_server_probe").exists()
package = Path(sys.argv[1])
version = sys.argv[2]
owner = dict(user=user.pw_uid, group=user.pw_gid, extra_groups=[], cwd=home,
             env=dict(PATH="/usr/bin:/bin", LANG="C.UTF-8", HOME=str(home),
                      XDG_CONFIG_HOME=str(home / ".config"),
                      XDG_RUNTIME_DIR=str(home / "runtime")))
for directory in (home / ".config", home / "runtime"):
    directory.mkdir(mode=0o700)
    os.chown(directory, user.pw_uid, user.pw_gid)


def processes():
    # Read /proc as the synthetic user, including in unprivileged Docker.
    result = subprocess.check_output(["python3", "-I", "-c", """
from pathlib import Path
for p in Path('/proc').glob('[0-9]*/exe'):
    try:
        path = str(p.readlink())
    except OSError:
        continue
    if path.startswith('/usr/lib/mozlumi/mozlumi_'):
        print(p.parent.name, path)
"""], text=True, **owner)
    return result.splitlines()


def hashes():
    result = {}
    for name in ("config1.db", "segment.db"):
        path = profile / name
        assert path.stat().st_size > 0
        result[name] = hashlib.sha256(path.read_bytes()).hexdigest()
    return result


def check_installer(work):
    # Import the exact helper extracted from the package. Supply only the
    # unpublished release's checksum here, outside the distributed package.
    tree = work / "package"
    subprocess.run(["dpkg-deb", "-x", package, tree], check=True)
    helper = tree / "usr/lib/mozlumi/install-update"
    entry = runpy.run_path(str(helper))["main"]
    os.environ["PKEXEC_UID"] = str(user.pw_uid)
    stage = home / package.name

    def invoke(src, expected, failure=None):
        shutil.copyfile(src, stage)
        os.chown(stage, user.pw_uid, user.pw_gid)
        entry.__globals__["official_checksum"] = lambda *_: expected
        sys.argv = [str(helper), str(stage), expected]
        try:
            assert entry() == 0
        except ValueError as error:
            assert failure and failure in str(error), error
            print("rejected:", error, flush=True)
        else:
            assert failure is None, failure

    invoke(package, "0" * 64, "SHA-256 mismatch")
    for name, arch, ver, error in [
            ("another-package", "amd64", version, "wrong package"),
            ("ibus-mozlumi", "arm64", version, "architecture"),
            ("ibus-mozlumi", "amd64", "1.0.0-1", "not newer")]:
        root = work / "fixture"
        (root / "DEBIAN").mkdir(parents=True, exist_ok=True)
        (root / "DEBIAN/control").write_text(
            f"Package: {name}\nVersion: {ver}\nArchitecture: {arch}\n"
            "Maintainer: Mozlumi\nDescription: CI fixture\n")
        test_deb = work / "test.deb"
        subprocess.run(["dpkg-deb", "--build", root, test_deb], check=True)
        if ver != version:
            stage = home / "Mozlumi_v1.0.0_build1_linux_amd64.deb"
        invoke(test_deb, hashlib.sha256(test_deb.read_bytes()).hexdigest(), error)
    stage = home / package.name
    invoke(package, Path(str(package) + ".sha256").read_text().split()[0])
    assert subprocess.run(["/usr/lib/mozlumi/install-update", stage, "0" * 64],
                          **owner).returncode == 2
    print("non-root rejected", flush=True)


with tempfile.TemporaryDirectory(dir="/var/lib") as work:
    renderer = subprocess.Popen(["xvfb-run", "-a", "/usr/lib/mozlumi/mozlumi_renderer"],
                                **owner)
    with subprocess.Popen(["/out/installed_server_probe"], text=True,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          **{**owner, "env": dict(owner["env"], MOZLUMI_PROBE_SEED="1")}) as client:
        try:
            for line in client.stdout:
                print(line, end="", flush=True)
                if line.strip() == "UPGRADE_READY":
                    break
            else:
                raise RuntimeError("could not prepare Build 121")
            before = hashes()
            old = processes()
            print("running before upgrade", old, flush=True)
            for name in ["mozlumi_server", "mozlumi_renderer"]:
                assert any(p.endswith("/" + name) for p in old)
            check_installer(Path(work))
            renderer.wait(timeout=15)
            after = processes()
            print("before resumed conversion", after, flush=True)
            assert not any("(deleted)" in p or p in old for p in after)
            assert hashes() == before, "config or learning changed"
            print("config1.db and segment.db SHA-256 unchanged", flush=True)
            print("continue", file=client.stdin, flush=True)
            print(client.stdout.read(), flush=True)
            assert client.wait(timeout=30) == 0
        finally:
            client.stdin.close()
    for _ in range(100):
        if not (home / "runtime/mozlumi_zenz/scorer.sock").exists():
            break
        time.sleep(.05)
