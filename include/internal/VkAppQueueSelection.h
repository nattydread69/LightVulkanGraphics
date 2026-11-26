// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
#pragma once

#include <vulkan/vulkan.h>
#include <cstdint>
#include <optional>
#include <span>

namespace lightGraphics::detail
{

struct QueueFamilySupport
{
	VkQueueFlags flags = 0;
	uint32_t queueCount = 0;
	bool present = false;
};

struct QueueFamilySelection
{
	uint32_t graphicsFamily;
	uint32_t presentFamily;
};

inline std::optional<QueueFamilySelection> selectQueueFamilies(std::span<const QueueFamilySupport> families)
{
	std::optional<uint32_t> graphics, present, combined;
	for (uint32_t i = 0; i < families.size(); ++i)
	{
		const auto& family = families[i];
		if (family.queueCount == 0) continue;
		const bool supportsGraphics = (family.flags & VK_QUEUE_GRAPHICS_BIT) != 0;
		if (supportsGraphics) graphics = i;
		if (family.present) present = i;
		if (supportsGraphics && family.present) combined = i;
	}
	// Avoid an unnecessary split between rendering and presentation. As before,
	// choose the last qualifying family; retain separate queues where required.
	if (combined) return QueueFamilySelection{*combined, *combined};
	if (graphics && present) return QueueFamilySelection{*graphics, *present};
	return std::nullopt;
}

}
