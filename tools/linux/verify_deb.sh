#!/bin/bash
# The only volume containing build output is /out, mounted read-only.
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive LANG=C.UTF-8
cd /out
source /work/tools/linux/version.sh
sha256sum -c "$deb.sha256"
apt-get update
previous=(previous/*.deb)
[[ ${#previous[@]} == 1 ]]
echo "89d4e745e08243444d2dbc781705a1717cccd89014b46470aea442e9e014519e  ${previous[0]}" | sha256sum -c -
apt-get install -y --no-install-recommends "./${previous[0]}"
useradd -m ime-test
apt-get install -y --no-install-recommends python3 python3-xlib xvfb xauth
timeout 800s python3 -u /work/tools/linux/verify_upgrade.py "/out/$deb" "$version-$build"
units=/usr/lib/systemd/user
files=("$units/mozlumi-update.timer" "$units/mozlumi-update.service"
       "$units/graphical-session.target.wants/mozlumi-update.timer"
       /usr/share/polkit-1/actions/org.mozlumi.update.policy
       /usr/lib/mozlumi/{install-update,update-terminal,finish-upgrade})
for file in "${files[@]}"; do test -s "$file"; done
test -L "$units/graphical-session.target.wants/mozlumi-update.timer"
[[ $(stat -c '%u:%g:%a' /usr/lib/mozlumi/install-update) == 0:0:755 ]]
du -sk /usr/lib/mozlumi
(cd /usr/lib/mozlumi && sha256sum -c /out/linux-ai-runtime/llama-server.sha256)
echo '6623907a50ffabeae15d48da73dbbc2919c0cdb0ebc537b0f02298195c13f5e7  /usr/lib/mozlumi/models/curren-v2-small-Q5_K_M.gguf' | sha256sum -c -
# dpkg must remove obsolete package-owned files on upgrade.
test ! -e /usr/lib/mozlumi/models/zenz-v3.2-small-Q5_K_M.gguf
test ! -e /usr/share/doc/ibus-mozlumi/zenz-v3.2-small-gguf.txt
python3 -B /work/tools/zenz_runtime/fetch_model.py --check --directory /usr/lib/mozlumi/models
[[ $(sha256sum < /work/src/mac/installer/zenz_runtime/licenses/curren-v2.txt) == $(sha256sum < /usr/share/doc/ibus-mozlumi/curren-v2.txt) ]]
[[ $(sha256sum < /work/src/mac/installer/zenz_runtime/licenses/THIRD_PARTY_NOTICES.md) == $(sha256sum < /usr/share/doc/ibus-mozlumi/runtime-NOTICES.md) ]]
apt-get check
[[ $(dpkg-query -W -f='${Version}' ibus-mozlumi) == "$version-$build" ]]
for file in LICENSE THIRD_PARTY_NOTICES.md DICTIONARY_NOTICES.md SudachiDict-LEGAL.txt Apache-2.0.txt nlohmann-json-MIT.txt llama.cpp-LICENSE.txt curren-v2.txt daily_sources.json credits_en.html; do
  test -s "/usr/share/doc/ibus-mozlumi/$file"
done
test -s /usr/share/ibus-mozlumi/mozlumi.png
test -s /usr/share/ibus/component/mozlumi.xml
for bin in /usr/lib/mozlumi/{mozc_zenz_scorer,mozc_zenz_guard,llama-server} /usr/lib/mozlumi/mozlumi_{server,tool,renderer} /usr/lib/ibus-mozlumi/ibus-engine-mozlumi; do
  test -x "$bin"
  libs=$(ldd "$bin")
  if grep -F 'not found' <<< "$libs"; then exit 1; fi
done

# Add test infrastructure only after checking the package's own dependencies.
apt-get install -y --no-install-recommends dbus-daemon xvfb xauth strace python3
cd /home/ime-test
runuser -u ime-test -- dbus-run-session -- xvfb-run -a bash -euo pipefail <<'USER'
export XDG_CONFIG_HOME="$HOME/.config" XDG_RUNTIME_DIR="$HOME/runtime"
for product in mozc mozkey; do
  mkdir "$XDG_CONFIG_HOME/$product"
  echo untouched > "$XDG_CONFIG_HOME/$product/sentinel"
done
/usr/lib/ibus-mozlumi/ibus-engine-mozlumi --xml
ibus-daemon --daemonize --single --cache=none
for i in {1..30}; do
  if ibus list-engine > engines && grep -qF mozlumi-jp engines; then break; fi
  sleep 1
done
for engine in mozlumi-jp mozlumi-on mozlumi-off; do grep -F "$engine" engines; done
trace=(strace -f -s 0 -e trace=connect,bind,sendto,sendmsg,sendmmsg)
state="$XDG_CONFIG_HOME/mozlumi"
touch "$state/update_check_disabled"
timeout 10s "${trace[@]}" -o auto-off.trace /usr/lib/mozlumi/mozlumi_tool --mode=update_check_auto
test ! -e "$state/update_last_check"
rm "$state/update_check_disabled"
date +%s > "$state/update_last_check"
timeout 10s "${trace[@]}" -o auto-recent.trace /usr/lib/mozlumi/mozlumi_tool --mode=update_check_auto
if grep 'AF_INET' auto-off.trace auto-recent.trace; then exit 1; fi
echo 'No IP traffic when disabled or checked recently'
MOZLUMI_DISABLE_AI_CPU=1 timeout 45s "${trace[@]}" -o disabled.trace /out/installed_server_probe
if grep 'AF_INET' disabled.trace; then exit 1; fi
mv "$XDG_CONFIG_HOME/mozlumi" "$HOME/upgraded"
timeout 60s "${trace[@]}" -o ai.trace python3 /work/tools/linux/verify_ai.py || {
  grep -E 'scorer.sock|AF_INET' ai.trace | tail -25
  exit 1
}
grep -q 'sin_addr=inet_addr("127.0.0.1")' ai.trace
if grep 'AF_INET' ai.trace | grep -vF 'sin_addr=inet_addr("127.0.0.1")' > unexpected; then
  cat unexpected
  exit 1
fi
echo 'Only loopback IP traffic observed'
mv "$XDG_CONFIG_HOME/mozlumi" "$HOME/test-ai"
mv "$HOME/upgraded" "$XDG_CONFIG_HOME/mozlumi"
ibus exit
for product in mozc mozkey; do
  dir="$XDG_CONFIG_HOME/$product"
  [[ $(ls -A "$dir") == sentinel && $(cat "$dir/sentinel") == untouched ]]
done
echo keep > "$XDG_CONFIG_HOME/mozlumi/profile-marker"
USER

# Debian's own engine, server and Qt utilities must coexist with our files.
apt-get install -y --no-install-recommends ibus-mozc mozc-utils-gui
dpkg-query -W -f='${Package} ${Status}\n' ibus-mozlumi ibus-mozc mozc-server mozc-utils-gui
test -x /usr/lib/mozlumi/mozlumi_server
apt-get purge -y ibus-mozlumi
for package in ibus-mozc mozc-server mozc-utils-gui; do
  [[ $(dpkg-query -W -f='${Status}' "$package") == 'install ok installed' ]]
done
test ! -e /usr/share/ibus/component/mozlumi.xml
test ! -e /usr/lib/ibus-mozlumi/ibus-engine-mozlumi
test ! -e /usr/lib/mozlumi/mozlumi_server
test ! -e /usr/lib/mozlumi/llama-server
for file in "${files[@]}"; do test ! -e "$file"; test ! -L "$file"; done
echo 'timer, policy and helpers removed'
grep -Fx keep /home/ime-test/.config/mozlumi/profile-marker
