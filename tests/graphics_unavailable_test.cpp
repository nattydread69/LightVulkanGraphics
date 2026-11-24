// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Light Vulkan Graphics
// Copyright (C) 2026 Dr. Nathanael John Inkson
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Lesser General Public License as published
// by the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Lesser General Public License for more details.
//
// You should have received a copy of the GNU Lesser General Public License
// along with this program.  If not, see <https://www.gnu.org/licenses/>.

// A machine with no usable Vulkan driver must get lightGraphics::GraphicsUnavailableError from
// VkApp::init, with a message the end user can act on, not a raw Vulkan error or a crash. This test makes
// a working machine look driverless by pointing the Vulkan loader at a driver manifest that does not
// exist, then checks what the application would catch.
//
// Needs no GPU. It was run on Linux both with a display and with DISPLAY/WAYLAND_DISPLAY unset, and
// reached the Vulkan stage both times. If a platform fails at the window first, that is reported as the
// same error type and still passes; the test prints which stage failed.
//
// Not covered here: a machine with no Vulkan loader at all (no vulkan-1.dll / libvulkan). That fails when
// the library is loaded, before any of this code runs, and can only be tried on such a machine (see
// docs/WINDOWS.md in SoundRigs, "Testing on a machine with no Vulkan driver").

#include "LightVulkanGraphicsLogging.h"
#include "VkApp.h"

#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>

namespace
{
	int failures = 0;

	void check(bool ok, const std::string& what)
	{
		std::cout << (ok ? "ok:   " : "FAIL: ") << what << "\n";
		if (!ok)
		{
			++failures;
		}
	}

	void setEnvironment(const char* name, const char* value)
	{
#ifdef _WIN32
		_putenv_s(name, value);
#else
		setenv(name, value, 1);
#endif
	}

	bool contains(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }
}

int main()
{
	// Before anything touches Vulkan, so the loader sees no driver: both spellings, because the loader
	// renamed the variable (VK_ICD_FILENAMES is the older one, VK_DRIVER_FILES the newer).
	setEnvironment("VK_ICD_FILENAMES", "lvg-test-no-such-driver.json");
	setEnvironment("VK_DRIVER_FILES", "lvg-test-no-such-driver.json");

	bool initSucceeded = false;
	bool caughtUnavailable = false;
	bool caughtOther = false;
	std::string userMessage;
	std::string technical;
	std::string otherMessage;
	try
	{
		lightGraphics::VkApp app;
		app.init(320, 240, "graphics-unavailable-test");
		initSucceeded = true;
	}
	catch (const lightGraphics::GraphicsUnavailableError& error)
	{
		caughtUnavailable = true;
		userMessage = error.what();
		technical = error.technicalDetail();
	}
	catch (const std::exception& error)
	{
		caughtOther = true;
		otherMessage = error.what();
	}

	check(!initSucceeded, "init does not succeed when the loader is given no driver");
	check(caughtUnavailable, "the failure is a GraphicsUnavailableError, not another exception type");
	if (caughtOther)
	{
		std::cout << "      got a different exception instead: " << otherMessage << "\n";
	}
	if (caughtUnavailable)
	{
		const bool windowStage = contains(userMessage, "window");
		std::cout << "note: failed at the " << (windowStage ? "window" : "Vulkan") << " stage\n"
				  << "      message:   " << userMessage << "\n"
				  << "      technical: " << technical << "\n";
		check(!userMessage.empty(), "the message for the user is not empty");
		check(contains(userMessage, "driver"), "the message tells the user to look at their graphics driver");
		check(!technical.empty() && technical != userMessage, "the technical detail is kept separately from the user message");
		check(!contains(userMessage, "VK_") && !contains(userMessage, "vk"), "the user message has no raw Vulkan identifiers");
	}

	std::cout << (failures == 0 ? "PASSED (0 failures)\n" : "FAILED (" + std::to_string(failures) + " failures)\n");
	return failures == 0 ? 0 : 1;
}
