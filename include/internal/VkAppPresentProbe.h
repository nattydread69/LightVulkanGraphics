// SPDX-License-Identifier: LGPL-3.0-or-later
// Copyright (C) 2026 Dr. Nathanael John Inkson
#pragma once

#include <vulkan/vulkan.h>
#include <string_view>

namespace lightGraphics::detail
{

enum class PresentProbe { Off, Pixel, Frame };

inline PresentProbe presentProbeRequested(std::string_view setting)
{
	if (setting == "pixel") return PresentProbe::Pixel;
	if (setting == "frame") return PresentProbe::Frame;
	return PresentProbe::Off;
}

inline VkExtent2D presentProbeExtent(PresentProbe mode, VkExtent2D surface)
{
	if (mode == PresentProbe::Off || surface.width == 0 || surface.height == 0) return {};
	return mode == PresentProbe::Pixel ? VkExtent2D{1, 1} : surface;
}

// Used by both ordinary capture and the GPU-only diagnostic. The main render
// pass's outgoing dependency makes colour writes available to TRANSFER first.
// The probe adds no host barrier, mapping, readback, callback or CPU fence wait.
inline void recordPresentedImageCopy(VkCommandBuffer cmd, VkImage image, VkBuffer buffer,
                                    VkExtent2D extent, bool hostReadback,
                                    PFN_vkCmdPipelineBarrier barrier = vkCmdPipelineBarrier,
                                    PFN_vkCmdCopyImageToBuffer copy = vkCmdCopyImageToBuffer)
{
	VkImageMemoryBarrier toSrc{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	toSrc.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	toSrc.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	toSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	toSrc.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	toSrc.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	toSrc.image = image;
	toSrc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
	barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
	        0, nullptr, 0, nullptr, 1, &toSrc);

	VkBufferImageCopy region{};
	region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
	region.imageExtent = {extent.width, extent.height, 1};
	copy(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);

	// Restore presentation's layout before the ordinary render-finished semaphore
	// is signalled; that signal covers every command in this submission.
	VkImageMemoryBarrier toPresent = toSrc;
	toPresent.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	toPresent.dstAccessMask = 0;
	toPresent.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	toPresent.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0,
	        0, nullptr, 0, nullptr, 1, &toPresent);

	if (hostReadback)
	{
		VkBufferMemoryBarrier toHost{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
		toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
		toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
		toHost.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		toHost.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
		toHost.buffer = buffer;
		toHost.size = VK_WHOLE_SIZE;
		barrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
		        0, nullptr, 1, &toHost, 0, nullptr);
	}
}

}
