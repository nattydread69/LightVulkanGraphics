// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
// The diagnostic must wait on this submission's fence, report failed waits,
// and leave the default frame-overlap path alone. No display or GPU needed.
#include "VkAppFrameSync.h"
#include <cstdint>
#include <iostream>
#include <string>
#include <type_traits>

namespace
{
	void require(bool value, const char* message)
	{
		if (!value) throw std::runtime_error(message);
	}

	template<typename Handle>
	Handle opaqueHandle(std::uintptr_t value)
	{
		if constexpr (std::is_pointer_v<Handle>) return reinterpret_cast<Handle>(value);
		else return static_cast<Handle>(value);
	}

	VkDevice expectedDevice = VK_NULL_HANDLE;
	VkFence expectedFence = VK_NULL_HANDLE;
	VkResult nextResult = VK_SUCCESS;
	unsigned calls = 0;
	bool correctArguments = true;

	VKAPI_ATTR VkResult VKAPI_CALL waitForFences(VkDevice device, uint32_t count, const VkFence* fences,
	                                           VkBool32 waitAll, uint64_t timeout)
	{
		++calls;
		correctArguments = correctArguments && device == expectedDevice && count == 1 && fences != nullptr &&
		                   *fences == expectedFence && waitAll == VK_TRUE && timeout == UINT64_MAX;
		return nextResult;
	}
}

int main()
{
	try
	{
		using lightGraphics::detail::serializeFramesRequested;
		using lightGraphics::detail::waitForSerializedFrame;
		require(serializeFramesRequested("1") && serializeFramesRequested("on"), "explicit opt-in must enable serialization");
		for (const char* value : {"", "0", "off", "false", "garbage", "10"})
		{
			require(!serializeFramesRequested(value), "unset, disabled and invalid settings must preserve normal overlap");
		}
		waitForSerializedFrame(false, VK_NULL_HANDLE, VK_NULL_HANDLE, waitForFences);
		require(calls == 0, "normal rendering must not add a wait");

		// These distinct opaque handles are only inspected by the fake wait.
		expectedDevice = opaqueHandle<VkDevice>(1);
		expectedFence = opaqueHandle<VkFence>(2);
		waitForSerializedFrame(true, expectedDevice, expectedFence, waitForFences);
		expectedFence = opaqueHandle<VkFence>(3);
		waitForSerializedFrame(true, expectedDevice, expectedFence, waitForFences);
		require(calls == 2 && correctArguments, "each frame must wait on its own fence with an unlimited timeout");

		for (VkResult result : {VK_ERROR_DEVICE_LOST, VK_TIMEOUT})
		{
			nextResult = result;
			bool threw = false;
			try { waitForSerializedFrame(true, expectedDevice, expectedFence, waitForFences); }
			catch (const std::runtime_error& error)
			{
				threw = std::string(error.what()).find("LVG_SERIALIZE_FRAMES") != std::string::npos;
			}
			require(threw, "a failed diagnostic wait must not be silently ignored");
		}
		waitForSerializedFrame(false, expectedDevice, expectedFence, waitForFences);
		require(calls == 4 && correctArguments, "disabled diagnostic must not invoke even a failing wait");
		std::cout << "Frame synchronization diagnostic tests passed\n";
		return 0;
	}
	catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
