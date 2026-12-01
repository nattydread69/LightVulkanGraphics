// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
#pragma once

#include "lightVulkanGraphics.h"
#include <charconv>
#include <chrono>
#include <stdexcept>
#include <string_view>

namespace lightGraphics::detail
{

inline std::chrono::milliseconds demoFrameDelay(std::string_view value)
{
	int milliseconds = 0;
	const auto result = std::from_chars(value.data(), value.data() + value.size(), milliseconds);
	if (result.ec != std::errc{} || result.ptr != value.data() + value.size() || milliseconds < 0 || milliseconds > 1000)
	{
		throw std::invalid_argument("--frame-delay-ms expects a whole number from 0 to 1000");
	}
	return std::chrono::milliseconds(milliseconds);
}

// Apply diagnostics before constructing the renderer, so device selection and
// initialization messages are included. Normal demo invocations keep the defaults.
inline LightVulkanGraphicsCreateInfo demoGraphicsCreateInfo(int argc, const char* const* argv)
{
	LightVulkanGraphicsCreateInfo info;
	for (int i = 1; i < argc; ++i)
	{
		const std::string_view arg = argv[i];
		if (arg == "--diagnostics")
		{
			info.enableConsoleOutput = true;
			info.enableDebugOutput = true;
		}
		else if ((arg == "--workers" || arg == "--bench" || arg == "--warmup" ||
		          arg == "--freeze" || arg == "--capture" || arg == "--capture-count" ||
		          arg == "--frame-delay-ms") && i + 1 < argc)
		{
			++i; // A value (including a capture filename) is not another option.
		}
	}
	return info;
}

}
