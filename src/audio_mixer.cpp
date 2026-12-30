// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#include "audio_mixer.hpp"

#if defined(__FreeBSD__) || defined(__MidnightBSD__) || __has_include(<sys/soundcard.h>)
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/soundcard.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstring>
#include <fstream>
#include <sstream>

namespace midnight {
namespace {

std::string friendly_channel_label(std::string_view name) {
  if (name == "vol") return "Master Volume";
  if (name == "pcm") return "PCM Playback";
  if (name == "speaker") return "Speaker";
  if (name == "line") return "Line In";
  if (name == "mic") return "Microphone";
  if (name == "cd") return "CD Audio";
  if (name == "rec") return "Recording Level";
  if (name == "igain") return "Input Gain";
  if (name == "ogain") return "Output Gain";
  if (name == "line1") return "Line 1";
  if (name == "line2") return "Line 2";
  if (name == "line3") return "Line 3";
  if (name == "synth") return "Synthesizer";
  if (name == "bass") return "Bass";
  if (name == "treble") return "Treble";
  if (name == "mix") return "Stereo Mix";
  return std::string(name);
}

#if defined(__FreeBSD__) || defined(__MidnightBSD__) || __has_include(<sys/soundcard.h>)
std::string mixer_device_path(int unit) {
  if (unit < 0) return "/dev/mixer";
  return "/dev/mixer" + std::to_string(unit);
}

int clamp_level(int level) { return std::clamp(level, 0, 100); }
#endif

}  // namespace

std::vector<PcmDevice> parse_sndstat(std::string_view content) {
  std::vector<PcmDevice> devices;
  std::istringstream stream{std::string(content)};
  std::string line;
  while (std::getline(stream, line)) {
    if (!line.starts_with("pcm")) continue;
    const auto colon = line.find(':');
    if (colon == std::string::npos || colon <= 3) continue;
    const std::string unit_str = line.substr(3, colon - 3);
    int unit = -1;
    const auto res = std::from_chars(unit_str.data(), unit_str.data() + unit_str.size(), unit);
    if (res.ec != std::errc{} || res.ptr != unit_str.data() + unit_str.size() || unit < 0) continue;

    PcmDevice dev;
    dev.unit = unit;
    dev.name = line.substr(0, colon);

    const auto lt = line.find('<', colon);
    const auto gt = line.find('>', lt == std::string::npos ? colon : lt);
    if (lt != std::string::npos && gt != std::string::npos && gt > lt + 1) {
      dev.description = line.substr(lt + 1, gt - lt - 1);
    } else {
      dev.description = dev.name;
    }

    const std::string tail = gt != std::string::npos ? line.substr(gt + 1) : line.substr(colon + 1);
    dev.can_play = tail.find("play") != std::string::npos;
    dev.can_record = tail.find("rec") != std::string::npos;
    dev.is_default = tail.find("default") != std::string::npos;
    devices.push_back(std::move(dev));
  }
  return devices;
}

std::expected<std::vector<PcmDevice>, std::string> list_pcm_devices() {
  std::ifstream in("/dev/sndstat");
  if (!in) return std::unexpected("Cannot open /dev/sndstat");
  std::ostringstream ss;
  ss << in.rdbuf();
  return parse_sndstat(ss.str());
}

std::expected<std::vector<MixerChannel>, std::string> read_mixer_channels(int unit) {
#if defined(__FreeBSD__) || defined(__MidnightBSD__) || __has_include(<sys/soundcard.h>)
  const std::string path = mixer_device_path(unit);
  const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0) return std::unexpected("Open " + path + ": " + std::strerror(errno));

  int devmask = 0, recmask = 0, recsrc = 0;
  if (ioctl(fd, SOUND_MIXER_READ_DEVMASK, &devmask) < 0) {
    const std::string msg = std::string("Read mixer devmask: ") + std::strerror(errno);
    close(fd);
    return std::unexpected(msg);
  }
  if (ioctl(fd, SOUND_MIXER_READ_RECMASK, &recmask) < 0) recmask = 0;
  if (ioctl(fd, SOUND_MIXER_READ_RECSRC, &recsrc) < 0) recsrc = 0;

  static const char* const kNames[] = SOUND_DEVICE_NAMES;
  std::vector<MixerChannel> channels;
  for (int i = 0; i < SOUND_MIXER_NRDEVICES; ++i) {
    const int bit = (1 << i);
    if (!(devmask & bit) && !(recmask & bit)) continue;
    int packed = 0;
    if (devmask & bit) {
      if (ioctl(fd, MIXER_READ(i), &packed) < 0) continue;
    }
    const char* raw_name = (i < static_cast<int>(sizeof(kNames) / sizeof(kNames[0]))) ? kNames[i] : "ch";
    MixerChannel ch;
    ch.id = i;
    ch.name = raw_name;
    ch.label = friendly_channel_label(ch.name);
    ch.left = clamp_level(packed & 0xff);
    ch.right = clamp_level((packed >> 8) & 0xff);
    ch.is_rec_source = (recmask & bit) != 0;
    ch.is_active_rec = (recsrc & bit) != 0;
    channels.push_back(std::move(ch));
  }
  close(fd);
  return channels;
#else
  (void)unit;
  return std::unexpected("OSS mixer is not supported on this platform.");
#endif
}

std::expected<void, std::string> set_mixer_channel_level(int channel_id, int left, int right, int unit) {
#if defined(__FreeBSD__) || defined(__MidnightBSD__) || __has_include(<sys/soundcard.h>)
  if (channel_id < 0 || channel_id >= SOUND_MIXER_NRDEVICES) return std::unexpected("Invalid mixer channel");
  const std::string path = mixer_device_path(unit);
  const int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
  if (fd < 0) return std::unexpected("Open " + path + ": " + std::strerror(errno));
  int packed = clamp_level(left) | (clamp_level(right) << 8);
  if (ioctl(fd, MIXER_WRITE(channel_id), &packed) < 0) {
    const std::string msg = std::string("Set mixer level: ") + std::strerror(errno);
    close(fd);
    return std::unexpected(msg);
  }
  close(fd);
  return {};
#else
  (void)channel_id; (void)left; (void)right; (void)unit;
  return std::unexpected("OSS mixer is not supported on this platform.");
#endif
}

std::expected<void, std::string> set_mixer_recording_source(int channel_id, int unit) {
#if defined(__FreeBSD__) || defined(__MidnightBSD__) || __has_include(<sys/soundcard.h>)
  if (channel_id < 0 || channel_id >= SOUND_MIXER_NRDEVICES) return std::unexpected("Invalid mixer channel");
  const std::string path = mixer_device_path(unit);
  const int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
  if (fd < 0) return std::unexpected("Open " + path + ": " + std::strerror(errno));
  int mask = (1 << channel_id);
  if (ioctl(fd, SOUND_MIXER_WRITE_RECSRC, &mask) < 0) {
    const std::string msg = std::string("Set recording source: ") + std::strerror(errno);
    close(fd);
    return std::unexpected(msg);
  }
  close(fd);
  return {};
#else
  (void)channel_id; (void)unit;
  return std::unexpected("OSS mixer is not supported on this platform.");
#endif
}

}  // namespace midnight
