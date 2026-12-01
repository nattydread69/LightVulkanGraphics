// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
// Swapchain image count, without a Vulkan instance or window.
#include "VkAppSwapchainImages.h"
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>

namespace
{
	using lightGraphics::detail::chooseSwapchainImageCount;
	using lightGraphics::detail::swapchainImagesRequested;

	void expect(bool condition, const char* message)
	{
		if (!condition)
		{
			throw std::runtime_error(message);
		}
	}
}

int main()
{
	try
	{
		// The Intel Windows laptop that flickered: the surface allows 2-16 images.
		expect(chooseSwapchainImageCount(2, 16) == 3,
		       "a surface allowing two images must still get three by default (as vkcube asks for)");
		expect(chooseSwapchainImageCount(2, 0) == 3, "no upper limit (maxImageCount 0) must still give three");
		expect(chooseSwapchainImageCount(1, 0) == 3, "a minimum of one must still give three");
		expect(chooseSwapchainImageCount(4, 8) == 4, "a surface minimum above three must be respected");
		expect(chooseSwapchainImageCount(2, 2) == 2, "a surface that allows only two must get two");
		expect(chooseSwapchainImageCount(1, 1) == 1, "a surface that allows only one must get one");

		// LVG_SWAPCHAIN_IMAGES=N overrides the default, within the surface's limits.
		expect(chooseSwapchainImageCount(2, 16, 2) == 2, "asking for two must give two where allowed");
		expect(chooseSwapchainImageCount(2, 16, 5) == 5, "asking for five must give five where allowed");
		expect(chooseSwapchainImageCount(3, 16, 2) == 3, "a request below the surface minimum must be raised");
		expect(chooseSwapchainImageCount(2, 4, 8) == 4, "a request above the surface maximum must be lowered");
		expect(chooseSwapchainImageCount(2, 0, 8) == 8, "with no upper limit a request must be honoured");

		expect(swapchainImagesRequested("3") == 3, "\"3\" must ask for three images");
		expect(swapchainImagesRequested("2") == 2, "\"2\" must ask for two images");
		expect(swapchainImagesRequested("") == 0, "an empty setting must keep the default");
		expect(swapchainImagesRequested("0") == 0, "zero must keep the default");
		expect(swapchainImagesRequested("-2") == 0, "a negative number must keep the default");
		expect(swapchainImagesRequested("three") == 0, "a word must keep the default");
		expect(swapchainImagesRequested("3x") == 0, "trailing characters must keep the default");
		expect(swapchainImagesRequested("1000") == 0, "an implausibly large number must keep the default");

		std::cout << "Swapchain image count tests passed\n";
		return 0;
	}
	catch (const std::exception& error)
	{
		std::cerr << error.what() << '\n';
		return 1;
	}
}
