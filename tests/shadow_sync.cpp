// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
// Shadow reads project to arbitrary texels in a different framebuffer/layer.
// Their dependencies must not assume matching screen coordinates. No GPU needed.
#include "VkAppShadowSync.h"
#include <iostream>
#include <stdexcept>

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
		const auto dependencies = lightGraphics::detail::shadowDependencies();
		for (const auto& dependency : dependencies)
		{
			require((dependency.dependencyFlags & (VK_DEPENDENCY_BY_REGION_BIT | VK_DEPENDENCY_VIEW_LOCAL_BIT)) == 0,
			        "shadow texels must be ordered across arbitrary framebuffer coordinates and views");
		}
		const auto& before = dependencies[0];
		require(before.srcSubpass == VK_SUBPASS_EXTERNAL && before.dstSubpass == 0,
		        "the incoming dependency must cover earlier scene sampling before shadow-map reuse");
		require((before.srcStageMask & VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) != 0 &&
		        (before.srcAccessMask & VK_ACCESS_SHADER_READ_BIT) != 0,
		        "earlier fragment sampling must finish before the image is rewritten");
		require((before.dstStageMask & VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT) != 0 &&
		        (before.dstAccessMask & VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT) != 0,
		        "the shadow-map layout transition and load-op clear must wait for earlier readers");

		const auto& after = dependencies[1];
		require(after.srcSubpass == 0 && after.dstSubpass == VK_SUBPASS_EXTERNAL,
		        "the outgoing dependency must cover later scene sampling");
		const VkPipelineStageFlags depthStages = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
		require((after.srcStageMask & depthStages) == depthStages &&
		        (after.srcAccessMask & VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT) != 0,
		        "both depth-test stages and depth stores must become available to sampling");
		require((after.dstStageMask & VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT) != 0 &&
		        (after.dstAccessMask & VK_ACCESS_SHADER_READ_BIT) != 0,
		        "shadow writes must be visible to later fragment sampling");
		std::cout << "Shadow synchronization tests passed\n";
		return 0;
	}
	catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
