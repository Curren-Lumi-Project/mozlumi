// Copyright 2026 Curren-Lumi-Project.
// Distributed under the BSD 3-Clause License. See LICENSE.

// CI only. Exercise the same Client and installed server as the IBus engine.
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

#include "base/init_mozc.h"
#include "base/system_util.h"
#include "client/client.h"
#include "protocol/commands.pb.h"

namespace {
using mozc::commands::KeyEvent;
using mozc::commands::Output;
using mozc::commands::SessionCommand;

bool Convert(mozc::client::Client& client, std::string_view reading,
             std::string_view expected) {
  Output output;
  SessionCommand start;
  start.set_type(SessionCommand::TURN_ON_IME);
  start.set_composition_mode(mozc::commands::HIRAGANA);
  if (!client.SendCommand(start, &output)) return false;
  KeyEvent key;
  key.set_activated(true);
  key.set_mode(mozc::commands::HIRAGANA);
  for (const char c : reading) {
    key.set_key_code(c);
    if (!client.SendKey(key, &output) || !output.consumed()) return false;
  }
  key.clear_key_code();
  key.set_special_key(KeyEvent::SPACE);
  if (!client.SendKey(key, &output) || output.has_callback()) return false;
  bool found = false;
  for (const auto& candidate : output.candidate_window().candidate()) {
    if (candidate.value() == expected) found = true;
  }
  for (const auto& candidate : output.all_candidate_words().candidates()) {
    if (candidate.value() == expected) found = true;
  }
  if (!found) {
    std::cerr << "Missing candidate for " << reading << ": " << expected << '\n';
    return false;
  }
  key.set_special_key(KeyEvent::ENTER);
  if (!client.SendKey(key, &output) || output.has_callback() ||
      output.result().value().empty()) {
    return false;
  }
  std::cout << reading << ": " << expected << " in candidates, Enter OK\n";
  return true;
}
}  // namespace

int main(int argc, char** argv) {
  mozc::InitMozc(argv[0], &argc, &argv);
  // Never touch an existing profile outside the disposable verification user.
  if (mozc::SystemUtil::GetServerPath() != "/usr/lib/mozlumi/mozlumi_server" ||
      mozc::SystemUtil::GetUserProfileDirectory() !=
          "/home/ime-test/.config/mozlumi") {
    return EXIT_FAILURE;
  }
  // As in the IBus engine, reap the server automatically. Shutdown checks
  // whether the PID still exists, which would include a zombie.
  if (std::signal(SIGCHLD, SIG_IGN) == SIG_ERR) return EXIT_FAILURE;
  mozc::client::Client client;
  if (!client.EnsureSession()) return EXIT_FAILURE;
  const bool ok = Convert(client, "nihongo", "日本語") &&
                  Convert(client, "denhsa", "電車");
  return client.Shutdown() && ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
