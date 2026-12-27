#!/bin/bash
# Run only in the workflow's disposable Debian container, with the checkout at /work.
set -euo pipefail
cd /work
[[ $(dpkg --print-architecture) == amd64 && $(cat /etc/debian_version) == 13.* ]]
if (( EUID == 0 )); then
  export DEBIAN_FRONTEND=noninteractive
  apt-get update
  apt-get install -y --no-install-recommends \
    build-essential cmake qemu-user ca-certificates curl file git pkg-config python3 python-is-python3 \
    libibus-1.0-dev libglib2.0-dev qt6-base-dev qt6-base-dev-tools qt6-qpa-plugins libgl-dev \
    unzip zip xz-utils zlib1g-dev
  curl -fsSL https://github.com/bazelbuild/bazelisk/releases/download/v1.27.0/bazelisk-linux-amd64 -o /tmp/bazelisk
  echo 'e1508323f347ad1465a887bc5d2bfb91cffc232d11e8e997b623227c6b32fb76  /tmp/bazelisk' | sha256sum -c -
  install -m755 /tmp/bazelisk /usr/local/bin/bazelisk
  useradd -m -u "$(stat -c %u src/version.bzl)" builder
  exec runuser -u builder -- bash tools/linux/build_deb.sh
fi

export LANG=C.UTF-8
bash tools/linux-ai/build_runtime.sh
cd src
opts=(--config=oss_linux --config=release_build --jobs=3 --disk_cache="$HOME/action-cache")
test_targets=(
  //dictionary:dictionary_impl_test //engine:engine_test //data/dictionary_packs:gen_pack_info_test
  //gui/about_dialog:model_info_test //engine:engine_converter_test
  //engine:stray_romaji_fix_test //session:zenz_typo_decision_test
  //zenz_scorer:spec_response_test //zenz_scorer:posix_server_test //zenz_scorer:typo_batch_runner_test
  //zenz:zenz_unix_socket_path_test //zenz:zenz_wire_protocol_test //zenz:zenz_typo_batch_test
  //renderer:window_util_test //config:config_handler_test
  //renderer:renderer_client_test //renderer/qt:badge_test //gui/update_dialog:linux_update_test
  //renderer:conversion_status_indicator_test //renderer/qt:qt_candidate_footer_test
  //gui/config_dialog:linux_config_dialog_test
  //unix/ibus:all //ipc:linux_mozkey_namespace_test //base:system_util_test
  //session:ai_history_test //session:zenz_client_factory_test
  //prediction:roman_typo_corrector_test //prediction:roman_typo_candidates_test
)
package_targets=(//zenz_scorer:mozc_zenz_guard //zenz_scorer:mozc_zenz_scorer //:package //unix/ibus:installed_server_probe //unix/ibus:installed_renderer_probe)
# Pair the exact old client with the same display probe as the new one.
(
  saved=$(mktemp -d)
  cp renderer/renderer_client.{h,cc} "$saved/"
  trap 'cp "$saved"/renderer_client.{h,cc} renderer/' EXIT
  cp ../before-restart/src/renderer/renderer_client.{h,cc} renderer/
  bazelisk clean
  bazelisk build "${opts[@]}" //unix/ibus:installed_renderer_probe
  mkdir -p ../out
  install -m755 bazel-bin/unix/ibus/installed_renderer_probe ../out/old_renderer_probe
)
(
  saved=$(mktemp -d)
  cp renderer/renderer_client.{h,cc} renderer/linux_renderer_restart.h "$saved/"
  trap 'cp "$saved"/renderer_client.{h,cc} "$saved"/linux_renderer_restart.h renderer/' EXIT
  cp ../before-delay/src/renderer/{renderer_client.h,renderer_client.cc,linux_renderer_restart.h} renderer/
  bazelisk clean
  bazelisk build "${opts[@]}" //unix/ibus:installed_renderer_probe
  install -m755 bazel-bin/unix/ibus/installed_renderer_probe ../out/probe123
)
bazelisk clean
cc -shared -fPIC ../tools/linux/renderer_delay.c -ldl -o ../out/renderer_delay.so
# Prove that the pixel assertion detects the original bug, using the exact
# Build 121 renderer with the same test and Qt platform plugin.
(
  saved=$(mktemp -d)
  cp renderer/qt/qt_window_manager.{h,cc} "$saved/"
  trap 'cp "$saved"/qt_window_manager.{h,cc} renderer/qt/' EXIT
  cp ../before-badge/src/renderer/qt/qt_window_manager.{h,cc} renderer/qt/
  bazelisk clean
  if bazelisk test "${opts[@]}" --test_output=errors //renderer/qt:badge_test > "$saved/old.log" 2>&1; then
    echo "Expected the Build 121 badge pixel test to fail"; exit 1
  fi
  grep -F 'badge background pixels' "$saved/old.log" || { tail -60 "$saved/old.log"; exit 1; }
)
bazelisk clean
# Compile all targets before testing so independent compiler errors appear in
# the same CI run. Keep the tests and final clean package build below.
bazelisk build "${opts[@]}" --keep_going "${test_targets[@]}" "${package_targets[@]}"
bazelisk clean
bazelisk test "${opts[@]}" --test_output=errors --test_env=MOZLUMI_DISABLE_AI_CPU=1 \
  //gui/config_dialog:linux_config_dialog_test //session:ai_history_test //session:zenz_client_factory_test
bazelisk clean
bazelisk test "${opts[@]}" --test_output=errors --build_tests_only "${test_targets[@]}"
bazelisk clean
bazelisk build "${opts[@]}" "${package_targets[@]}"
cd ..
bash tools/linux/package_deb.sh
