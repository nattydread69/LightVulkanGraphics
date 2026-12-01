// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
// No GPU needed: intercept the commands to verify the diagnostic's bounded
// copy and its return to a presentable layout, including ordinary capture.
#include "VkAppPresentProbe.h"
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

namespace
{
	void require(bool value, const char* message)
	{
		if (!value) throw std::runtime_error(message);
	}

	template<typename Handle> Handle handle(std::uintptr_t value)
	{
		if constexpr (std::is_pointer_v<Handle>) return reinterpret_cast<Handle>(value);
		else return static_cast<Handle>(value);
	}

	const VkCommandBuffer expectedCommand = handle<VkCommandBuffer>(1);
	const VkImage expectedImage = handle<VkImage>(2);
	const VkBuffer expectedBuffer = handle<VkBuffer>(3);
	std::string commands;
	std::vector<VkImageMemoryBarrier> imageBarriers;
	VkExtent3D copiedExtent{};
	unsigned hostBarriers = 0;

	VKAPI_ATTR void VKAPI_CALL barrier(VkCommandBuffer cmd, VkPipelineStageFlags src, VkPipelineStageFlags dst,
	                                  VkDependencyFlags flags, uint32_t memoryCount, const VkMemoryBarrier*,
	                                  uint32_t bufferCount, const VkBufferMemoryBarrier* buffers,
	                                  uint32_t imageCount, const VkImageMemoryBarrier* images)
	{
		commands += 'B';
		require(cmd == expectedCommand && flags == 0 && memoryCount == 0 && src == VK_PIPELINE_STAGE_TRANSFER_BIT,
		        "copy barriers must chain on the render pass transfer dependency");
		if (imageCount == 1)
		{
			require(bufferCount == 0 && images && images->image == expectedImage &&
			        images->srcQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED &&
			        images->dstQueueFamilyIndex == VK_QUEUE_FAMILY_IGNORED &&
			        images->subresourceRange.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT &&
			        images->subresourceRange.levelCount == 1 && images->subresourceRange.layerCount == 1,
			        "image barriers must cover only the target swapchain colour image without ownership transfer");
			require(dst == (imageBarriers.empty() ? VK_PIPELINE_STAGE_TRANSFER_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT),
			        "the copy must precede the final presentation transition");
			imageBarriers.push_back(*images);
		}
		else
		{
			require(imageCount == 0 && bufferCount == 1 && buffers && buffers->buffer == expectedBuffer &&
			        buffers->srcAccessMask == VK_ACCESS_TRANSFER_WRITE_BIT && buffers->dstAccessMask == VK_ACCESS_HOST_READ_BIT &&
			        buffers->size == VK_WHOLE_SIZE && dst == VK_PIPELINE_STAGE_HOST_BIT,
			        "ordinary capture must make the copied buffer available to host reads");
			++hostBarriers;
		}
	}

	VKAPI_ATTR void VKAPI_CALL copy(VkCommandBuffer cmd, VkImage image, VkImageLayout layout, VkBuffer buffer,
	                               uint32_t count, const VkBufferImageCopy* regions)
	{
		commands += 'C';
		require(cmd == expectedCommand && image == expectedImage && buffer == expectedBuffer &&
		        layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && count == 1 && regions,
		        "the copy must use its own buffer and the transfer layout");
		require(regions->bufferOffset == 0 && regions->bufferRowLength == 0 && regions->bufferImageHeight == 0 &&
		        regions->imageOffset.x == 0 && regions->imageOffset.y == 0 && regions->imageOffset.z == 0 &&
		        regions->imageSubresource.aspectMask == VK_IMAGE_ASPECT_COLOR_BIT &&
		        regions->imageSubresource.mipLevel == 0 && regions->imageSubresource.baseArrayLayer == 0 &&
		        regions->imageSubresource.layerCount == 1,
		        "copy bounds must match the tightly packed allocation at the image origin");
		copiedExtent = regions->imageExtent;
	}
}

int main()
{
	try
	{
		using namespace lightGraphics::detail;
		for (const char* value : {"", "0", "off", "1", "pixels", "garbage"})
			require(presentProbeRequested(value) == PresentProbe::Off, "only explicit probe modes may change rendering");
		require(presentProbeRequested("pixel") == PresentProbe::Pixel && presentProbeRequested("frame") == PresentProbe::Frame,
		        "both documented probe modes must be recognized");
		require(presentProbeExtent(PresentProbe::Off, {2000, 1000}).width == 0 &&
		        presentProbeExtent(PresentProbe::Pixel, {0, 1000}).width == 0,
		        "disabled or empty surfaces must not request a copy");
		for (PresentProbe mode : {PresentProbe::Pixel, PresentProbe::Frame})
		{
			const VkExtent2D extent = presentProbeExtent(mode, {2000, 1000});
			require(extent.width == (mode == PresentProbe::Pixel ? 1u : 2000u) &&
			        extent.height == (mode == PresentProbe::Pixel ? 1u : 1000u), "probe extent must bound the allocation and copy");
			for (bool hostReadback : {false, true})
			{
				commands.clear(); imageBarriers.clear(); hostBarriers = 0;
				recordPresentedImageCopy(expectedCommand, expectedImage, expectedBuffer, extent, hostReadback, barrier, copy);
				require(commands == (hostReadback ? "BCBB" : "BCB") && hostBarriers == (hostReadback ? 1u : 0u),
				        "the GPU-only probe must omit host readback work; capture must retain it");
				require(copiedExtent.width == extent.width && copiedExtent.height == extent.height && copiedExtent.depth == 1,
				        "copy extent must fit the probe buffer exactly");
				require(imageBarriers.size() == 2 && imageBarriers[0].oldLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR &&
				        imageBarriers[0].newLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL && imageBarriers[0].srcAccessMask == 0 &&
				        imageBarriers[0].dstAccessMask == VK_ACCESS_TRANSFER_READ_BIT &&
				        imageBarriers[1].oldLayout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL &&
				        imageBarriers[1].newLayout == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR &&
				        imageBarriers[1].srcAccessMask == VK_ACCESS_TRANSFER_READ_BIT && imageBarriers[1].dstAccessMask == 0,
				        "presentation must receive the image back after the transfer read");
			}
		}
		std::cout << "Presentation copy diagnostic tests passed\n";
		return 0;
	}
	catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
