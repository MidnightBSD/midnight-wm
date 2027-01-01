// Copyright (c) 2026 Lucas Holt
// SPDX-License-Identifier: BSD-2-Clause
#pragma once

#include "calendar_core.hpp"

namespace midnight {

bool is_icalendar(std::string_view text);
std::expected<CalendarImport, std::string> convert_icalendar(std::string_view text);

}  // namespace midnight
