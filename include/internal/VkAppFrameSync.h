// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
#pragma once

#include <vulkan/vulkan.h>
#include <stdexcept>
#include <string_view>

namespace lightGraphics::detail
{
	inline bool serializeFramesRequested(std::string_view setting)
	{
		return setting == "1" || setting == "on";
	}

	// Diagnostic only: match capture's post-present rendering wait without its
	// image transitions, readback or PNG work. Presentation itself can still be
	// pending after this fence signals. Normal rendering adds no wait.
	inline void waitForSerializedFrame(bool enabled, VkDevice device, VkFence fence,
	                                  PFN_vkWaitForFences wait = vkWaitForFences)
	{
		if (enabled && wait(device, 1, &fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
		{
			throw std::runtime_error("LVG_SERIALIZE_FRAMES: failed to wait for the rendered frame");
		}
	}
}
