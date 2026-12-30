// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace midnight {

struct PcmDevice {
  int unit{};
  std::string name;
  std::string description;
  bool can_play{false};
  bool can_record{false};
  bool is_default{false};
  bool operator==(const PcmDevice&) const = default;
};

struct MixerChannel {
  int id{};
  std::string name;
  std::string label;
  int left{};
  int right{};
  bool is_rec_source{false};
  bool is_active_rec{false};
  bool operator==(const MixerChannel&) const = default;
};

std::vector<PcmDevice> parse_sndstat(std::string_view content);
std::expected<std::vector<PcmDevice>, std::string> list_pcm_devices();

std::expected<std::vector<MixerChannel>, std::string> read_mixer_channels(int unit = -1);
std::expected<void, std::string> set_mixer_channel_level(int channel_id, int left, int right, int unit = -1);
std::expected<void, std::string> set_mixer_recording_source(int channel_id, int unit = -1);

}  // namespace midnight
