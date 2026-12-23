// Copyright 2026 Curren-Lumi-Project.
// Distributed under the BSD 3-Clause License. See LICENSE.

// CI only. Exercise the same Client and installed server as the IBus engine.
#include <chrono>
#include <csignal>
#include <thread>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

#include "base/init_mozc.h"
#include "base/system_util.h"
#include "client/client.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"

namespace {
using mozc::commands::KeyEvent;
using mozc::commands::Output;
using mozc::commands::SessionCommand;

bool Convert(mozc::client::Client& client, std::string_view reading,
             std::string_view expected, bool ai = false) {
  Output output;
  SessionCommand start;
  start.set_type(SessionCommand::TURN_ON_IME);
  start.set_composition_mode(mozc::commands::HIRAGANA);
  if (!client.SendCommand(start, &output)) return false;
  KeyEvent key;
  key.set_activated(true);
  key.set_mode(mozc::commands::HIRAGANA);
  for (const char c : reading) {
    if (std::getenv("MOZLUMI_PROBE_SEED") && c == 'g') {
      // Leave "niho" uncommitted across the live package replacement.
      if (!output.has_preedit() || !client.SyncData()) return false;
      std::cout << "UPGRADE_READY" << std::endl;
      std::string response;
      if (!std::getline(std::cin, response) || response != "continue") return false;
    }
    key.set_key_code(c);
    if (!client.SendKey(key, &output) || !output.consumed()) return false;
  }
  key.clear_key_code();
  key.set_special_key(KeyEvent::SPACE);
  const auto start_time = std::chrono::steady_clock::now();
  if (!client.SendKey(key, &output) || output.has_callback() != ai) return false;
  while (output.has_callback()) {
    if (std::chrono::steady_clock::now() - start_time > std::chrono::seconds(5))
      return false;
    const auto callback = output.callback();
    std::this_thread::sleep_for(std::chrono::milliseconds(callback.delay_millisec()));
    if (!client.SendCommand(callback.session_command(), &output)) return false;
  }
  if (ai) {
    bool labelled = output.ai_candidate_available() || output.ai_candidate_applied();
    for (const auto& item : output.all_candidate_words().candidates()) {
      if (item.annotation().description().find("AI") != std::string::npos)
        labelled = true;
    }
    if (!labelled) {
      std::cerr << "No AI candidate returned for " << reading << '\n';
      return false;
    }
  }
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
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - start_time).count();
  std::cout << reading << ": " << expected << " in candidates, Enter OK, AI="
            << ai << ", Space + Enter " << ms << " ms" << std::endl;
  if (!ai && ms >= 500) return false;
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
  mozc::config::Config config;
  if (!client.GetConfig(&config)) return EXIT_FAILURE;
  if (std::getenv("MOZLUMI_PROBE_SEED")) {
    config.set_suggestions_size(6);
    config.set_use_ai_conversion(true);
    if (!client.SetConfig(config) ||
        !Convert(client, "densya", "電車", true) ||
        !Convert(client, "nihongo", "日本語", true)) return EXIT_FAILURE;
    if (!client.GetConfig(&config) || config.suggestions_size() != 6 ||
        !config.use_ai_conversion()) return EXIT_FAILURE;
    // Exercise the shipped Linux keymap, not just the help text.
    Output output;
    KeyEvent key;
    key.set_activated(true);
    key.set_mode(mozc::commands::HIRAGANA);
    for (char c : std::string("nihongo")) {
      key.set_key_code(c);
      if (!client.SendKey(key, &output) || !output.consumed()) return EXIT_FAILURE;
    }
    key.clear_key_code();
    key.add_modifier_keys(KeyEvent::CTRL);
    key.set_special_key(KeyEvent::TAB);
    if (!client.SendKey(key, &output) || !output.consumed() ||
        !output.has_callback() || !output.zenz_live_correction_pending()) {
      std::cerr << "Ctrl+Tab did not schedule Zenz\n";
      return EXIT_FAILURE;
    }
    std::cout << "Restored preedit, settings and Ctrl+Tab OK" << std::endl;
    return client.Shutdown() ? EXIT_SUCCESS : EXIT_FAILURE;
  } else if (std::getenv("MOZLUMI_PROBE_AI")) {
    if (!config.use_ai_conversion()) return EXIT_FAILURE;
    for (int i = 0; i < 2; ++i) {
      if (!Convert(client, "nihongo", "日本語", true)) return EXIT_FAILURE;
      std::cout << "AI_READY" << std::endl;
      std::string response;
      if (!std::getline(std::cin, response) || response != "continue")
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;  // The harness already killed the test server.
  } else {
    if (config.suggestions_size() != 6) return EXIT_FAILURE;
    config.set_use_ai_conversion(true);
    config.set_enter_commit_candidate(mozc::config::Config::ENTER_COMMIT_AFTER_AI);
    if (!client.SetConfig(config)) return EXIT_FAILURE;
  }
  const bool ok = Convert(client, "nihongo", "日本語") &&
                  Convert(client, "denhsa", "電車");
  const bool synced = client.SyncData();
  return client.Shutdown() && synced && ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
