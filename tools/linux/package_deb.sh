#!/bin/bash
# Stage the Bazel Linux package. The server probe is never part of the package.
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
source tools/linux/version.sh
python3 tools/zenz_runtime/fetch_model.py --check
name=$deb
mkdir -p out
install -m755 src/bazel-bin/unix/ibus/installed_{server,renderer}_probe out/
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
pkg="$work/ibus-mozlumi"
mkdir -p "$pkg/DEBIAN" "$work/debian"
unzip -q src/bazel-bin/unix/mozc.zip -d "$pkg"
docs="$pkg/usr/share/doc/ibus-mozlumi"
mkdir -p "$docs"
install -m644 LICENSE "$docs/copyright"
json_license=("$(cd src && bazelisk info output_base)"/external/nlohmann_json*/LICENSE.MIT)
install -m644 "${json_license[0]}" "$docs/nlohmann-json-MIT.txt"
install -m644 LICENSE THIRD_PARTY_NOTICES.md tools/dictionary/locks/daily_sources.json \
  src/data/installer/{credits_en.html,DICTIONARY_NOTICES.md,SudachiDict-LEGAL.txt} \
  src/mac/installer/zenz_runtime/licenses/Apache-2.0.txt "$docs/"
install -m644 src/data/dictionary_oss/README.txt "$docs/dictionary_oss.txt"

runtime=out/linux-ai-runtime
(cd "$runtime" && sha256sum -c llama-server.sha256)
lib="$pkg/usr/lib/mozlumi"
mkdir -p "$lib/models"
install -m755 src/bazel-bin/zenz_scorer/mozc_zenz_{scorer,guard} "$runtime/llama-server" "$lib/"
install -m644 src/win32/installer/zenz_runtime/models/curren-v2-small-Q5_K_M.gguf "$lib/models/"
install -m644 "$runtime/llama.cpp-LICENSE.txt" src/mac/installer/zenz_runtime/licenses/curren-v2.txt "$docs/"
install -m644 src/mac/installer/zenz_runtime/licenses/THIRD_PARTY_NOTICES.md "$docs/runtime-NOTICES.md"
install -m755 tools/linux/{install-update,finish-upgrade,update-terminal} "$lib/"
install -m755 tools/linux/postinst "$pkg/DEBIAN/postinst"
timers="$pkg/usr/lib/systemd/user"
mkdir -p "$timers/graphical-session.target.wants" "$pkg/usr/share/polkit-1/actions"
install -m644 tools/linux/mozlumi-update.{service,timer} "$timers/"
ln -s ../mozlumi-update.timer "$timers/graphical-session.target.wants/mozlumi-update.timer"
install -m644 tools/linux/org.mozlumi.update.policy "$pkg/usr/share/polkit-1/actions/"
cd "$work"
bins=("$pkg/usr/lib/ibus-mozlumi/ibus-engine-mozlumi" "$pkg"/usr/lib/mozlumi/mozlumi_{server,tool,renderer} "$lib"/mozc_zenz_{scorer,guard})
chmod 755 "${bins[@]}"
strip --strip-unneeded "${bins[@]}"
# Resolve the ABI requirements of all executables against this Debian
# image. Plugin packages and programs invoked at runtime need explicit entries.
cat > debian/control <<'EOF'
Source: ibus-mozlumi
Section: utils
Priority: optional
Maintainer: Curren Lumi Project <279281609+lumilia638@users.noreply.github.com>

Package: ibus-mozlumi
Architecture: amd64
Description: Mozlumi Japanese input method for IBus
EOF
shlibs=$(dpkg-shlibdeps -O "$lib/llama-server" "${bins[@]}")
[[ $shlibs == shlibs:Depends=?* ]]
cat > "$pkg/DEBIAN/control" <<EOF
Package: ibus-mozlumi
Version: $version-$build
Installed-Size: $(du -sk "$pkg/usr" | cut -f1)
Architecture: amd64
Section: utils
Priority: optional
Maintainer: Curren Lumi Project <279281609+lumilia638@users.noreply.github.com>
Depends: python3, curl, ca-certificates, pkexec, polkitd, apt, ibus, qt6-qpa-plugins, qt6-wayland, xdg-utils, ${shlibs#shlibs:Depends=}
Recommends: fonts-noto-cjk, xwayland, libnotify-bin, sudo, x-terminal-emulator, polkit-1-auth-agent
Description: Mozlumi Japanese input method for IBus
 Japanese conversion with romaji typo correction. Includes offline Curren v2 small conversion.
EOF
dpkg-deb --root-owner-group --build "$pkg" "$root/out/$name"
cd "$root/out"
dpkg-deb --info "$name"
dpkg-deb --contents "$name"
sha256sum "$name" > "$name.sha256"
