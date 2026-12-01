// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
// No renderer is constructed: this test needs neither a display nor a GPU.
#include "DemoVulkanGraphicsOptions.h"
#include <iostream>
#include <stdexcept>

namespace
{
	void require(bool value, const char* message)
	{
		if (!value) throw std::runtime_error(message);
	}

	void checkDefaults(const lightGraphics::LightVulkanGraphicsCreateInfo& info)
	{
		const lightGraphics::LightVulkanGraphicsCreateInfo defaults;
		require(info.width == defaults.width && info.height == defaults.height &&
		        info.shaderPath == defaults.shaderPath && info.manageGlfwLifecycle == defaults.manageGlfwLifecycle,
		        "diagnostics must preserve renderer creation settings");
	}
}

int main()
{
	try
	{
		using lightGraphics::detail::demoGraphicsCreateInfo;
		const char* normal[] = {"demoVulkanGraphics", "--workers", "1", "--freeze", "1"};
		const auto quiet = demoGraphicsCreateInfo(5, normal);
		require(!quiet.enableConsoleOutput && !quiet.enableDebugOutput, "normal demo must remain quiet");
		checkDefaults(quiet);

		const char* diagnostics[] = {"demoVulkanGraphics", "--workers", "1", "--diagnostics"};
		const auto enabled = demoGraphicsCreateInfo(4, diagnostics);
		require(enabled.enableConsoleOutput && enabled.enableDebugOutput, "diagnostics must enable both logging switches before initialization");
		checkDefaults(enabled);

		const char* repeated[] = {"demoVulkanGraphics", "--diagnostics", "--freeze", "1", "--diagnostics"};
		require(demoGraphicsCreateInfo(5, repeated).enableDebugOutput, "diagnostics must accept repeated flags");
		for (const char* option : {"--workers", "--bench", "--warmup", "--freeze", "--capture", "--capture-count", "--frame-delay-ms"})
		{
			const char* value[] = {"demoVulkanGraphics", option, "--diagnostics"};
			require(!demoGraphicsCreateInfo(3, value).enableDebugOutput, "an option value must not enable diagnostics");
		}
		const char* executable[] = {"--diagnostics"};
		require(!demoGraphicsCreateInfo(1, executable).enableDebugOutput, "executable name must not be parsed as an option");
		require(!demoGraphicsCreateInfo(0, nullptr).enableDebugOutput, "empty arguments must preserve defaults");

		using lightGraphics::detail::demoFrameDelay;
		require(demoFrameDelay("0").count() == 0 && demoFrameDelay("100").count() == 100 &&
		        demoFrameDelay("1000").count() == 1000, "delay must preserve zero and accepted millisecond values");
		for (const char* invalid : {"", "-1", "1001", "100ms", "0.5", "99999999999999999999", "--diagnostics"})
		{
			bool threw = false;
			try { (void)demoFrameDelay(invalid); }
			catch (const std::invalid_argument&) { threw = true; }
			require(threw, "malformed or excessive delays must be rejected");
		}
		std::cout << "Demo diagnostic option tests passed\n";
		return 0;
	}
	catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
