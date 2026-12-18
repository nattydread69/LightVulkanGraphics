// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
// Vulkan portability support (MoltenVK on macOS and other non-conformant layered implementations).
//
// Since Vulkan loader 1.3.216 a portability implementation such as MoltenVK is only enumerated when the instance enables
// VK_KHR_portability_enumeration and sets VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR; without both, macOS reports
// no GPU at all. A device that advertises VK_KHR_portability_subset must have that extension enabled at device creation.
// The names and the flag value are spelled out here because VK_KHR_portability_subset is a provisional extension (its
// macro needs VK_ENABLE_BETA_EXTENSIONS) and older SDK headers lack the enumeration extension.
#pragma once

#include <vulkan/vulkan.h>
#include <algorithm>
#include <cstring>
#include <span>

namespace lightGraphics::detail
{

inline constexpr const char* kPortabilityEnumerationExtension = "VK_KHR_portability_enumeration";
inline constexpr const char* kPortabilitySubsetExtension = "VK_KHR_portability_subset";
inline constexpr VkInstanceCreateFlags kEnumeratePortabilityBit = 0x00000001; // VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR

// Subtracted from a portability device's selection score. Larger than any difference between conformant device
// scores, so a fully conformant GPU is always preferred and selection on Linux/Windows is unchanged.
inline constexpr int kPortabilityDeviceScorePenalty = 10000;

inline bool hasExtensionNamed(std::span<const VkExtensionProperties> extensions, const char* name)
{
	return std::any_of(extensions.begin(), extensions.end(),
	                   [name](const VkExtensionProperties& extension)
	                   {
		                   return std::strcmp(extension.extensionName, name) == 0;
	                   });
}

// True when the loader offers portability enumeration; the caller then enables the extension and sets
// kEnumeratePortabilityBit in VkInstanceCreateInfo::flags.
inline bool shouldEnablePortabilityEnumeration(std::span<const VkExtensionProperties> instanceExtensions)
{
	return hasExtensionNamed(instanceExtensions, kPortabilityEnumerationExtension);
}

// True when the device is a portability implementation; the Vulkan specification then requires the application to
// enable VK_KHR_portability_subset.
inline bool isPortabilityDevice(std::span<const VkExtensionProperties> deviceExtensions)
{
	return hasExtensionNamed(deviceExtensions, kPortabilitySubsetExtension);
}

}
