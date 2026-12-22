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

#pragma once

// Volumes that stop at solid surfaces (VkApp::setVolumeDepthOcclusion, VkAppSceneDepth.cpp).
//
// A shader cannot sample the depth buffer the render pass is writing, so a frame with such a
// volume begins the scene pass with `firstPass` (the scene pass, but keeping colour and depth in
// their attachment layouts and storing the depth), ends it just before the first volume, copies
// the depth into `image` (with explicit barriers) and goes on in `resumePass` (the scene pass,
// loading colour and depth). Both are compatible with the scene pass -- the same attachments and
// the same dependencies (scenePassDependencies) -- so they use its framebuffers and pipelines;
// the second ends in the scene pass's final layouts, so nothing after the scene pass sees a
// difference. Frames without such a volume use the scene pass unchanged.
//
// Kept in a side table keyed by application, like the volume styles and transforms, so VkApp's
// layout does not change.

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <set>

namespace lightGraphics
{
class VkApp;

namespace detail
{
	struct SceneDepthState
	{
		bool checked = false;   // `supported` has been decided for `format`
		bool supported = false; // the depth format can be copied and sampled
		VkFormat format = VK_FORMAT_UNDEFINED;
		VkRenderPass firstPass = VK_NULL_HANDLE;
		VkRenderPass resumePass = VK_NULL_HANDLE;
		VkImage image = VK_NULL_HANDLE; // the copy, SHADER_READ_ONLY_OPTIMAL between frames
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
		VkSampler sampler = VK_NULL_HANDLE;
		VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
		VkDescriptorSet set = VK_NULL_HANDLE;
		bool setStale = true;      // `set` does not yet name the current copy
		bool splitPending = false; // this frame began with firstPass and has not been split yet
		bool copied = false;       // this frame's depth is in `image`
		std::set<std::uint32_t> ignoring; // volume slots drawn without stopping at solid surfaces
	};

	SceneDepthState& sceneDepthState(const VkApp* app);
	void forgetSceneDepth(const VkApp* app);
	std::array<VkSubpassDependency, 2> scenePassDependencies(bool post);
} // namespace detail
} // namespace lightGraphics
