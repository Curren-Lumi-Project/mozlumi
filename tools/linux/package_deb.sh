#!/bin/bash
# Stage the Bazel Linux package. The server probe is never part of the package.
set -euo pipefail
cd "$(dirname "$0")/../.."
root=$PWD
field() { awk -v key="$1" '$1 == key && $2 == "=" {print $3}' src/version.bzl; }
version="$(field MOZKEY_RELEASE_VERSION_MAJOR).$(field MOZKEY_RELEASE_VERSION_MINOR).$(field MOZKEY_RELEASE_VERSION_PATCH)"
build=$(field MOZLUMI_BUILD)
[[ $version == 1.3.8 && $build == 119 ]]
name="Mozlumi_v${version}_build${build}_linux_amd64.deb"
mkdir -p out
install -m755 src/bazel-bin/unix/ibus/installed_server_probe out/
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
pkg="$work/ibus-mozlumi"
mkdir -p "$pkg/DEBIAN" "$work/debian"
unzip -q src/bazel-bin/unix/mozc.zip -d "$pkg"
docs="$pkg/usr/share/doc/ibus-mozlumi"
mkdir -p "$docs"
install -m644 LICENSE "$docs/copyright"
install -m644 LICENSE THIRD_PARTY_NOTICES.md tools/dictionary/locks/daily_sources.json \
  src/data/installer/{credits_en.html,DICTIONARY_NOTICES.md,SudachiDict-LEGAL.txt} \
  src/mac/installer/zenz_runtime/licenses/Apache-2.0.txt "$docs/"
install -m644 src/data/dictionary_oss/README.txt "$docs/dictionary_oss.txt"

cd "$work"
bins=("$pkg/usr/lib/ibus-mozlumi/ibus-engine-mozlumi" "$pkg"/usr/lib/mozlumi/mozlumi_{server,tool,renderer})
chmod 755 "${bins[@]}"
strip --strip-unneeded "${bins[@]}"
# Resolve the ABI requirements of all four executables against this Debian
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
shlibs=$(dpkg-shlibdeps -O "${bins[@]}")
[[ $shlibs == shlibs:Depends=?* ]]
cat > "$pkg/DEBIAN/control" <<EOF
Package: ibus-mozlumi
Version: $version-$build
Architecture: amd64
Section: utils
Priority: optional
Maintainer: Curren Lumi Project <279281609+lumilia638@users.noreply.github.com>
Depends: ibus, qt6-qpa-plugins, qt6-wayland, xdg-utils, ${shlibs#shlibs:Depends=}
Recommends: fonts-noto-cjk, xwayland
Description: Mozlumi Japanese input method for IBus
 Japanese conversion with romaji typo correction. No AI runtime is included.
EOF
dpkg-deb --root-owner-group --build "$pkg" "$root/out/$name"
cd "$root/out"
dpkg-deb --info "$name"
dpkg-deb --contents "$name"
sha256sum "$name" > "$name.sha256"
