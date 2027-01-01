// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include <libsoup/soup.h>
#include <stdexcept>
#include <string>

namespace midnight::chat {
struct RateLimited : std::runtime_error {
  using std::runtime_error::runtime_error;
};

// Use a stable service key without API credentials or user queries.
void check_rate_limit(const std::string& service);
void check_response_limit(const std::string& service, SoupMessage* message);
}
