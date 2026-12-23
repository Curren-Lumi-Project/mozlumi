#!/bin/bash
# Run only in the workflow's disposable Debian container, with the checkout at /work.
set -euo pipefail
cd /work
[[ $(dpkg --print-architecture) == amd64 && $(cat /etc/debian_version) == 13.* ]]
if (( EUID == 0 )); then
  export DEBIAN_FRONTEND=noninteractive
  apt-get update
  apt-get install -y --no-install-recommends \
    build-essential ca-certificates curl file git pkg-config python3 python-is-python3 \
    libibus-1.0-dev libglib2.0-dev qt6-base-dev qt6-base-dev-tools qt6-qpa-plugins libgl-dev \
    unzip zip xz-utils zlib1g-dev
  curl -fsSL https://github.com/bazelbuild/bazelisk/releases/download/v1.27.0/bazelisk-linux-amd64 -o /tmp/bazelisk
  echo 'e1508323f347ad1465a887bc5d2bfb91cffc232d11e8e997b623227c6b32fb76  /tmp/bazelisk' | sha256sum -c -
  install -m755 /tmp/bazelisk /usr/local/bin/bazelisk
  useradd -m -u "$(stat -c %u src/version.bzl)" builder
  exec runuser -u builder -- bash tools/linux/build_deb.sh
fi

export LANG=C.UTF-8
cd src
opts=(--config=oss_linux --config=release_build --jobs=3 --disk_cache="$HOME/action-cache")
test_targets=(
  //gui/config_dialog:linux_config_dialog_test
  //unix/ibus:all //ipc:linux_mozkey_namespace_test //base:system_util_test
  //session:ai_history_test //session:zenz_client_factory_test
  //prediction:roman_typo_corrector_test //prediction:roman_typo_candidates_test
)
package_targets=(//:package //unix/ibus:installed_server_probe)
bazelisk clean
# Compile all targets before testing so independent compiler errors appear in
# the same CI run. Keep the tests and final clean package build below.
bazelisk build "${opts[@]}" --keep_going "${test_targets[@]}" "${package_targets[@]}"
bazelisk test "${opts[@]}" --test_output=errors --build_tests_only "${test_targets[@]}"
bazelisk clean
bazelisk build "${opts[@]}" "${package_targets[@]}"
cd ..
bash tools/linux/package_deb.sh
