// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
// Exercise the Vulkan portability decisions (MoltenVK on macOS) without creating a Vulkan instance or window.
#include "VkAppPortability.h"
#include <cstring>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
	using namespace lightGraphics::detail;

	std::vector<VkExtensionProperties> extensionList(std::initializer_list<const char*> names)
	{
		std::vector<VkExtensionProperties> list;
		for (const char* name : names)
		{
			VkExtensionProperties properties{};
			std::strncpy(properties.extensionName, name, VK_MAX_EXTENSION_NAME_SIZE - 1);
			properties.specVersion = 1;
			list.push_back(properties);
		}
		return list;
	}

	void require(bool condition, const char* message)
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
		// A typical Linux/Windows loader: no portability extension, so instance creation is unchanged.
		require(!shouldEnablePortabilityEnumeration(extensionList({"VK_KHR_surface", "VK_KHR_xcb_surface"})),
		        "portability enumeration must not be enabled when the loader does not offer it");
		require(!shouldEnablePortabilityEnumeration({}), "an empty extension list needs no portability enumeration");

		// The macOS loader with MoltenVK offers it alongside the Metal surface extension.
		require(shouldEnablePortabilityEnumeration(
		            extensionList({"VK_KHR_surface", "VK_EXT_metal_surface", "VK_KHR_portability_enumeration"})),
		        "portability enumeration must be enabled when the loader offers it");

		// Exact names only: a longer or shorter name must not match.
		require(!shouldEnablePortabilityEnumeration(extensionList({"VK_KHR_portability_enumeration_extra"})),
		        "extension names must match exactly");
		require(!isPortabilityDevice(extensionList({"VK_KHR_portability"})), "device extension names must match exactly");

		// Conformant GPU vs MoltenVK device.
		require(!isPortabilityDevice(extensionList({"VK_KHR_swapchain", "VK_KHR_maintenance1"})),
		        "a conformant device is not a portability device");
		require(isPortabilityDevice(extensionList({"VK_KHR_swapchain", "VK_KHR_portability_subset"})),
		        "a device advertising VK_KHR_portability_subset must enable it");

		// The specification's values, spelled out in the header for SDKs without the extension headers.
		require(std::strcmp(kPortabilityEnumerationExtension, "VK_KHR_portability_enumeration") == 0,
		        "portability enumeration extension name");
		require(std::strcmp(kPortabilitySubsetExtension, "VK_KHR_portability_subset") == 0,
		        "portability subset extension name");
		require(kEnumeratePortabilityBit == 0x00000001u, "VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR value");
#if defined(VK_KHR_portability_enumeration)
		require(kEnumeratePortabilityBit == VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR,
		        "flag must match the SDK header");
		require(std::strcmp(kPortabilityEnumerationExtension, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0,
		        "name must match the SDK header");
#endif

		// VkApp's device score is type (0..4000) + shared queue (100) + up to 1024 for the image size limit, so the
		// widest gap between two conformant devices is 5124. The penalty must exceed it, so any conformant device
		// beats a portability device and selection on Linux/Windows cannot change.
		require(kPortabilityDeviceScorePenalty > 4000 + 100 + 1024,
		        "the portability penalty must exceed every conformant score difference");
	}
	catch (const std::exception& error)
	{
		std::cerr << "portability_test failed: " << error.what() << '\n';
		return 1;
	}
	std::cout << "portability_test passed\n";
	return 0;
}
