"""Debian CI only. Never install the prototype outside the test container."""
import hashlib
import os
from pathlib import Path
import pwd
import runpy
import shutil
import signal
import subprocess
import sys
import tempfile
import time

from Xlib import X, display, error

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
    if path.startswith('/usr/lib/mozlumi/'):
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


def renderer_pids():
    return [int(line.split()[0]) for line in processes()
            if line.endswith("/mozlumi_renderer")]


def request(probe, action):
    print(action, file=probe.stdin, flush=True)
    return probe.stdout.readline().strip()


def rendered(screen):
    # Inspect the mapped Qt windows on the otherwise empty virtual display.
    # Require a painted table and the green AI badge, not just a process.
    table = green = False
    for w in screen.screen().root.query_tree().children:
        try:
            if w.get_attributes().map_state != X.IsViewable:
                continue
            g = w.get_geometry()
            if g.width < 12 or g.height < 12:
                continue
            pixels = w.get_image(0, 0, g.width, g.height, X.ZPixmap, 0xffffffff).data
            if g.height > 60 and len(set(pixels)) > 10:
                table = True
            if g.height <= 60 and pixels.count(bytes.fromhex("858d33")) > 50:
                green = True
        except error.XError:
            continue
    return table and green


def show(probe, screen, action="show"):
    assert request(probe, action) == "sent"
    for _ in range(100):
        if request(probe, "ready") == "yes" and rendered(screen):
            pids = renderer_pids()
            assert len(pids) == 1, pids
            print("READY, candidate list and green badge visible", pids, flush=True)
            return pids[0]
        time.sleep(.1)
    raise AssertionError("No candidate list and green badge: " + str(processes()))


def crash(pid):
    assert renderer_pids() == [pid]
    os.kill(pid, signal.SIGKILL)
    for _ in range(100):
        if not Path(f"/proc/{pid}").exists():
            return
        time.sleep(.05)
    raise AssertionError("renderer was not reaped")


def start_probe(name):
    return subprocess.Popen(["/out/" + name], stdin=subprocess.PIPE,
                            stdout=subprocess.PIPE, text=True, **owner)


def slow_launch(screen, build):
    marker = home / "listen.time"
    for delay in (0, 2, 5, 10):
        args = {**owner, "env": dict(owner["env"], LD_PRELOAD="/out/renderer_delay.so",
                                     PROBE_DELAY=str(delay))}
        binary = "/out/probe123" if build == 123 else "/out/installed_renderer_probe"
        with subprocess.Popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              text=True, **args) as probe:
            for phase in ("initial", "recovery"):
                marker.unlink(missing_ok=True)
                t0 = time.monotonic()
                assert request(probe, "orange" if delay else "burst") == "sent"
                # First wait until launch has started, then replace the pending
                # display. Never send a second update after readiness on 124.
                if delay:
                    time.sleep(.12)
                    sent = time.monotonic()
                    assert request(probe, "burst") == "sent"
                    assert time.monotonic() - sent < .25
                while not marker.exists() or not marker.stat().st_size:
                    assert time.monotonic() - t0 < delay + 8, processes()
                    time.sleep(.005)
                pid, start, ready = marker.read_text().split()
                assert float(ready) - float(start) >= delay - .01
                while not rendered(screen):
                    elapsed = time.monotonic() - float(ready)
                    assert elapsed < (35 if build == 123 else .5), (phase, delay, elapsed)
                    # Mimic continued input on the old client once the 0.5s
                    # deadline has passed, to measure the end of its cooldown.
                    if build == 123 and elapsed > .5:
                        assert request(probe, "show") == "sent"
                    time.sleep(.015)
                now = time.monotonic()
                lag = now - float(ready)
                print(f"DISPLAY build={build} phase={phase} delay={delay} "
                      f"to_display={now-t0:.3f} ready_to_display={lag:.3f}", flush=True)
                assert (lag > .5) == (build == 123 and delay > 0)
                assert request(probe, "ready") == "yes"
                crash(int(pid))
            probe.stdin.close()
            assert probe.wait(timeout=10) == 0


def crash_loop(screen):
    with start_probe("installed_renderer_probe") as probe:
        crash(show(probe, screen))
        for attempt in range(5):
            if attempt:
                time.sleep(30)
            crash(show(probe, screen))
            assert request(probe, "show") == "sent"
            time.sleep(.5)
            assert not renderer_pids(), "ignored cooldown"
        time.sleep(30)
        assert request(probe, "show") == "sent"
        time.sleep(1)
        assert not renderer_pids(), "sixth restart"
        print("Crash loop stopped after five recoveries, 30s spacing", flush=True)
        probe.stdin.close()
        assert probe.wait(timeout=10) == 0


def verify_renderer_and_upgrade(screen, work):
    with start_probe("old_renderer_probe") as old_probe:
        crash(show(old_probe, screen))
        assert request(old_probe, "show") == "sent"
        time.sleep(3)
        assert old_probe.poll() is None and request(old_probe, "ready") == "yes"
        assert not renderer_pids() and not rendered(screen)
        print("Build 122 negative control: READY but no renderer after crash", flush=True)
        old_probe.stdin.close()
        assert old_probe.wait(timeout=10) == 0

    with start_probe("installed_renderer_probe") as probe:
        first = show(probe, screen)
        assert show(probe, screen) == first
        crash(first)
        second = show(probe, screen, "burst")
        assert second != first
        print("Crash recovery, newest display wins", flush=True)
        # Establish stable operation beyond the crash-loop throttle.
        time.sleep(31)
        assert show(probe, screen) == second
        upgrade(work)
        third = show(probe, screen)
        assert third not in (first, second)
        print("Upgrade recovery on same RendererClient", probe.pid, flush=True)
        crash(third)
        probe.stdin.close()
        assert probe.wait(timeout=10) == 0


def upgrade(work):
    with subprocess.Popen(["/out/installed_server_probe"], text=True,
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          **{**owner, "env": dict(owner["env"], MOZLUMI_PROBE_SEED="1")}) as client:
        try:
            for line in client.stdout:
                print(line, end="", flush=True)
                if line.strip() == "UPGRADE_READY":
                    break
            else:
                raise RuntimeError("could not prepare Build 123")
            before = hashes()
            old = processes()
            print("running before upgrade", old, flush=True)
            for name in ["mozlumi_server", "mozlumi_renderer"]:
                assert any(p.endswith("/" + name) for p in old)
            check_installer(Path(work))
            for _ in range(100):
                after = processes()
                if not any("(deleted)" in p or p in old for p in after):
                    break
                time.sleep(.05)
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


with tempfile.TemporaryDirectory(dir="/var/lib") as work:
    # Only the disposable Debian container, no TCP listener.
    owner["env"]["DISPLAY"] = ":88"
    with subprocess.Popen(["Xvfb", ":88", "-nolisten", "tcp", "-noreset",
                           "-screen", "0", "1280x800x24", "-ac"], **owner) as xvfb:
        try:
            for _ in range(100):
                if Path("/tmp/.X11-unix/X88").exists():
                    break
                time.sleep(.05)
            screen = display.Display(":88")
            slow_launch(screen, 123)
            verify_renderer_and_upgrade(screen, Path(work))
            slow_launch(screen, int(version.rsplit("-", 1)[1]))
            crash_loop(screen)
            screen.close()
        finally:
            xvfb.terminate()
