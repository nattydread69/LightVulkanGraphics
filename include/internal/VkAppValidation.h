// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
#pragma once

#include <vulkan/vulkan.h>
#include <array>

namespace lightGraphics::detail
{
	// Owns the pNext node until vkCreateInstance returns. Vulkan feature-enable
	// values are enum constants, not macros: guard on the extension itself.
	class ValidationFeatures
	{
	public:
		const void* chain(bool supported, const void* next)
		{
#if defined(VK_EXT_validation_features)
			if (supported)
			{
				info_ = {};
				info_.sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT;
				info_.pNext = next;
				info_.enabledValidationFeatureCount = static_cast<uint32_t>(features_.size());
				info_.pEnabledValidationFeatures = features_.data();
				return &info_;
			}
#else
			(void)supported;
#endif
			return next;
		}

	private:
#if defined(VK_EXT_validation_features)
		inline static constexpr std::array<VkValidationFeatureEnableEXT, 2> features_ = {
			VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT,
			VK_VALIDATION_FEATURE_ENABLE_BEST_PRACTICES_EXT
		};
		VkValidationFeaturesEXT info_{};
#endif
	};
}
