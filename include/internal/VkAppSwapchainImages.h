// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>

namespace lightGraphics::detail
{
	// Swapchain images asked for by default, in every present mode. Three is what vkcube
	// (Vulkan-Tools' reference cube) and the Khronos samples use.
	//
	// Two images is the minimum the surface allows, but it means every frame clears and
	// redraws the image that was on screen until the previous present. On Intel's Windows
	// driver (32.0.101.8724, FIFO, windowed) the window then showed some frames part-drawn:
	// only the clear colour, or the scene without its last draw calls (screen text, GUI),
	// more often the longer the GPU took per frame. vkcube, with three images, did not
	// flicker on the same laptop. With three, the image being redrawn left the screen a
	// whole present earlier.
	inline constexpr std::uint32_t kDefaultSwapchainImages = 3;

	// LVG_SWAPCHAIN_IMAGES=N: a positive whole number, else 0 (not set / ignored).
	inline std::uint32_t swapchainImagesRequested(const std::string& setting)
	{
		char* end = nullptr;
		const long value = std::strtol(setting.c_str(), &end, 10);
		if (end == setting.c_str() || *end != '\0' || value <= 0 || value > 64)
		{
			return 0;
		}
		return static_cast<std::uint32_t>(value);
	}

	// requested: from swapchainImagesRequested(), 0 for the default. maxImageCount 0
	// means the surface sets no upper limit (VkSurfaceCapabilitiesKHR).
	inline std::uint32_t chooseSwapchainImageCount(std::uint32_t minImageCount, std::uint32_t maxImageCount,
	                                               std::uint32_t requested = 0)
	{
		std::uint32_t count = std::max(requested > 0 ? requested : kDefaultSwapchainImages, minImageCount);
		if (maxImageCount > 0)
		{
			count = std::min(count, maxImageCount);
		}
		return count;
	}
}
