// Debian CI only. Keep one real RendererClient alive across renderer exits.
#include <csignal>
#include <iostream>
#include <string>

#include "base/init_mozc.h"
#include "base/system_util.h"
#include "protocol/commands.pb.h"
#include "protocol/renderer_command.pb.h"
#include "renderer/renderer_client.h"

int main(int argc, char** argv) {
  mozc::InitMozc(argv[0], &argc, &argv);
  if (mozc::SystemUtil::GetRendererPath() != "/usr/lib/mozlumi/mozlumi_renderer" ||
      mozc::SystemUtil::GetUserProfileDirectory() != "/home/ime-test/.config/mozlumi" ||
      std::signal(SIGCHLD, SIG_IGN) == SIG_ERR) return 1;
  auto client = mozc::renderer::RendererClient::Create();
  client->set_suppress_error_dialog(true);
  mozc::commands::RendererCommand command;
  command.set_type(mozc::commands::RendererCommand::UPDATE);
  command.set_visible(true);
  auto* rect = command.mutable_preedit_rectangle();
  rect->set_left(300);
  rect->set_right(360);
  rect->set_top(180);
  rect->set_bottom(204);
  auto* output = command.mutable_output();
  auto* preedit = output->mutable_preedit();
  preedit->set_cursor(1);
  auto* segment = preedit->add_segment();
  segment->set_annotation(mozc::commands::Preedit::Segment::UNDERLINE);
  segment->set_value("あ");
  segment->set_value_length(1);
  auto* list = output->mutable_candidate_window();
  list->set_position(0);
  list->set_size(4);
  list->set_focused_index(0);
  for (int i = 0; i < 4; ++i) {
    auto* row = list->add_candidate();
    row->set_index(i);
    row->set_value("Candidate " + std::to_string(i));
  }
  for (std::string op; std::getline(std::cin, op);) {
    if (op == "ready") {
      std::cout << (client->IsAvailable() ? "yes" : "no") << std::endl;
      continue;
    }
    if (op == "burst" || op == "orange") {
      output->set_ai_candidate_applied(false);
      output->set_ai_candidate_available(true);
      if (!client->ExecCommand(command)) return 2;
    }
    if (op == "orange") {
      std::cout << "sent" << std::endl;
      continue;
    }
    output->set_ai_candidate_available(false);
    output->set_ai_candidate_applied(true);
    if (!client->ExecCommand(command)) return 3;
    std::cout << "sent" << std::endl;
  }
}
