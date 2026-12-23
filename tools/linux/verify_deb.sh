#!/bin/bash
# The only volume containing build output is /out, mounted read-only.
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive LANG=C.UTF-8
cd /out
deb=Mozlumi_v1.3.8_build119_linux_amd64.deb
sha256sum -c "$deb.sha256"
apt-get update
apt-get install -y --no-install-recommends "./$deb"
apt-get check
[[ $(dpkg-query -W -f='${Version}' ibus-mozlumi) == 1.3.8-119 ]]
for file in LICENSE THIRD_PARTY_NOTICES.md DICTIONARY_NOTICES.md SudachiDict-LEGAL.txt Apache-2.0.txt daily_sources.json credits_en.html; do
  test -s "/usr/share/doc/ibus-mozlumi/$file"
done
test -s /usr/share/ibus-mozlumi/mozlumi.png
test -s /usr/share/ibus/component/mozlumi.xml
for bin in /usr/lib/mozlumi/mozlumi_{server,tool,renderer} /usr/lib/ibus-mozlumi/ibus-engine-mozlumi; do
  test -x "$bin"
  libs=$(ldd "$bin")
  if grep -F 'not found' <<< "$libs"; then exit 1; fi
done

# Add test infrastructure only after checking the package's own dependencies.
apt-get install -y --no-install-recommends dbus-daemon xvfb xauth
useradd -m ime-test
cd /home/ime-test
runuser -u ime-test -- dbus-run-session -- xvfb-run -a bash -euo pipefail <<'USER'
export XDG_CONFIG_HOME="$HOME/.config" XDG_RUNTIME_DIR="$HOME/runtime"
mkdir -m700 "$XDG_RUNTIME_DIR" "$XDG_CONFIG_HOME"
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
timeout 45s /out/installed_server_probe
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
grep -Fx keep /home/ime-test/.config/mozlumi/profile-marker
