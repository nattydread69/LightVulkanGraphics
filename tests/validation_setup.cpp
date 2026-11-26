// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
// No window or GPU needed. The optional integration part needs an SDK layer and
// Vulkan driver; their absence is reported, and the feature-chain checks still run.
#include "VkAppValidation.h"
#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace
{
	void require(bool value, const char* message)
	{
		if (!value) throw std::runtime_error(message);
	}
}

int main()
{
	try
	{
		lightGraphics::detail::ValidationFeatures setup;
		VkDebugUtilsMessengerCreateInfoEXT debug{};
		debug.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
		require(setup.chain(false, nullptr) == nullptr, "unsupported validation features must not add a node");
		require(setup.chain(false, &debug) == &debug, "unsupported features must preserve the debug messenger");
#if defined(VK_EXT_validation_features)
		auto const* node = static_cast<const VkValidationFeaturesEXT*>(setup.chain(true, &debug));
		require(node != nullptr && node->sType == VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT, "supported features must add the Vulkan feature node");
		require(node->pNext == &debug, "feature node must preserve the rest of the chain");
		require(node->enabledValidationFeatureCount == 2, "both intended checks must be requested");
		auto const* features = node->pEnabledValidationFeatures;
		require(std::find(features, features + 2, VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT) != features + 2,
		        "synchronization validation must actually be enabled (the name is an enum, not a preprocessor macro)");
		require(std::find(features, features + 2, VK_VALIDATION_FEATURE_ENABLE_BEST_PRACTICES_EXT) != features + 2,
		        "best-practices validation must be enabled");
		require(node->disabledValidationFeatureCount == 0, "no validation checks should be disabled");
		require(setup.chain(false, &debug) == &debug, "disabling after a supported call must not retain an old node");
		require(static_cast<const VkValidationFeaturesEXT*>(setup.chain(true, nullptr))->pNext == nullptr,
		        "features must work without a debug messenger");

		uint32_t count = 0;
		require(vkEnumerateInstanceLayerProperties(&count, nullptr) == VK_SUCCESS, "cannot enumerate Vulkan instance layers");
		std::vector<VkLayerProperties> layers(count);
		require(vkEnumerateInstanceLayerProperties(&count, layers.data()) == VK_SUCCESS, "cannot read Vulkan instance layers");
		const char* name = "VK_LAYER_KHRONOS_validation";
		bool const installed = std::any_of(layers.begin(), layers.end(), [name](const VkLayerProperties& layer) { return std::strcmp(layer.layerName, name) == 0; });
		if (installed)
		{
			require(vkEnumerateInstanceExtensionProperties(name, &count, nullptr) == VK_SUCCESS, "cannot query the validation layer's own extensions");
			std::vector<VkExtensionProperties> extensions(count);
			require(vkEnumerateInstanceExtensionProperties(name, &count, extensions.data()) == VK_SUCCESS, "cannot read validation-layer extensions");
			bool const supported = std::any_of(extensions.begin(), extensions.end(), [](const VkExtensionProperties& extension)
			{
				return std::strcmp(extension.extensionName, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME) == 0;
			});
			if (supported)
			{
				const char* extension = VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME;
				VkApplicationInfo application{}; application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO; application.apiVersion = VK_API_VERSION_1_1;
				VkInstanceCreateInfo info{}; info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO; info.pApplicationInfo = &application;
				// A machine may have the SDK layer but no Vulkan driver. Probe without
				// our feature chain first, so a broken chain can never be mistaken for
				// a missing driver and silently skipped.
				VkInstance instance = VK_NULL_HANDLE;
				VkResult const baseline = vkCreateInstance(&info, nullptr, &instance);
				if (baseline == VK_ERROR_INCOMPATIBLE_DRIVER)
				{
					std::cout << "No compatible Vulkan driver; feature-chain checks passed\n";
					return 0;
				}
				require(baseline == VK_SUCCESS, "baseline Vulkan instance creation failed");
				vkDestroyInstance(instance, nullptr);
				instance = VK_NULL_HANDLE;
				info.enabledLayerCount = 1; info.ppEnabledLayerNames = &name;
				info.enabledExtensionCount = 1; info.ppEnabledExtensionNames = &extension;
				info.pNext = setup.chain(true, nullptr);
				require(vkCreateInstance(&info, nullptr, &instance) == VK_SUCCESS, "real validation-enabled Vulkan instance creation failed");
				vkDestroyInstance(instance, nullptr);
				std::cout << "Created a Vulkan instance with synchronization and best-practices validation\n";
			}
			else std::cout << "SDK layer has no validation-features extension; feature-chain checks passed\n";
		}
		else std::cout << "SDK validation layer is not installed; feature-chain checks passed\n";
#endif
		std::cout << "Validation setup tests passed\n";
		return 0;
	}
	catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
