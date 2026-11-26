// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
// Exercise queue selection without creating a Vulkan instance or window.
#include "VkAppQueueSelection.h"
#include <initializer_list>
#include <iostream>
#include <stdexcept>

namespace
{
	using lightGraphics::detail::QueueFamilySelection;
	using lightGraphics::detail::QueueFamilySupport;
	using lightGraphics::detail::selectQueueFamilies;

	void expect(std::initializer_list<QueueFamilySupport> families,
	            std::optional<QueueFamilySelection> expected, const char* message)
	{
		const auto selected = selectQueueFamilies({families.begin(), families.size()});
		if (selected.has_value() != expected.has_value() ||
		    (selected && (selected->graphicsFamily != expected->graphicsFamily ||
		                  selected->presentFamily != expected->presentFamily)))
		{
			throw std::runtime_error(message);
		}
	}
}

int main()
{
	try
	{
		constexpr VkQueueFlags graphics = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
		constexpr VkQueueFlags compute = VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
		constexpr VkQueueFlags transfer = VK_QUEUE_TRANSFER_BIT;
		expect({{graphics, 1, true}, {compute, 1, true}, {transfer, 1, true}}, QueueFamilySelection{0, 0},
		       "later present-only families must not replace a combined graphics/present family");
		expect({{graphics, 1, false}, {graphics, 1, true}, {transfer, 1, true}}, QueueFamilySelection{1, 1},
		       "a combined family must be found after a graphics-only family");
		expect({{graphics, 1, true}, {graphics, 1, false}}, QueueFamilySelection{0, 0},
		       "a later graphics-only family must not split a combined family");
		expect({{graphics, 1, false}, {transfer, 1, true}}, QueueFamilySelection{0, 1},
		       "devices requiring separate graphics/present families must remain supported");
		expect({{transfer, 1, true}, {graphics, 1, false}, {graphics, 1, false}, {transfer, 1, true}},
		       QueueFamilySelection{2, 3}, "split-queue fallback must retain the existing last-family preference");
		expect({{graphics, 1, true}, {graphics, 1, true}}, QueueFamilySelection{1, 1},
		       "multiple combined families must retain the existing last-family preference");
		expect({{graphics, 0, true}, {graphics, 1, false}, {transfer, 1, true}}, QueueFamilySelection{1, 2},
		       "a family with no queues cannot be selected");
		expect({}, std::nullopt, "an empty device must be rejected");
		expect({{compute, 1, true}}, std::nullopt, "presentation without graphics is insufficient");
		expect({{graphics, 1, false}}, std::nullopt, "graphics without presentation is insufficient");
		expect({{graphics, 0, true}}, std::nullopt, "zero queues cannot provide either capability");
		std::cout << "Queue family selection tests passed\n";
		return 0;
	}
	catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
