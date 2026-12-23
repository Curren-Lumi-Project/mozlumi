// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "unix/ibus/ibus_config.h"

#include <string>

#include "testing/gunit.h"
#include "testing/mozctest.h"
#include "unix/ibus/ibus_config.pb.h"

namespace mozc {
namespace ibus {

class IbusProfileTest : public testing::TestWithTempUserProfile {};

TEST_F(IbusProfileTest, FirstLaunchUsesMozlumiEngines) {
  IbusConfig config;
  ASSERT_TRUE(config.Initialize());
  const auto& engines = config.GetConfig().engines();
  ASSERT_EQ(engines.size(), 3);
  EXPECT_EQ(engines[0].name(), "mozlumi-jp");
  EXPECT_EQ(engines[0].longname(), "Mozlumi");
  EXPECT_EQ(engines[1].name(), "mozlumi-on");
  EXPECT_EQ(engines[1].longname(), "Mozlumi:あ");
  EXPECT_EQ(engines[2].name(), "mozlumi-off");
  EXPECT_EQ(engines[2].longname(), "Mozlumi:A_");
  EXPECT_EQ(config.GetCompositionMode("mozlumi-on"), Engine::HIRAGANA);
  EXPECT_EQ(config.GetCompositionMode("mozlumi-off"), Engine::DIRECT);
  EXPECT_EQ(config.GetEnginesXml().find("mozkey"), std::string::npos);
  EXPECT_EQ(config.GetEnginesXml().find("mozc"), std::string::npos);
}

TEST(IbusConfigTest, LoadConfig) {
  IbusConfig config;
  const std::string config_data = R"(engines {
  name : "mozlumi-jp"
  longname : "Mozlumi"
  layout : "default"
  layout_variant : ""
  layout_option : ""
  rank : 80
}
active_on_launch: False
)";
  EXPECT_TRUE(config.LoadConfig(config_data));

  const std::string expected_xml = R"(<engines>
<engine>
  <description>Mozlumi (Japanese Input Method)</description>
  <language>ja</language>
  <icon>/usr/share/ibus-mozlumi/mozlumi.png</icon>
  <rank>80</rank>
  <icon_prop_key>InputMode</icon_prop_key>
  <symbol>あ</symbol>
  <setup>/usr/lib/mozlumi/mozlumi_tool --mode=config_dialog</setup>
  <name>mozlumi-jp</name>
  <longname>Mozlumi</longname>
  <layout>default</layout>
  <layout_variant></layout_variant>
  <layout_option></layout_option>
</engine>
</engines>
)";
  EXPECT_EQ(config.GetEnginesXml(), expected_xml);
}

TEST(IbusConfigTest, NormalizeLayout) {
  IbusConfig config;
  const std::string config_data = R"(engines {
  name : "mozlumi-jp"
  longname : "Mozlumi"
  layout : "nec_vndr/jp"
  layout_variant : "Hello World!"
  layout_option : "09AZaz!@#$%^&*()_+|;-"
  rank : 80
}
active_on_launch: False
)";
  EXPECT_TRUE(config.LoadConfig(config_data));

  const ibus::Config& config_proto = config.GetConfig();
  EXPECT_EQ(config_proto.engines_size(), 1);
  EXPECT_EQ(config_proto.engines(0).layout(), "nec_vndr/jp");
  EXPECT_EQ(config_proto.engines(0).layout_variant(), "Hello_World_");
  EXPECT_EQ(config_proto.engines(0).layout_option(), "09AZaz______________-");
}

}  // namespace ibus
}  // namespace mozc
