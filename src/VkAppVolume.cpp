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

#include "VkApp.h"
#include "VkAppSceneDepth.h"
#include "VkAppPostProcess.h"

#include <optional>
#include <map>
#include <glm/gtc/matrix_transform.hpp>

#include <array>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace lightGraphics
{
namespace
{
	// Does this SPIR-V module declare a shader interface variable of the given storage class (1 Input, 3 Output) at the given location? Used to
	// see whether a custom material's shaders take part in the velocity target (3.12). Plain scan of OpDecorate / OpVariable; a module it cannot
	// read says no.
	bool spirvHasInterface(const std::vector<char>& code, std::uint32_t storageClass, std::uint32_t location)
	{
		if (code.size() < 20 || code.size() % 4 != 0)
		{
			return false;
		}
		std::vector<std::uint32_t> words(code.size() / 4);
		std::memcpy(words.data(), code.data(), code.size());
		std::unordered_map<std::uint32_t, std::uint32_t> locations; // id -> Location
		std::unordered_map<std::uint32_t, std::uint32_t> classes;   // id -> storage class
		for (std::size_t i = 5; i < words.size();)
		{
			const std::uint32_t opcode = words[i] & 0xFFFFu;
			const std::uint32_t count = words[i] >> 16;
			if (count == 0 || i + count > words.size())
			{
				return false;
			}
			if (opcode == 71 && count >= 4 && words[i + 2] == 30) // OpDecorate target Location value
			{
				locations[words[i + 1]] = words[i + 3];
			}
			else if (opcode == 59 && count >= 4) // OpVariable type id class
			{
				classes[words[i + 2]] = words[i + 3];
			}
			i += count;
		}
		for (const auto& [id, loc] : locations)
		{
			auto it = classes.find(id);
			if (loc == location && it != classes.end() && it->second == storageClass)
			{
				return true;
			}
		}
		return false;
	}


void checkVk(VkResult result, const char* operation)
{
	if (result != VK_SUCCESS)
	{
		throw std::runtime_error(operation);
	}
}

VkFormat textureFormat(TextureFormat format)
{
	switch (format)
	{
	case TextureFormat::R8_UNORM:
		return VK_FORMAT_R8_UNORM;
	case TextureFormat::R16_UNORM:
		return VK_FORMAT_R16_UNORM;
	case TextureFormat::R16_SFLOAT:
		return VK_FORMAT_R16_SFLOAT;
	case TextureFormat::R32_SFLOAT:
		return VK_FORMAT_R32_SFLOAT;
	case TextureFormat::RGBA8_UNORM:
		return VK_FORMAT_R8G8B8A8_UNORM;
	}
	throw std::invalid_argument("Unknown TextureFormat");
}

VkCullModeFlags cullMode(CullMode mode)
{
	switch (mode)
	{
	case CullMode::None:
		return VK_CULL_MODE_NONE;
	case CullMode::Front:
		return VK_CULL_MODE_FRONT_BIT;
	case CullMode::Back:
		return VK_CULL_MODE_BACK_BIT;
	}
	return VK_CULL_MODE_NONE;
}

struct VolumePushConstants
{
	glm::vec4 cameraWorld{0.0f};
	glm::vec4 volumeMinimum{0.0f};
	glm::vec4 volumeMaximum{1.0f};
	glm::vec4 clipPlane{0.0f};
	glm::vec4 clipBoxMinimum{0.0f};
	glm::vec4 clipBoxMaximum{1.0f};
	glm::vec4 settings{1.0f};
	glm::ivec4 flags{0};
};

static_assert(sizeof(VolumePushConstants) == 128,
	"Volume push constants must fit Vulkan's minimum guaranteed size");

// Volume transforms, in a side table like the styles. Keyed by application and slot.
struct VolumeTransform
{
	glm::mat4 localToWorld{1.0f};
	glm::vec3 boxMinimum{0.0f};	// the bounds the proxy cube was built for
	glm::vec3 boxMaximum{0.0f};
};

std::mutex& volumeTransformMutex()
{
	static std::mutex mutex;
	return mutex;
}

std::map<std::pair<const VkApp*, std::uint32_t>, VolumeTransform>& volumeTransforms()
{
	static std::map<std::pair<const VkApp*, std::uint32_t>, VolumeTransform> transforms;
	return transforms;
}

std::optional<VolumeTransform> transformFor(const VkApp* app, std::uint32_t slot)
{
	std::lock_guard<std::mutex> lock(volumeTransformMutex());
	const auto it = volumeTransforms().find({app, slot});
	return it == volumeTransforms().end() ? std::nullopt : std::optional<VolumeTransform>(it->second);
}

// The unit cube carrying texture coordinates in the normal attribute, its corners moved by
// `transform` (in world space) when there is one. A mirroring transform turns the triangles
// inside out, so their winding is reversed to keep the front faces in front.
MeshData volumeProxyCube(const VolumeTransform* transform)
{
	const std::array<glm::vec3, 8> corners{{
		{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0},
		{0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1}}};
	MeshData cube;
	for (const glm::vec3& corner : corners)
	{
		MeshVertex vertex;
		vertex.position = corner;
		vertex.normal = corner;
		if (transform)
		{
			const glm::vec3 extent = transform->boxMaximum - transform->boxMinimum;
			const glm::vec3 world(transform->localToWorld *
				glm::vec4(transform->boxMinimum + corner * extent, 1.0f));
			vertex.position = (world - transform->boxMinimum) / extent;
		}
		cube.vertices.push_back(vertex);
	}
	cube.indices = {0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7,
		0, 1, 5, 0, 5, 4, 3, 7, 6, 3, 6, 2,
		0, 4, 7, 0, 7, 3, 1, 2, 6, 1, 6, 5};
	if (transform && glm::determinant(glm::mat3(transform->localToWorld)) < 0.0f)
	{
		for (std::size_t i = 0; i + 2 < cube.indices.size(); i += 3)
		{
			std::swap(cube.indices[i + 1], cube.indices[i + 2]);
		}
	}
	return cube;
}

}

// Volume render styles (3.2) live in a side table so VkApp's layout -- and with it the
// 3.x ABI -- is unchanged. Keyed by application and volume slot.
namespace
{
	std::mutex& volumeStyleMutex()
	{
		static std::mutex m;
		return m;
	}

	std::unordered_map<const void*, std::unordered_map<std::uint32_t, VolumeStyleDescription>>& volumeStyles()
	{
		static std::unordered_map<const void*, std::unordered_map<std::uint32_t, VolumeStyleDescription>> styles;
		return styles;
	}

	VolumeStyleDescription styleFor(const void* app, std::uint32_t index)
	{
		std::lock_guard<std::mutex> lock(volumeStyleMutex());
		auto& styles = volumeStyles();
		auto a = styles.find(app);
		if (a == styles.end())
		{
			return {};
		}
		auto v = a->second.find(index);
		return v == a->second.end() ? VolumeStyleDescription{} : v->second;
	}

	void forgetStyle(const void* app, std::uint32_t index)
	{
		std::lock_guard<std::mutex> lock(volumeStyleMutex());
		auto a = volumeStyles().find(app);
		if (a != volumeStyles().end())
		{
			a->second.erase(index);
		}
	}
}

namespace detail
{
	void forgetBrickedTextures(const void* app);

	void forgetVolumeStyles(const void* app)
	{
		{
			std::lock_guard<std::mutex> lock(volumeStyleMutex());
			volumeStyles().erase(app);
		}
		forgetBrickedTextures(app);
	}
}

const char* volumeRenderStyleName(VolumeRenderStyle style)
{
	switch (style)
	{
	case VolumeRenderStyle::Composite: return "composite";
	case VolumeRenderStyle::MaximumIntensity: return "maximumIntensity";
	case VolumeRenderStyle::MinimumIntensity: return "minimumIntensity";
	case VolumeRenderStyle::Isosurface: return "isosurface";
	case VolumeRenderStyle::Average: return "average";
	}
	return "composite";
}

void VkApp::setVolumeStyle(VolumeHandle handle, const VolumeStyleDescription& style)
{
	if (handle.index >= volumes_.size() || !volumes_[handle.index].alive ||
		volumes_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("setVolumeStyle received an invalid or stale volume handle");
	}
	if (!std::isfinite(style.isoValue) || !std::isfinite(style.shadingStrength))
	{
		throw std::invalid_argument("Volume style values must be finite");
	}
	std::lock_guard<std::mutex> lock(volumeStyleMutex());
	volumeStyles()[this][handle.index] = style;
}

VolumeStyleDescription VkApp::getVolumeStyle(VolumeHandle handle) const
{
	if (handle.index >= volumes_.size() || !volumes_[handle.index].alive ||
		volumes_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("getVolumeStyle received an invalid or stale volume handle");
	}
	return styleFor(this, handle.index);
}

MeshHandle VkApp::createStaticMesh(const MeshData& meshData)
{
	validateMeshData(meshData);
	const VkDeviceSize vertexBytes = sizeof(MeshVertex) * meshData.vertices.size();
	const VkDeviceSize indexBytes = sizeof(std::uint32_t) * meshData.indices.size();
	detail::Buffer vertexStaging;
	detail::Buffer indexStaging;
	createBuffer(vertexBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
		vertexStaging);
	createBuffer(indexBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
		indexStaging);
	void* mapped = nullptr;
	checkVk(vkMapMemory(device_, vertexStaging.memory, 0, vertexBytes, 0, &mapped),
		"Failed to map static mesh vertex staging memory");
	std::memcpy(mapped, meshData.vertices.data(), static_cast<std::size_t>(vertexBytes));
	vkUnmapMemory(device_, vertexStaging.memory);
	checkVk(vkMapMemory(device_, indexStaging.memory, 0, indexBytes, 0, &mapped),
		"Failed to map static mesh index staging memory");
	std::memcpy(mapped, meshData.indices.data(), static_cast<std::size_t>(indexBytes));
	vkUnmapMemory(device_, indexStaging.memory);

	const std::uint32_t index = freeCustomMeshes_.empty()
		? static_cast<std::uint32_t>(customMeshes_.size())
		: freeCustomMeshes_.back();
	if (freeCustomMeshes_.empty())
	{
		customMeshes_.emplace_back();
	}
	else
	{
		freeCustomMeshes_.pop_back();
	}
	CustomMeshResource& mesh = customMeshes_[index];
	try
	{
		createBuffer(vertexBytes,
			VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
			VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, mesh.vertexBuffer);
		createBuffer(indexBytes,
			VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
			VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, mesh.indexBuffer);
		copyBuffer(vertexStaging.buffer, mesh.vertexBuffer.buffer, vertexBytes);
		copyBuffer(indexStaging.buffer, mesh.indexBuffer.buffer, indexBytes);
	}
	catch (...)
	{
		destroyBuffer(device_, vertexStaging);
		destroyBuffer(device_, indexStaging);
		destroyBuffer(device_, mesh.vertexBuffer);
		destroyBuffer(device_, mesh.indexBuffer);
		freeCustomMeshes_.push_back(index);
		throw;
	}
	destroyBuffer(device_, vertexStaging);
	destroyBuffer(device_, indexStaging);
	mesh.alive = true;
	mesh.dynamic = false;
	mesh.maximumVertexCount = meshData.vertices.size();
	mesh.maximumIndexCount = meshData.indices.size();
	mesh.vertexCount = static_cast<std::uint32_t>(meshData.vertices.size());
	mesh.indexCount = static_cast<std::uint32_t>(meshData.indices.size());
	return {index, mesh.generation};
}

MeshHandle VkApp::createDynamicMesh(
	std::size_t maximumVertexCount,
	std::size_t maximumIndexCount)
{
	validateDynamicMeshCapacity(maximumVertexCount, maximumIndexCount);
	const std::uint32_t index = freeCustomMeshes_.empty()
		? static_cast<std::uint32_t>(customMeshes_.size())
		: freeCustomMeshes_.back();
	if (freeCustomMeshes_.empty())
	{
		customMeshes_.emplace_back();
	}
	else
	{
		freeCustomMeshes_.pop_back();
	}
	CustomMeshResource& mesh = customMeshes_[index];
	try
	{
		createBuffer(sizeof(MeshVertex) * maximumVertexCount,
			VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
			mesh.vertexBuffer);
		createBuffer(sizeof(std::uint32_t) * maximumIndexCount,
			VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
			mesh.indexBuffer);
	}
	catch (...)
	{
		destroyBuffer(device_, mesh.vertexBuffer);
		destroyBuffer(device_, mesh.indexBuffer);
		freeCustomMeshes_.push_back(index);
		throw;
	}
	mesh.alive = true;
	mesh.dynamic = true;
	mesh.maximumVertexCount = maximumVertexCount;
	mesh.maximumIndexCount = maximumIndexCount;
	return {index, mesh.generation};
}

void VkApp::updateDynamicMesh(MeshHandle handle, const MeshData& meshData)
{
	if (handle.index >= customMeshes_.size())
	{
		throw std::out_of_range("Dynamic mesh handle index is invalid");
	}
	CustomMeshResource& mesh = customMeshes_[handle.index];
	if (!mesh.alive || mesh.generation != handle.generation)
	{
		throw std::invalid_argument("Dynamic mesh handle is stale");
	}
	if (!mesh.dynamic)
	{
		throw std::invalid_argument("Static meshes cannot be updated");
	}
	validateDynamicMeshUpdate(
		mesh.maximumVertexCount, mesh.maximumIndexCount, meshData);
	void* mapped = nullptr;
	const VkDeviceSize vertexBytes = sizeof(MeshVertex) * meshData.vertices.size();
	if (sceneVelocityActive())
	{
		// 3.12: keep the vertices the last frame drew, for the previous-position stream (see advancePreviousVertices).
		detail::PreviousMesh& previous = detail::postState(this).previousMeshes[handle.index];
		const VkDeviceSize capacity = sizeof(MeshVertex) * mesh.maximumVertexCount;
		if (previous.buffer.buffer == VK_NULL_HANDLE)
		{
			createBuffer(capacity, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, previous.buffer);
			previous.bytes = capacity;
			// First sight of this mesh: nothing moved yet, so the previous vertices are the new ones.
			checkVk(vkMapMemory(device_, previous.buffer.memory, 0, vertexBytes, 0, &mapped),
				"Failed to map previous vertex memory");
			std::memcpy(mapped, meshData.vertices.data(), static_cast<std::size_t>(vertexBytes));
			vkUnmapMemory(device_, previous.buffer.memory);
			previous.updatedSinceFrame = true;
			previous.matches = false;
		}
		else if (!previous.updatedSinceFrame)
		{
			if (!previous.matches && mesh.vertexCount > 0)
			{
				// The previous frame drew the current vertices; this update is about to replace them.
				void* source = nullptr;
				const VkDeviceSize bytes = sizeof(MeshVertex) * mesh.vertexCount;
				checkVk(vkMapMemory(device_, mesh.vertexBuffer.memory, 0, bytes, 0, &source), "Failed to map dynamic mesh vertex memory");
				checkVk(vkMapMemory(device_, previous.buffer.memory, 0, bytes, 0, &mapped), "Failed to map previous vertex memory");
				std::memcpy(mapped, source, static_cast<std::size_t>(bytes));
				vkUnmapMemory(device_, previous.buffer.memory);
				vkUnmapMemory(device_, mesh.vertexBuffer.memory);
			}
			previous.updatedSinceFrame = true;
			previous.matches = false;
		}
		mapped = nullptr;
	}
	const VkDeviceSize indexBytes = sizeof(std::uint32_t) * meshData.indices.size();
	checkVk(vkMapMemory(device_, mesh.vertexBuffer.memory, 0, vertexBytes, 0, &mapped),
		"Failed to map dynamic mesh vertex memory");
	std::memcpy(mapped, meshData.vertices.data(), static_cast<std::size_t>(vertexBytes));
	vkUnmapMemory(device_, mesh.vertexBuffer.memory);
	checkVk(vkMapMemory(device_, mesh.indexBuffer.memory, 0, indexBytes, 0, &mapped),
		"Failed to map dynamic mesh index memory");
	std::memcpy(mapped, meshData.indices.data(), static_cast<std::size_t>(indexBytes));
	vkUnmapMemory(device_, mesh.indexBuffer.memory);
	mesh.vertexCount = static_cast<std::uint32_t>(meshData.vertices.size());
	mesh.indexCount = static_cast<std::uint32_t>(meshData.indices.size());
}

// 3.12: called once per frame that is drawn, before it is recorded. The previous-position stream of a dynamic mesh must hold what the last
// frame drew: a mesh that was updated since then already saved it (updateDynamicMesh) and now counts that update as seen; one that was not
// updated and whose copy is out of date gets its current vertices copied, so a mesh that stopped moving has no velocity.
void VkApp::advancePreviousVertices()
{
	if (!sceneVelocityActive())
	{
		return;
	}
	detail::PostState& post = detail::postState(this);
	for (std::uint32_t index = 0; index < customMeshes_.size(); ++index)
	{
		const CustomMeshResource& mesh = customMeshes_[index];
		if (!mesh.alive || !mesh.dynamic)
		{
			continue;
		}
		detail::PreviousMesh& previous = post.previousMeshes[index];
		if (previous.buffer.buffer == VK_NULL_HANDLE)
		{
			createBuffer(sizeof(MeshVertex) * mesh.maximumVertexCount, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
				VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, previous.buffer);
			previous.bytes = sizeof(MeshVertex) * mesh.maximumVertexCount;
			previous.matches = false;
			previous.updatedSinceFrame = false;
		}
		if (previous.updatedSinceFrame)
		{
			previous.updatedSinceFrame = false;
			previous.matches = false;
		}
		else if (!previous.matches)
		{
			if (mesh.vertexCount > 0)
			{
				void* source = nullptr;
				void* target = nullptr;
				const VkDeviceSize bytes = sizeof(MeshVertex) * mesh.vertexCount;
				checkVk(vkMapMemory(device_, mesh.vertexBuffer.memory, 0, bytes, 0, &source), "Failed to map dynamic mesh vertex memory");
				checkVk(vkMapMemory(device_, previous.buffer.memory, 0, bytes, 0, &target), "Failed to map previous vertex memory");
				std::memcpy(target, source, static_cast<std::size_t>(bytes));
				vkUnmapMemory(device_, previous.buffer.memory);
				vkUnmapMemory(device_, mesh.vertexBuffer.memory);
			}
			previous.matches = true;
		}
	}
}

void VkApp::drawMesh(
	MeshHandle meshHandle,
	const Transform& transform,
	MaterialHandle materialHandle)
{
	if (materialHandle.index >= materials_.size() ||
		!materials_[materialHandle.index].alive ||
		materials_[materialHandle.index].generation != materialHandle.generation)
	{
		throw std::invalid_argument("drawMesh received an invalid material handle");
	}
	const RenderLayer defaultLayer =
		materials_[materialHandle.index].description.alphaBlendingEnabled
		? RenderLayer::Transparent : RenderLayer::Opaque;
	drawMesh(meshHandle, transform, materialHandle, {defaultLayer, 0.0f});
}

void VkApp::drawMesh(
	MeshHandle meshHandle,
	const Transform& transform,
	MaterialHandle materialHandle,
	const DrawOptions& options)
{
	if (meshHandle.index >= customMeshes_.size() ||
		!customMeshes_[meshHandle.index].alive ||
		customMeshes_[meshHandle.index].generation != meshHandle.generation)
	{
		throw std::invalid_argument("drawMesh received an invalid mesh handle");
	}
	if (materialHandle.index >= materials_.size() ||
		!materials_[materialHandle.index].alive ||
		materials_[materialHandle.index].generation != materialHandle.generation)
	{
		throw std::invalid_argument("drawMesh received an invalid material handle");
	}
	validateDrawOptions(options);
	meshDrawRequests_.push_back(
		{meshHandle, materialHandle, transform, options, nextDrawSubmissionIndex_++});
	rebuildOrderedDrawResources();
}

void VkApp::clearMeshDraws()
{
	meshDrawRequests_.clear();
	rebuildOrderedDrawResources();
}


void VkApp::destroyMesh(MeshHandle handle)
{
	if (handle.index >= customMeshes_.size())
	{
		throw std::out_of_range("Mesh handle index is invalid");
	}
	CustomMeshResource& mesh = customMeshes_[handle.index];
	if (!mesh.alive || mesh.generation != handle.generation)
	{
		throw std::invalid_argument("Mesh handle is stale");
	}
	meshDrawRequests_.erase(
		std::remove_if(meshDrawRequests_.begin(), meshDrawRequests_.end(),
			[handle](const MeshDrawRequest& request)
			{
				return request.mesh.index == handle.index &&
					request.mesh.generation == handle.generation;
			}),
		meshDrawRequests_.end());
	rebuildOrderedDrawResources();
	// Frames in flight may still draw it: destroy the buffers once they have completed
	// (see retire()) instead of idling the device.
	detail::Buffer previousVertices;
	{
		auto& previousMeshes = detail::postState(this).previousMeshes;
		auto found = previousMeshes.find(handle.index);
		if (found != previousMeshes.end())
		{
			previousVertices = found->second.buffer;
			previousMeshes.erase(found);
		}
	}
	retire([this, vertexBuffer = mesh.vertexBuffer, indexBuffer = mesh.indexBuffer, previousVertices]() mutable
	{
		destroyBuffer(device_, vertexBuffer);
		destroyBuffer(device_, indexBuffer);
		destroyBuffer(device_, previousVertices);
	});
	mesh.vertexBuffer = {};
	mesh.indexBuffer = {};
	mesh.alive = false;
	++mesh.generation;
	freeCustomMeshes_.push_back(handle.index);
}

MaterialHandle VkApp::createMaterial(const MaterialDescription& description)
{
	validateMaterialDescription(description);
	if (description.polygonMode == PolygonMode::Line && !supportsNonSolidFill_)
	{
		throw std::runtime_error(
			"Line polygon mode is not supported by the selected Vulkan device");
	}
	if (description.shaderProgram.selection == ShaderSelection::VolumeRaymarch)
	{
		throw std::invalid_argument(
			"VolumeRaymarch is managed by createVolume, not createMaterial");
	}
	const bool hasShadowShader = !description.shaderProgram.shadowVertexShader.empty();
	if (hasShadowShader && description.shaderProgram.selection != ShaderSelection::CustomTextured)
	{
		throw std::invalid_argument("shadowVertexShader needs ShaderSelection::CustomTextured");
	}
	const std::uint32_t index = freeMaterials_.empty()
		? static_cast<std::uint32_t>(materials_.size())
		: freeMaterials_.back();
	if (freeMaterials_.empty())
	{
		materials_.emplace_back();
	}
	else
	{
		freeMaterials_.pop_back();
	}
	MaterialResource& material = materials_[index];
	material.description = description;
	const bool textured = description.shaderProgram.selection == ShaderSelection::Textured ||
		description.shaderProgram.selection == ShaderSelection::TexturedUnlit ||
		description.shaderProgram.selection == ShaderSelection::TerrainSplat ||
		description.shaderProgram.selection == ShaderSelection::CustomTextured ||
		description.shaderProgram.selection == ShaderSelection::SceneLit;
	// Textured materials: set 1 = their textures, and a fragment push constant (parameters) after the model matrix.
	std::array<VkPushConstantRange, 2> pushRanges {};
	pushRanges[0].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
	pushRanges[0].size = sizeof(glm::mat4);
	pushRanges[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
	pushRanges[1].offset = sizeof(glm::mat4);
	pushRanges[1].size = 2 * sizeof(glm::vec4);
	std::array<VkDescriptorSetLayout, 2> setLayouts {descriptorSetLayout_, textured ? materialTextureSetLayout() : VK_NULL_HANDLE};
	VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	layoutInfo.setLayoutCount = textured ? 2 : 1;
	layoutInfo.pSetLayouts = setLayouts.data();
	layoutInfo.pushConstantRangeCount = textured ? 2 : 1;
	layoutInfo.pPushConstantRanges = pushRanges.data();
	checkVk(vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &material.layout),
		"Failed to create custom material pipeline layout");
	material.textureSet = VK_NULL_HANDLE;
	material.shadowPipeline = VK_NULL_HANDLE;
	material.shadowLayout = VK_NULL_HANDLE;
	try
	{
		if (textured)
		{
			material.textureSet = createMaterialTextureSet(description);
		}
		material.pipeline = createMaterialPipeline(description, material.layout);
		if (hasShadowShader)
		{
			// Shadow pass: set 1 = the material's textures (set 0 stays unbound), vertex push constants = light view-projection and model.
			VkPushConstantRange shadowPush{};
			shadowPush.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
			shadowPush.size = 2 * sizeof(glm::mat4);
			VkPipelineLayoutCreateInfo shadowInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
			shadowInfo.setLayoutCount = 2;
			shadowInfo.pSetLayouts = setLayouts.data();
			shadowInfo.pushConstantRangeCount = 1;
			shadowInfo.pPushConstantRanges = &shadowPush;
			checkVk(vkCreatePipelineLayout(device_, &shadowInfo, nullptr, &material.shadowLayout),
				"Failed to create custom material shadow pipeline layout");
			material.shadowPipeline = createMaterialShadowPipeline(description, material.shadowLayout);
		}
	}
	catch (...)
	{
		freeMaterialTextureSet(material.textureSet);
		material.textureSet = VK_NULL_HANDLE;
		if (material.pipeline != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, material.pipeline, nullptr);
			material.pipeline = VK_NULL_HANDLE;
		}
		if (material.shadowPipeline != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, material.shadowPipeline, nullptr);
			material.shadowPipeline = VK_NULL_HANDLE;
		}
		if (material.shadowLayout != VK_NULL_HANDLE)
		{
			vkDestroyPipelineLayout(device_, material.shadowLayout, nullptr);
			material.shadowLayout = VK_NULL_HANDLE;
		}
		vkDestroyPipelineLayout(device_, material.layout, nullptr);
		material.layout = VK_NULL_HANDLE;
		freeMaterials_.push_back(index);
		throw;
	}
	material.alive = true;
	return {index, material.generation};
}

void VkApp::destroyMaterial(MaterialHandle handle)
{
	if (handle.index >= materials_.size() || !materials_[handle.index].alive ||
		materials_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("Material handle is invalid or stale");
	}
	MaterialResource& material = materials_[handle.index];
	meshDrawRequests_.erase(
		std::remove_if(meshDrawRequests_.begin(), meshDrawRequests_.end(),
			[handle](const MeshDrawRequest& request)
			{
				return request.material.index == handle.index &&
					request.material.generation == handle.generation;
			}), meshDrawRequests_.end());
	rebuildOrderedDrawResources();
	freeMaterialTextureSet(material.textureSet);
	material.textureSet = VK_NULL_HANDLE;
	retire([device = device_, pipeline = material.pipeline, layout = material.layout,
		shadowPipeline = material.shadowPipeline, shadowLayout = material.shadowLayout]()
	{
		vkDestroyPipeline(device, pipeline, nullptr);
		vkDestroyPipelineLayout(device, layout, nullptr);
		if (shadowPipeline != VK_NULL_HANDLE) vkDestroyPipeline(device, shadowPipeline, nullptr);
		if (shadowLayout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device, shadowLayout, nullptr);
	});
	material.pipeline = VK_NULL_HANDLE;
	material.layout = VK_NULL_HANDLE;
	material.shadowPipeline = VK_NULL_HANDLE;
	material.shadowLayout = VK_NULL_HANDLE;
	material.alive = false;
	++material.generation;
	freeMaterials_.push_back(handle.index);
}

// ------------------------------------------------------------------ bricked volumes
// State lives in side tables (like the 3.2 render styles) so VkApp's layout does not grow.

namespace
{
	struct BrickedState
	{
		std::uint32_t generation = 1;
		bool alive = false;
		BrickedTextureDescription description;
		Texture3DHandle atlas;
		Texture3DHandle indirection;
		std::unique_ptr<BrickPool> pool;
		std::size_t texelBytes = 0;
		// Levels of detail: one pool, its grid stacked `levels` times along z; `index` mirrors
		// the indirection texture (level-0 grid).
		std::uint32_t levels = 1;
		glm::uvec3 grid{0u};
		std::vector<std::array<std::uint8_t, 4>> index;
	};

	constexpr std::uint32_t kMaxBrickLevels = 8;

	glm::uvec3 levelGrid(const BrickedState& state, std::uint32_t level)
	{
		const std::uint32_t step = 1u << level;
		return (state.grid + glm::uvec3(step - 1)) / step;
	}

	glm::uvec3 stackedBrick(const BrickedState& state, std::uint32_t level, glm::uvec3 brick)
	{
		if (level >= state.levels)
		{
			throw std::invalid_argument("Brick level out of range");
		}
		const glm::uvec3 g = levelGrid(state, level);
		if (brick.x >= g.x || brick.y >= g.y || brick.z >= g.z)
		{
			throw std::invalid_argument("Brick coordinate outside the grid");
		}
		return {brick.x, brick.y, brick.z + state.grid.z * level};
	}

	std::size_t cellIndex(const BrickedState& state, glm::uvec3 cell)
	{
		return (static_cast<std::size_t>(cell.z) * state.grid.y + cell.y) * state.grid.x + cell.x;
	}

	// The level-0 cells a brick (given stacked) covers.
	void markCells(const BrickedState& state, glm::uvec3 stacked, std::vector<std::size_t>& dirty)
	{
		const std::uint32_t level = stacked.z / state.grid.z;
		const glm::uvec3 brick{stacked.x, stacked.y, stacked.z % state.grid.z};
		const glm::uvec3 first = brick * (1u << level);
		const glm::uvec3 last = glm::min(first + glm::uvec3(1u << level), state.grid);
		for (std::uint32_t z = first.z; z < last.z; ++z)
			for (std::uint32_t y = first.y; y < last.y; ++y)
				for (std::uint32_t x = first.x; x < last.x; ++x)
					dirty.push_back(cellIndex(state, {x, y, z}));
	}

	// The finest resident brick covering `cell`: its slot, and 255 - level in alpha.
	std::array<std::uint8_t, 4> cellTexel(const BrickedState& state, glm::uvec3 cell)
	{
		for (std::uint32_t level = 0; level < state.levels; ++level)
		{
			const glm::uvec3 brick = cell / (1u << level);
			const auto slot = state.pool->slotOf({brick.x, brick.y, brick.z + state.grid.z * level});
			if (slot)
			{
				std::array<std::uint8_t, 4> texel = BrickPool::encode(slot);
				texel[3] = static_cast<std::uint8_t>(255 - level);
				return texel;
			}
		}
		return BrickPool::encode(std::nullopt);
	}

	// Refreshes the mirror for the dirty cells and returns the texture regions to copy. They
	// point into the mirror, so upload them while the state stays untouched.
	std::vector<Texture3DRegionUpdate> indexRegions(BrickedState& state, std::vector<std::size_t>& dirty)
	{
		std::sort(dirty.begin(), dirty.end());
		dirty.erase(std::unique(dirty.begin(), dirty.end()), dirty.end());
		for (std::size_t i : dirty)
		{
			const glm::uvec3 cell{static_cast<std::uint32_t>(i % state.grid.x),
				static_cast<std::uint32_t>((i / state.grid.x) % state.grid.y),
				static_cast<std::uint32_t>(i / (static_cast<std::size_t>(state.grid.x) * state.grid.y))};
			state.index[i] = cellTexel(state, cell);
		}
		std::vector<Texture3DRegionUpdate> regions;
		if (dirty.size() > 64)
		{
			regions.push_back({{0u, 0u, 0u}, state.grid, state.index.data(), state.index.size() * 4});
			return regions;
		}
		for (std::size_t i : dirty)
		{
			const glm::uvec3 cell{static_cast<std::uint32_t>(i % state.grid.x),
				static_cast<std::uint32_t>((i / state.grid.x) % state.grid.y),
				static_cast<std::uint32_t>(i / (static_cast<std::size_t>(state.grid.x) * state.grid.y))};
			regions.push_back({cell, {1u, 1u, 1u}, state.index[i].data(), 4});
		}
		return regions;
	}

	struct AppBricks
	{
		std::vector<BrickedState> textures;
		std::vector<std::uint32_t> free;
		// volume slot -> bricked texture attached to it
		std::unordered_map<std::uint32_t, BrickedTextureHandle> attached;
	};

	std::mutex& brickMutex()
	{
		static std::mutex m;
		return m;
	}

	std::unordered_map<const void*, AppBricks>& brickTables()
	{
		static std::unordered_map<const void*, AppBricks> tables;
		return tables;
	}

	// Caller holds the mutex.
	BrickedState& brickedState(const void* app, BrickedTextureHandle handle, const char* what)
	{
		auto it = brickTables().find(app);
		if (it == brickTables().end() || handle.index >= it->second.textures.size() ||
			!it->second.textures[handle.index].alive ||
			it->second.textures[handle.index].generation != handle.generation)
		{
			throw std::invalid_argument(std::string(what) + " received an invalid or stale bricked texture handle");
		}
		return it->second.textures[handle.index];
	}

	bool atlasOwnedByBricks(const void* app, Texture3DHandle texture)
	{
		std::lock_guard<std::mutex> lock(brickMutex());
		auto it = brickTables().find(app);
		if (it == brickTables().end())
		{
			return false;
		}
		for (const BrickedState& b : it->second.textures)
		{
			if (b.alive && ((b.atlas.index == texture.index && b.atlas.generation == texture.generation) ||
				(b.indirection.index == texture.index && b.indirection.generation == texture.generation)))
			{
				return true;
			}
		}
		return false;
	}
}

namespace detail
{
	void forgetBrickedTextures(const void* app)
	{
		std::lock_guard<std::mutex> lock(brickMutex());
		brickTables().erase(app);
	}
}

Texture3DHandle VkApp::createTexture3D(
	const Texture3DDescription& description,
	const void* sourceData,
	std::size_t byteSize)
{
	validateTexture3DDescription(description);
	if (sourceData == nullptr)
	{
		throw std::invalid_argument("Texture3D upload data cannot be null");
	}
	if (byteSize != texture3DByteSize(description))
	{
		throw std::invalid_argument("Texture3D upload byte size does not match its description");
	}
	return createTexture3DInternal(description, sourceData, byteSize);
}

// `sourceData` may be null: the image is then created uninitialised (contents undefined),
// ready for region updates. Used by bricked atlases, which are far too large to stage.
Texture3DHandle VkApp::createTexture3DInternal(
	const Texture3DDescription& description,
	const void* sourceData,
	std::size_t byteSize)
{
	const std::uint32_t index = freeTextures3D_.empty()
		? static_cast<std::uint32_t>(textures3D_.size())
		: freeTextures3D_.back();
	if (freeTextures3D_.empty())
	{
		textures3D_.emplace_back();
	}
	else
	{
		freeTextures3D_.pop_back();
	}
	Texture3DResource& texture = textures3D_[index];
	texture.description = description;
	detail::Buffer staging;
	if (sourceData != nullptr)
	{
		createBuffer(byteSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
			VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
			staging);
		void* mapped = nullptr;
		checkVk(vkMapMemory(device_, staging.memory, 0, byteSize, 0, &mapped),
			"Failed to map Texture3D staging memory");
		std::memcpy(mapped, sourceData, byteSize);
		vkUnmapMemory(device_, staging.memory);
	}

	const VkFormat format = textureFormat(description.format);
	VkFormatProperties formatProperties{};
	vkGetPhysicalDeviceFormatProperties(physicalDevice_, format, &formatProperties);
	const VkFormatFeatureFlags requiredFeatures =
		VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
		VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
	if ((formatProperties.optimalTilingFeatures & requiredFeatures) != requiredFeatures)
	{
		if (sourceData != nullptr) destroyBuffer(device_, staging);
		freeTextures3D_.push_back(index);
		throw std::runtime_error(
			"Selected Vulkan device cannot linearly sample the requested Texture3D format");
	}
	try
	{
		VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
		imageInfo.imageType = VK_IMAGE_TYPE_3D;
		imageInfo.extent = {description.width, description.height, description.depth};
		imageInfo.mipLevels = 1;
		imageInfo.arrayLayers = 1;
		imageInfo.format = format;
		imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
		imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		imageInfo.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
		imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
		imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
		checkVk(vkCreateImage(device_, &imageInfo, nullptr, &texture.image),
			"Failed to create Texture3D image");
		VkMemoryRequirements requirements{};
		vkGetImageMemoryRequirements(device_, texture.image, &requirements);
		VkMemoryAllocateInfo allocation{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
		allocation.allocationSize = requirements.size;
		allocation.memoryTypeIndex = findMemoryType(
			requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
		checkVk(vkAllocateMemory(device_, &allocation, nullptr, &texture.memory),
			"Failed to allocate Texture3D image memory");
		checkVk(vkBindImageMemory(device_, texture.image, texture.memory, 0),
			"Failed to bind Texture3D image memory");
		transitionImageLayout(texture.image, format, VK_IMAGE_LAYOUT_UNDEFINED,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		if (sourceData != nullptr)
		{
			copyBufferToImage3D(staging.buffer, texture.image,
				description.width, description.height, description.depth);
		}
		transitionImageLayout(texture.image, format, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
		VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
		viewInfo.image = texture.image;
		viewInfo.viewType = VK_IMAGE_VIEW_TYPE_3D;
		viewInfo.format = format;
		viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		viewInfo.subresourceRange.levelCount = 1;
		viewInfo.subresourceRange.layerCount = 1;
		checkVk(vkCreateImageView(device_, &viewInfo, nullptr, &texture.view),
			"Failed to create Texture3D image view");
		VkSamplerCreateInfo samplerInfo{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
		samplerInfo.magFilter = VK_FILTER_LINEAR;
		samplerInfo.minFilter = VK_FILTER_LINEAR;
		samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
		samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
		samplerInfo.maxLod = 0.0f;
		checkVk(vkCreateSampler(device_, &samplerInfo, nullptr, &texture.sampler),
			"Failed to create Texture3D sampler");
	}
	catch (...)
	{
		// Only reset the handle fields, not the whole resource: `generation`
		// must survive a failed creation unchanged, otherwise a later reuse
		// of this slot could collide with a still-outstanding stale handle
		// from a previous (successfully created and destroyed) texture at
		// the same index.
		if (sourceData != nullptr) destroyBuffer(device_, staging);
		vkDestroySampler(device_, texture.sampler, nullptr);
		vkDestroyImageView(device_, texture.view, nullptr);
		vkDestroyImage(device_, texture.image, nullptr);
		vkFreeMemory(device_, texture.memory, nullptr);
		texture.image = VK_NULL_HANDLE;
		texture.memory = VK_NULL_HANDLE;
		texture.view = VK_NULL_HANDLE;
		texture.sampler = VK_NULL_HANDLE;
		texture.alive = false;
		freeTextures3D_.push_back(index);
		throw;
	}
	if (sourceData != nullptr) destroyBuffer(device_, staging);
	texture.alive = true;
	return {index, texture.generation};
}

void VkApp::updateTexture3D(
	Texture3DHandle handle,
	const void* sourceData,
	std::size_t byteSize)
{
	if (handle.index >= textures3D_.size() || !textures3D_[handle.index].alive ||
		textures3D_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("Texture3D handle is invalid or stale");
	}
	Texture3DResource& texture = textures3D_[handle.index];
	if (sourceData == nullptr || byteSize != texture3DByteSize(texture.description))
	{
		throw std::invalid_argument("Texture3D update byte size does not match its description");
	}
	detail::Buffer staging;
	createBuffer(byteSize, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
		staging);
	void* mapped = nullptr;
	checkVk(vkMapMemory(device_, staging.memory, 0, byteSize, 0, &mapped),
		"Failed to map Texture3D update staging memory");
	std::memcpy(mapped, sourceData, byteSize);
	vkUnmapMemory(device_, staging.memory);
	const VkFormat format = textureFormat(texture.description.format);
	transitionImageLayout(texture.image, format, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	copyBufferToImage3D(staging.buffer, texture.image, texture.description.width,
		texture.description.height, texture.description.depth);
	transitionImageLayout(texture.image, format, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	destroyBuffer(device_, staging);
}

void VkApp::destroyTexture3D(Texture3DHandle handle)
{
	if (handle.index >= textures3D_.size() || !textures3D_[handle.index].alive ||
		textures3D_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("Texture3D handle is invalid or stale");
	}
	if (atlasOwnedByBricks(this, handle))
	{
		throw std::logic_error("Texture3D belongs to a bricked texture; use destroyBrickedTexture");
	}
	for (const VolumeResource& volume : volumes_)
	{
		if (volume.alive && volume.description.volumeTexture.index == handle.index &&
			volume.description.volumeTexture.generation == handle.generation)
		{
			throw std::logic_error("Texture3D is still referenced by a volume");
		}
	}
	Texture3DResource& texture = textures3D_[handle.index];
	const std::uint32_t nextGeneration = texture.generation + 1;
	retire([device = device_, sampler = texture.sampler, view = texture.view,
		image = texture.image, memory = texture.memory]()
	{
		vkDestroySampler(device, sampler, nullptr);
		vkDestroyImageView(device, view, nullptr);
		vkDestroyImage(device, image, nullptr);
		vkFreeMemory(device, memory, nullptr);
	});
	texture = Texture3DResource{};
	texture.generation = nextGeneration;
	freeTextures3D_.push_back(handle.index);
}

void VkApp::updateTexture3DRegions(
	Texture3DHandle handle,
	const std::vector<Texture3DRegionUpdate>& regions)
{
	if (handle.index >= textures3D_.size() || !textures3D_[handle.index].alive ||
		textures3D_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("Texture3D handle is invalid or stale");
	}
	if (regions.empty())
	{
		return;
	}
	Texture3DResource& texture = textures3D_[handle.index];
	const std::size_t texel = textureFormatByteSize(texture.description.format);
	std::size_t total = 0;
	for (const Texture3DRegionUpdate& r : regions)
	{
		if (r.data == nullptr || r.extent.x == 0 || r.extent.y == 0 || r.extent.z == 0 ||
			static_cast<std::uint64_t>(r.offset.x) + r.extent.x > texture.description.width ||
			static_cast<std::uint64_t>(r.offset.y) + r.extent.y > texture.description.height ||
			static_cast<std::uint64_t>(r.offset.z) + r.extent.z > texture.description.depth)
		{
			throw std::invalid_argument("Texture3D region lies outside the texture");
		}
		const std::size_t bytes = static_cast<std::size_t>(r.extent.x) * r.extent.y * r.extent.z * texel;
		if (r.byteSize != bytes)
		{
			throw std::invalid_argument("Texture3D region byte size does not match its extent");
		}
		total += bytes;
	}
	detail::Buffer staging;
	createBuffer(total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
		staging);
	std::vector<VkBufferImageCopy> copies;
	copies.reserve(regions.size());
	try
	{
		void* mapped = nullptr;
		checkVk(vkMapMemory(device_, staging.memory, 0, total, 0, &mapped),
			"Failed to map Texture3D region staging memory");
		std::size_t cursor = 0;
		for (const Texture3DRegionUpdate& r : regions)
		{
			std::memcpy(static_cast<char*>(mapped) + cursor, r.data, r.byteSize);
			VkBufferImageCopy copy{};
			copy.bufferOffset = cursor;
			copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
			copy.imageSubresource.layerCount = 1;
			copy.imageOffset = {static_cast<std::int32_t>(r.offset.x),
				static_cast<std::int32_t>(r.offset.y), static_cast<std::int32_t>(r.offset.z)};
			copy.imageExtent = {r.extent.x, r.extent.y, r.extent.z};
			copies.push_back(copy);
			cursor += r.byteSize;
		}
		vkUnmapMemory(device_, staging.memory);
		const VkFormat format = textureFormat(texture.description.format);
		transitionImageLayout(texture.image, format, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
		VkCommandBuffer commandBuffer = beginSingleTimeCommands();
		vkCmdCopyBufferToImage(commandBuffer, staging.buffer, texture.image,
			VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			static_cast<std::uint32_t>(copies.size()), copies.data());
		endSingleTimeCommands(commandBuffer);
		transitionImageLayout(texture.image, format, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	}
	catch (...)
	{
		destroyBuffer(device_, staging);
		throw;
	}
	destroyBuffer(device_, staging);
}

BrickedTextureHandle VkApp::createBrickedTexture(const BrickedTextureDescription& description)
{
	return createBrickedTexture(description, 1u);
}

BrickedTextureHandle VkApp::createBrickedTexture(const BrickedTextureDescription& description, std::uint32_t levels)
{
	validateBrickedTextureDescription(description);
	if (levels < 1 || levels > kMaxBrickLevels)
	{
		throw std::invalid_argument("A bricked texture has 1 to 8 levels");
	}
	const std::uint32_t padded = description.brickSize + 2;
	VkPhysicalDeviceProperties properties{};
	vkGetPhysicalDeviceProperties(physicalDevice_, &properties);
	const glm::uvec3 atlasTexels = description.atlasBricks * padded;
	const std::uint32_t limit = properties.limits.maxImageDimension3D;
	if (atlasTexels.x > limit || atlasTexels.y > limit || atlasTexels.z > limit)
	{
		throw std::invalid_argument("Brick atlas of " + std::to_string(atlasTexels.x) + "x" +
			std::to_string(atlasTexels.y) + "x" + std::to_string(atlasTexels.z) +
			" texels exceeds the device's maxImageDimension3D (" + std::to_string(limit) +
			"); use fewer or smaller bricks");
	}
	const glm::uvec3 grid = brickGridSize(description);
	if (grid.x > limit || grid.y > limit || grid.z > limit)
	{
		throw std::invalid_argument("Brick grid exceeds the device's maxImageDimension3D; use larger bricks");
	}
	Texture3DDescription atlasDescription;
	atlasDescription.width = atlasTexels.x;
	atlasDescription.height = atlasTexels.y;
	atlasDescription.depth = atlasTexels.z;
	atlasDescription.format = description.format;
	const Texture3DHandle atlas = createTexture3DInternal(atlasDescription, nullptr, 0);
	Texture3DHandle indirection;
	try
	{
		Texture3DDescription indexDescription;
		indexDescription.width = grid.x;
		indexDescription.height = grid.y;
		indexDescription.depth = grid.z;
		indexDescription.format = TextureFormat::RGBA8_UNORM;
		const std::vector<std::uint8_t> zeros(texture3DByteSize(indexDescription), 0);
		indirection = createTexture3D(indexDescription, zeros.data(), zeros.size());
	}
	catch (...)
	{
		destroyTexture3D(atlas);
		throw;
	}
	std::lock_guard<std::mutex> lock(brickMutex());
	AppBricks& table = brickTables()[this];
	std::uint32_t index;
	if (table.free.empty())
	{
		index = static_cast<std::uint32_t>(table.textures.size());
		table.textures.emplace_back();
	}
	else
	{
		index = table.free.back();
		table.free.pop_back();
	}
	BrickedState& state = table.textures[index];
	state.description = description;
	state.atlas = atlas;
	state.indirection = indirection;
	state.pool = std::make_unique<BrickPool>(glm::uvec3(grid.x, grid.y, grid.z * levels), description.atlasBricks);
	state.levels = levels;
	state.grid = grid;
	state.index.assign(static_cast<std::size_t>(grid.x) * grid.y * grid.z, {0, 0, 0, 0});
	state.texelBytes = textureFormatByteSize(description.format);
	state.alive = true;
	return {index, state.generation};
}

void VkApp::destroyBrickedTexture(BrickedTextureHandle handle)
{
	Texture3DHandle atlas;
	Texture3DHandle indirection;
	{
		std::lock_guard<std::mutex> lock(brickMutex());
		BrickedState& state = brickedState(this, handle, "destroyBrickedTexture");
		for (const VolumeResource& volume : volumes_)
		{
			if (volume.alive && volume.description.volumeTexture.index == state.atlas.index &&
				volume.description.volumeTexture.generation == state.atlas.generation)
			{
				throw std::logic_error("Bricked texture is still used by a volume");
			}
		}
		for (const auto& [slot, attached] : brickTables()[this].attached)
		{
			if (attached.index == handle.index && attached.generation == handle.generation &&
				slot < volumes_.size() && volumes_[slot].alive)
			{
				throw std::logic_error("Bricked texture is still used by a volume");
			}
		}
		atlas = state.atlas;
		indirection = state.indirection;
		state.alive = false;
		state.pool.reset();
		++state.generation;
		brickTables()[this].free.push_back(handle.index);
	}
	destroyTexture3D(atlas);
	destroyTexture3D(indirection);
}

Texture3DHandle VkApp::brickedAtlas(BrickedTextureHandle handle) const
{
	std::lock_guard<std::mutex> lock(brickMutex());
	return brickedState(this, handle, "brickedAtlas").atlas;
}

std::size_t VkApp::uploadBricks(
	BrickedTextureHandle handle,
	const std::vector<BrickUpload>& bricks,
	bool allowEviction)
{
	return uploadBricks(handle, 0u, bricks, allowEviction);
}

std::size_t VkApp::uploadBricks(
	BrickedTextureHandle handle,
	std::uint32_t level,
	const std::vector<BrickUpload>& bricks,
	bool allowEviction)
{
	// Regions are applied in one copy command, so no two may overlap: when a slot is written
	// twice in one batch (a brick evicted by a later one), the last write replaces the first.
	std::vector<Texture3DRegionUpdate> atlasRegions;
	std::unordered_map<std::uint64_t, std::size_t> atlasAt;   // slot -> position
	std::vector<std::size_t> dirty;
	std::vector<Texture3DRegionUpdate> index;
	Texture3DHandle atlas;
	Texture3DHandle indirection;
	std::size_t placed = 0;
	{
		std::lock_guard<std::mutex> lock(brickMutex());
		BrickedState& state = brickedState(this, handle, "uploadBricks");
		atlas = state.atlas;
		indirection = state.indirection;
		const std::uint32_t padded = state.description.brickSize + 2;
		const std::size_t expected = static_cast<std::size_t>(padded) * padded * padded * state.texelBytes;
		const glm::uvec3 slots = state.pool->atlasBricks();
		// Reject the whole batch before any of it takes a slot.
		for (const BrickUpload& upload : bricks)
		{
			if (upload.data == nullptr || upload.byteSize != expected)
			{
				throw std::invalid_argument("Brick upload must hold (brickSize + 2)^3 samples");
			}
			(void)stackedBrick(state, level, upload.brick);
		}
		for (const BrickUpload& upload : bricks)
		{
			const glm::uvec3 key = stackedBrick(state, level, upload.brick);
			const auto placement = state.pool->acquire(key, allowEviction);
			if (!placement)
			{
				continue;
			}
			++placed;
			if (placement->evicted)
			{
				markCells(state, placement->evictedBrick, dirty);
			}
			markCells(state, key, dirty);
			const Texture3DRegionUpdate region{placement->slot * padded, {padded, padded, padded}, upload.data, upload.byteSize};
			const std::uint64_t slotKey = (static_cast<std::uint64_t>(placement->slot.z) * slots.y +
				placement->slot.y) * slots.x + placement->slot.x;
			auto found = atlasAt.find(slotKey);
			if (found == atlasAt.end())
			{
				atlasAt[slotKey] = atlasRegions.size();
				atlasRegions.push_back(region);
			}
			else
			{
				atlasRegions[found->second] = region;
			}
		}
		index = indexRegions(state, dirty);
	}
	updateTexture3DRegions(atlas, atlasRegions);
	updateTexture3DRegions(indirection, index);
	return placed;
}

void VkApp::evictBricks(BrickedTextureHandle handle, const std::vector<glm::uvec3>& bricks)
{
	evictBricks(handle, 0u, bricks);
}

void VkApp::evictBricks(BrickedTextureHandle handle, std::uint32_t level, const std::vector<glm::uvec3>& bricks)
{
	std::vector<std::size_t> dirty;
	std::vector<Texture3DRegionUpdate> index;
	Texture3DHandle indirection;
	{
		std::lock_guard<std::mutex> lock(brickMutex());
		BrickedState& state = brickedState(this, handle, "evictBricks");
		indirection = state.indirection;
		for (const glm::uvec3& brick : bricks)
		{
			const glm::uvec3 key = stackedBrick(state, level, brick);
			if (state.pool->release(key))
			{
				markCells(state, key, dirty);
			}
		}
		index = indexRegions(state, dirty);
	}
	updateTexture3DRegions(indirection, index);
}

void VkApp::evictAllBricks(BrickedTextureHandle handle)
{
	std::vector<Texture3DRegionUpdate> index;
	Texture3DHandle indirection;
	{
		std::lock_guard<std::mutex> lock(brickMutex());
		BrickedState& state = brickedState(this, handle, "evictAllBricks");
		indirection = state.indirection;
		std::vector<std::size_t> dirty;
		const glm::uvec3 g = state.pool->grid();
		for (std::uint32_t z = 0; z < g.z; ++z)
			for (std::uint32_t y = 0; y < g.y; ++y)
				for (std::uint32_t x = 0; x < g.x; ++x)
					if (state.pool->release({x, y, z})) markCells(state, {x, y, z}, dirty);
		index = indexRegions(state, dirty);
	}
	updateTexture3DRegions(indirection, index);
}

bool VkApp::isBrickResident(BrickedTextureHandle handle, glm::uvec3 brick) const
{
	return isBrickResident(handle, 0u, brick);
}

bool VkApp::isBrickResident(BrickedTextureHandle handle, std::uint32_t level, glm::uvec3 brick) const
{
	std::lock_guard<std::mutex> lock(brickMutex());
	const BrickedState& state = brickedState(this, handle, "isBrickResident");
	return state.pool->resident(stackedBrick(state, level, brick));
}

std::size_t VkApp::residentBrickCount(BrickedTextureHandle handle) const
{
	std::lock_guard<std::mutex> lock(brickMutex());
	return brickedState(this, handle, "residentBrickCount").pool->residentCount();
}

std::size_t VkApp::brickCapacity(BrickedTextureHandle handle) const
{
	std::lock_guard<std::mutex> lock(brickMutex());
	return brickedState(this, handle, "brickCapacity").pool->capacity();
}

glm::uvec3 VkApp::brickGrid(BrickedTextureHandle handle) const
{
	std::lock_guard<std::mutex> lock(brickMutex());
	return brickedState(this, handle, "brickGrid").grid;
}

glm::uvec3 VkApp::brickGrid(BrickedTextureHandle handle, std::uint32_t level) const
{
	std::lock_guard<std::mutex> lock(brickMutex());
	const BrickedState& state = brickedState(this, handle, "brickGrid");
	if (level >= state.levels)
	{
		throw std::invalid_argument("Brick level out of range");
	}
	return levelGrid(state, level);
}

void VkApp::setVolumeBricks(VolumeHandle volumeHandle, BrickedTextureHandle bricks)
{
	if (volumeHandle.index >= volumes_.size() || !volumes_[volumeHandle.index].alive ||
		volumes_[volumeHandle.index].generation != volumeHandle.generation)
	{
		throw std::invalid_argument("setVolumeBricks received an invalid or stale volume handle");
	}
	{
		std::lock_guard<std::mutex> lock(brickMutex());
		AppBricks& table = brickTables()[this];
		if (!bricks.isValid())
		{
			table.attached.erase(volumeHandle.index);
		}
		else
		{
			const BrickedState& state = brickedState(this, bricks, "setVolumeBricks");
			const Texture3DHandle atlas = volumes_[volumeHandle.index].description.volumeTexture;
			if (atlas.index != state.atlas.index || atlas.generation != state.atlas.generation)
			{
				throw std::invalid_argument(
					"setVolumeBricks: the volume's volumeTexture must be the bricked texture's atlas");
			}
			table.attached[volumeHandle.index] = bricks;
		}
	}
	createVolumeDescriptor(volumes_[volumeHandle.index]);
}

TransferFunctionHandle VkApp::createTransferFunction(
	const std::vector<TransferFunctionPoint>& points)
{
	const std::vector<TransferFunctionPoint> normalized =
		normalizeTransferFunctionPoints(points);
	const std::vector<std::uint8_t> pixels =
		sampleTransferFunctionRgba8(normalized);
	const std::uint32_t index = freeTransferFunctions_.empty()
		? static_cast<std::uint32_t>(transferFunctions_.size())
		: freeTransferFunctions_.back();
	if (freeTransferFunctions_.empty())
	{
		transferFunctions_.emplace_back();
	}
	else
	{
		freeTransferFunctions_.pop_back();
	}
	TransferFunctionResource& transfer = transferFunctions_[index];
	transfer.points = normalized;
	// Transfer functions are not periodic. Repeating linear sampling blends the
	// transparent first texel with the opaque final texel at scalar zero, which
	// makes an otherwise empty volume reveal its proxy cube.
	transfer.texture = createTextureFromPixels(
		pixels.data(), 256, 1, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
	if (!transfer.texture)
	{
		freeTransferFunctions_.push_back(index);
		throw std::runtime_error("Failed to create transfer-function lookup texture");
	}
	transfer.alive = true;
	return {index, transfer.generation};
}

TransferFunctionHandle VkApp::createTransferFunction(TransferFunctionPreset preset)
{
	return createTransferFunction(transferFunctionPreset(preset));
}

void VkApp::destroyTransferFunction(TransferFunctionHandle handle)
{
	if (handle.index >= transferFunctions_.size() ||
		!transferFunctions_[handle.index].alive ||
		transferFunctions_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("Transfer-function handle is invalid or stale");
	}
	for (const VolumeResource& volume : volumes_)
	{
		if (volume.alive && volume.description.transferFunction.index == handle.index &&
			volume.description.transferFunction.generation == handle.generation)
		{
			throw std::logic_error("Transfer function is still referenced by a volume");
		}
	}
	TransferFunctionResource& transfer = transferFunctions_[handle.index];
	if (transfer.texture)
	{
		retire([this, texture = transfer.texture]() { destroyTexture(*texture); });
	}
	transfer.texture.reset();
	transfer.points.clear();
	transfer.alive = false;
	++transfer.generation;
	freeTransferFunctions_.push_back(handle.index);
}

VolumeHandle VkApp::createVolume(const VolumeRenderDescription& description)
{
	validateVolumeRenderDescription(description);
	if (description.volumeTexture.index >= textures3D_.size() ||
		!textures3D_[description.volumeTexture.index].alive ||
		textures3D_[description.volumeTexture.index].generation !=
			description.volumeTexture.generation)
	{
		throw std::invalid_argument("Volume references an invalid Texture3D handle");
	}
	if (description.transferFunction.index >= transferFunctions_.size() ||
		!transferFunctions_[description.transferFunction.index].alive ||
		transferFunctions_[description.transferFunction.index].generation !=
			description.transferFunction.generation)
	{
		throw std::invalid_argument("Volume references an invalid transfer function");
	}
	if (description.colorSource == VolumeColorSource::TextureRgba &&
		textures3D_[description.volumeTexture.index].description.format != TextureFormat::RGBA8_UNORM)
	{
		throw std::invalid_argument("VolumeColorSource::TextureRgba requires an RGBA8_UNORM texture");
	}
	const std::uint32_t index = freeVolumes_.empty()
		? static_cast<std::uint32_t>(volumes_.size())
		: freeVolumes_.back();
	if (freeVolumes_.empty())
	{
		volumes_.emplace_back();
	}
	else
	{
		freeVolumes_.pop_back();
	}
	VolumeResource& volume = volumes_[index];
	volume.description = description;
	volume.proxyMesh = createStaticMesh(volumeProxyCube(nullptr));
	try
	{
		createVolumeDescriptor(volume);
	}
	catch (...)
	{
		destroyMesh(volume.proxyMesh);
		freeVolumes_.push_back(index);
		throw;
	}
	volume.alive = true;
	return {index, volume.generation};
}

void VkApp::updateVolume(
	VolumeHandle handle,
	const VolumeRenderDescription& description)
{
	if (handle.index >= volumes_.size() || !volumes_[handle.index].alive ||
		volumes_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("Volume handle is invalid or stale");
	}
	validateVolumeRenderDescription(description);
	if (description.volumeTexture.index >= textures3D_.size() ||
		!textures3D_[description.volumeTexture.index].alive ||
		textures3D_[description.volumeTexture.index].generation != description.volumeTexture.generation ||
		description.transferFunction.index >= transferFunctions_.size() ||
		!transferFunctions_[description.transferFunction.index].alive ||
		transferFunctions_[description.transferFunction.index].generation != description.transferFunction.generation)
	{
		throw std::invalid_argument("Updated volume references a stale texture handle");
	}
	if (description.colorSource == VolumeColorSource::TextureRgba &&
		textures3D_[description.volumeTexture.index].description.format != TextureFormat::RGBA8_UNORM)
	{
		throw std::invalid_argument("VolumeColorSource::TextureRgba requires an RGBA8_UNORM texture");
	}
	VolumeResource& volume = volumes_[handle.index];
	volume.description = description;
	createVolumeDescriptor(volume);
	// A transformed proxy cube depends on the bounds it was built for.
	const std::optional<VolumeTransform> transform = transformFor(this, handle.index);
	if (transform && (transform->boxMinimum != description.volumeMin || transform->boxMaximum != description.volumeMax))
	{
		setVolumeTransform(handle, transform->localToWorld);
	}
}

void VkApp::setVolumeTransform(VolumeHandle handle, const glm::mat4& localToWorld)
{
	if (handle.index >= volumes_.size() || !volumes_[handle.index].alive ||
		volumes_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("setVolumeTransform received an invalid or stale volume handle");
	}
	for (int column = 0; column < 4; ++column)
	{
		for (int row = 0; row < 4; ++row)
		{
			if (!std::isfinite(localToWorld[column][row]))
			{
				throw std::invalid_argument("Volume transform must be finite");
			}
		}
		if (localToWorld[column][3] != (column == 3 ? 1.0f : 0.0f))
		{
			throw std::invalid_argument("Volume transform must be affine");
		}
	}
	if (std::fabs(glm::determinant(glm::mat3(localToWorld))) < 1.0e-6f)
	{
		throw std::invalid_argument("Volume transform must be invertible");
	}
	VolumeResource& volume = volumes_[handle.index];
	const bool identity = localToWorld == glm::mat4(1.0f);
	const VolumeTransform transform{localToWorld, volume.description.volumeMin, volume.description.volumeMax};
	const MeshHandle proxy = createStaticMesh(volumeProxyCube(identity ? nullptr : &transform));
	destroyMesh(volume.proxyMesh);
	volume.proxyMesh = proxy;
	std::lock_guard<std::mutex> lock(volumeTransformMutex());
	if (identity)
	{
		volumeTransforms().erase({this, handle.index});
	}
	else
	{
		volumeTransforms()[{this, handle.index}] = transform;
	}
}

void VkApp::drawVolume(VolumeHandle handle)
{
	// Preserve VOL-1 behavior for the simple overload: volumes follow legacy
	// transparent custom meshes. New code can explicitly request Volume.
	drawVolume(handle, {RenderLayer::Overlay, 0.0f});
}

void VkApp::drawVolume(VolumeHandle handle, const DrawOptions& options)
{
	if (handle.index >= volumes_.size() || !volumes_[handle.index].alive ||
		volumes_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("Volume handle is invalid or stale");
	}
	validateDrawOptions(options);
	VolumeResource& volume = volumes_[handle.index];
	volume.visible = true;
	volume.drawOptions = options;
	volume.submissionIndex = nextDrawSubmissionIndex_++;
	rebuildOrderedDrawResources();
}

void VkApp::hideVolume(VolumeHandle handle)
{
	if (handle.index >= volumes_.size() || !volumes_[handle.index].alive ||
		volumes_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("Volume handle is invalid or stale");
	}
	volumes_[handle.index].visible = false;
	rebuildOrderedDrawResources();
}

void VkApp::destroyVolume(VolumeHandle handle)
{
	if (handle.index >= volumes_.size() || !volumes_[handle.index].alive ||
		volumes_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("Volume handle is invalid or stale");
	}
	VolumeResource& volume = volumes_[handle.index];
	if (volume.descriptor != VK_NULL_HANDLE)
	{
		retire([this, descriptor = volume.descriptor]() mutable
		{
			if (textureDescriptorPool_ != VK_NULL_HANDLE)
			{
				vkFreeDescriptorSets(device_, textureDescriptorPool_, 1, &descriptor);
			}
		});
		volume.descriptor = VK_NULL_HANDLE;
	}
	destroyMesh(volume.proxyMesh);
	forgetStyle(this, handle.index);
	detail::sceneDepthState(this).ignoring.erase(handle.index);
	{
		std::lock_guard<std::mutex> lock(volumeTransformMutex());
		volumeTransforms().erase({this, handle.index});
	}
	{
		std::lock_guard<std::mutex> lock(brickMutex());
		auto it = brickTables().find(this);
		if (it != brickTables().end()) { it->second.attached.erase(handle.index); }
	}
	volume.alive = false;
	volume.visible = false;
	++volume.generation;
	freeVolumes_.push_back(handle.index);
	rebuildOrderedDrawResources();
}

void VkApp::createVolumeDescriptor(VolumeResource& volume)
{
	if (volume.descriptor == VK_NULL_HANDLE)
	{
		VkDescriptorSetAllocateInfo allocation{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
		allocation.descriptorPool = textureDescriptorPool_;
		allocation.descriptorSetCount = 1;
		allocation.pSetLayouts = &volumeSetLayout_;
		checkVk(vkAllocateDescriptorSets(device_, &allocation, &volume.descriptor),
			"Failed to allocate volume descriptor set");
	}
	const Texture3DResource& texture = textures3D_[volume.description.volumeTexture.index];
	const TransferFunctionResource& transfer =
		transferFunctions_[volume.description.transferFunction.index];
	std::array<VkDescriptorImageInfo, 3> imageInfos{};
	imageInfos[0] = {texture.sampler, texture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
	imageInfos[1] = {transfer.texture->sampler, transfer.texture->view,
		VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
	// Binding 2 is the brick index when the volume is bricked; otherwise any texture will do
	// (the shader does not read it), so the volume's own is bound.
	imageInfos[2] = imageInfos[0];
	{
		std::lock_guard<std::mutex> lock(brickMutex());
		auto it = brickTables().find(this);
		if (it != brickTables().end())
		{
			const std::uint32_t slot = static_cast<std::uint32_t>(&volume - volumes_.data());
			auto attached = it->second.attached.find(slot);
			if (attached != it->second.attached.end())
			{
				const BrickedState& state = brickedState(this, attached->second, "createVolumeDescriptor");
				const Texture3DResource& index = textures3D_[state.indirection.index];
				imageInfos[2] = {index.sampler, index.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
			}
		}
	}
	std::array<VkWriteDescriptorSet, 3> writes{};
	for (std::uint32_t index = 0; index < writes.size(); ++index)
	{
		writes[index].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[index].dstSet = volume.descriptor;
		writes[index].dstBinding = index;
		writes[index].descriptorCount = 1;
		writes[index].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
		writes[index].pImageInfo = &imageInfos[index];
	}
	vkUpdateDescriptorSets(device_, static_cast<std::uint32_t>(writes.size()),
		writes.data(), 0, nullptr);
}

void VkApp::copyBufferToImage3D(
	VkBuffer buffer,
	VkImage image,
	std::uint32_t width,
	std::uint32_t height,
	std::uint32_t depth)
{
	VkCommandBuffer commandBuffer = beginSingleTimeCommands();
	VkBufferImageCopy region{};
	region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.imageSubresource.layerCount = 1;
	region.imageExtent = {width, height, depth};
	vkCmdCopyBufferToImage(commandBuffer, buffer, image,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
	endSingleTimeCommands(commandBuffer);
}

VkPipeline VkApp::createMaterialPipeline(
	const MaterialDescription& description,
	VkPipelineLayout layout)
{
	std::string vertexName = "custom_mesh.vert.spv";
	std::string fragmentName = description.shaderProgram.selection == ShaderSelection::VertexColorUnlit
		? "custom_mesh_unlit.frag.spv" : "custom_mesh.frag.spv";
	if (description.shaderProgram.selection == ShaderSelection::Textured)
	{
		vertexName = "textured_mesh.vert.spv";
		fragmentName = "textured_mesh.frag.spv";
	}
	else if (description.shaderProgram.selection == ShaderSelection::TerrainSplat)
	{
		vertexName = "textured_mesh.vert.spv";
		fragmentName = "splat_terrain.frag.spv";
	}
	else if (description.shaderProgram.selection == ShaderSelection::TexturedUnlit)
	{
		vertexName = "textured_mesh.vert.spv";
		fragmentName = "textured_mesh_unlit.frag.spv";
	}
	else if (description.shaderProgram.selection == ShaderSelection::SceneLit)
	{
		vertexName = "scene_lit_mesh.vert.spv";
		fragmentName = "scene_lit_mesh.frag.spv";
	}
	const bool customShaders = description.shaderProgram.selection == ShaderSelection::Custom ||
		description.shaderProgram.selection == ShaderSelection::CustomTextured;
	if (customShaders)
	{
		vertexName = description.shaderProgram.vertexShader.string();
		fragmentName = description.shaderProgram.fragmentShader.string();
	}
	const std::vector<char> vertexCode = readFile(customShaders ? vertexName : findShaderPath(vertexName));
	const std::vector<char> fragmentCode = readFile(customShaders ? fragmentName : findShaderPath(fragmentName));
	auto module = [&](const std::vector<char>& code)
	{
		VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
		info.codeSize = code.size();
		info.pCode = reinterpret_cast<const std::uint32_t*>(code.data());
		VkShaderModule result = VK_NULL_HANDLE;
		checkVk(vkCreateShaderModule(device_, &info, nullptr, &result),
			"Failed to create custom material shader module");
		return result;
	};
	const VkShaderModule vertexModule = module(vertexCode);
	const VkShaderModule fragmentModule = module(fragmentCode);
	std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
	stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vertexModule;
	stages[0].pName = "main";
	stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fragmentModule;
	stages[1].pName = "main";
	// 3.12 velocity: a custom material whose fragment shader has `layout(location = 1) out` writes the velocity target, and one whose vertex
	// shader has `layout(location = 8) in` gets the previous-frame position of each vertex as a second vertex stream (binding 1). The volume
	// pipeline and the built-in shaders take neither.
	const bool velocityOn = sceneVelocityActive();
	const bool writesVelocity = velocityOn && customShaders && spirvHasInterface(fragmentCode, 3, 1);
	const bool previousStream = customShaders && spirvHasInterface(vertexCode, 1, 8); // also without velocity (then it is the current position)
	std::array<VkVertexInputBindingDescription, 2> bindings{{
		{0, sizeof(MeshVertex), VK_VERTEX_INPUT_RATE_VERTEX},
		{1, sizeof(MeshVertex), VK_VERTEX_INPUT_RATE_VERTEX}}}; // the previous vertices keep the mesh layout; only the position is read
	std::array<VkVertexInputAttributeDescription, 5> attributes{{
		{0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(MeshVertex, position)},
		{1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(MeshVertex, normal)},
		{2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(MeshVertex, color)},
		{3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(MeshVertex, uv)},
		{8, 1, VK_FORMAT_R32G32B32_SFLOAT, offsetof(MeshVertex, position)}}};
	VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
	vertexInput.vertexBindingDescriptionCount = previousStream ? 2u : 1u;
	vertexInput.pVertexBindingDescriptions = bindings.data();
	vertexInput.vertexAttributeDescriptionCount = previousStream ? 5u : 4u;
	vertexInput.pVertexAttributeDescriptions = attributes.data();
	VkPipelineInputAssemblyStateCreateInfo inputAssembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
	inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
	viewport.viewportCount = 1;
	viewport.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
	raster.polygonMode = description.polygonMode == PolygonMode::Line
		? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
	raster.cullMode = cullMode(description.cullMode);
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
	depth.depthTestEnable = description.depthTestEnabled;
	depth.depthWriteEnable = description.depthWriteEnabled;
	depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
	VkPipelineColorBlendAttachmentState blend{};
	blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
		VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	blend.blendEnable = description.alphaBlendingEnabled;
	blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
	blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	blend.colorBlendOp = VK_BLEND_OP_ADD;
	blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
	blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
	blend.alphaBlendOp = VK_BLEND_OP_ADD;
	VkPipelineColorBlendStateCreateInfo colorBlend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
	// The second colour output (velocity, no blending): written (R and G) only by materials whose shader has the output.
	const detail::SceneBlend sceneBlendState = detail::sceneBlend(blend, velocityOn,
		writesVelocity ? (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT) : 0u);
	colorBlend.attachmentCount = sceneBlendState.count;
	colorBlend.pAttachments = sceneBlendState.attachments.data();
	std::array<VkDynamicState, 2> dynamicStates{VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
	VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
	dynamic.dynamicStateCount = static_cast<std::uint32_t>(dynamicStates.size());
	dynamic.pDynamicStates = dynamicStates.data();
	VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
	info.stageCount = static_cast<std::uint32_t>(stages.size());
	info.pStages = stages.data();
	info.pVertexInputState = &vertexInput;
	info.pInputAssemblyState = &inputAssembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &multisample;
	info.pDepthStencilState = &depth;
	info.pColorBlendState = &colorBlend;
	info.pDynamicState = &dynamic;
	info.layout = layout;
	info.renderPass = renderPass_;
	VkPipeline pipeline = VK_NULL_HANDLE;
	const VkResult result = vkCreateGraphicsPipelines(
		device_, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
	vkDestroyShaderModule(device_, fragmentModule, nullptr);
	vkDestroyShaderModule(device_, vertexModule, nullptr);
	checkVk(result, "Failed to create custom material graphics pipeline");
	{
		detail::PostState& post = detail::postState(this);
		if (previousStream)
		{
			post.previousStreamPipelines.insert(pipeline);
		}
		else
		{
			post.previousStreamPipelines.erase(pipeline); // a handle the driver reused
		}
	}
	return pipeline;
}

void VkApp::createVolumePipeline()
{
	if (volumePipeline_ != VK_NULL_HANDLE)
	{
		vkDestroyPipeline(device_, volumePipeline_, nullptr);
		volumePipeline_ = VK_NULL_HANDLE;
	}
	if (volumePipelineLayout_ != VK_NULL_HANDLE)
	{
		vkDestroyPipelineLayout(device_, volumePipelineLayout_, nullptr);
		volumePipelineLayout_ = VK_NULL_HANDLE;
	}
	VkPushConstantRange range{};
	range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
	range.size = sizeof(VolumePushConstants);
	// Set 2: the scene depth, for volumes that stop at solid surfaces (VkAppSceneDepth.cpp).
	std::array<VkDescriptorSetLayout, 3> layouts{descriptorSetLayout_, volumeSetLayout_, sceneDepthSetLayout()};
	VkPipelineLayoutCreateInfo layoutInfo{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	layoutInfo.setLayoutCount = static_cast<std::uint32_t>(layouts.size());
	layoutInfo.pSetLayouts = layouts.data();
	layoutInfo.pushConstantRangeCount = 1;
	layoutInfo.pPushConstantRanges = &range;
	checkVk(vkCreatePipelineLayout(device_, &layoutInfo, nullptr, &volumePipelineLayout_),
		"Failed to create volume pipeline layout");
	MaterialDescription description;
	description.alphaBlendingEnabled = true;
	description.depthTestEnabled = true;
	description.depthWriteEnabled = false;
	description.cullMode = CullMode::Back;
	description.shaderProgram.selection = ShaderSelection::Custom;
	description.shaderProgram.vertexShader = findShaderPath("volume_raymarch.vert.spv");
	description.shaderProgram.fragmentShader = findShaderPath("volume_raymarch.frag.spv");
	volumePipeline_ = createMaterialPipeline(description, volumePipelineLayout_);
}

void VkApp::rebuildCustomPipelines()
{
	for (MaterialResource& material : materials_)
	{
		if (!material.alive)
		{
			continue;
		}
		if (material.pipeline != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, material.pipeline, nullptr);
		}
		material.pipeline = createMaterialPipeline(material.description, material.layout);
		if (material.shadowPipeline != VK_NULL_HANDLE)
		{
			vkDestroyPipeline(device_, material.shadowPipeline, nullptr);
			material.shadowPipeline = VK_NULL_HANDLE;
		}
		if (material.shadowLayout != VK_NULL_HANDLE)
		{
			material.shadowPipeline = createMaterialShadowPipeline(material.description, material.shadowLayout);
		}
	}
}

VkPipeline VkApp::createMaterialShadowPipeline(const MaterialDescription& description, VkPipelineLayout shadowLayout)
{
	if (shadowRenderPass_ == VK_NULL_HANDLE)
	{
		return VK_NULL_HANDLE; // built again by rebuildCustomPipelines() once the shadow pass exists
	}
	const std::vector<char> code = readFile(description.shaderProgram.shadowVertexShader.string());
	VkShaderModuleCreateInfo moduleInfo{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
	moduleInfo.codeSize = code.size();
	moduleInfo.pCode = reinterpret_cast<const std::uint32_t*>(code.data());
	VkShaderModule module = VK_NULL_HANDLE;
	checkVk(vkCreateShaderModule(device_, &moduleInfo, nullptr, &module), "Failed to create custom material shadow shader module");
	VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
	stage.stage = VK_SHADER_STAGE_VERTEX_BIT;
	stage.module = module;
	stage.pName = "main";
	const VkVertexInputBindingDescription binding{0, sizeof(MeshVertex), VK_VERTEX_INPUT_RATE_VERTEX};
	const std::array<VkVertexInputAttributeDescription, 4> attributes{{
		{0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(MeshVertex, position)},
		{1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(MeshVertex, normal)},
		{2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(MeshVertex, color)},
		{3, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(MeshVertex, uv)}}};
	VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
	vertexInput.vertexBindingDescriptionCount = 1;
	vertexInput.pVertexBindingDescriptions = &binding;
	vertexInput.vertexAttributeDescriptionCount = static_cast<std::uint32_t>(attributes.size());
	vertexInput.pVertexAttributeDescriptions = attributes.data();
	VkPipelineInputAssemblyStateCreateInfo inputAssembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
	inputAssembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	// The same fixed state as the plain shadow pipelines (createShadowPipeline): map-sized viewport, no culling, a depth bias.
	VkViewport viewport{};
	viewport.width = static_cast<float>(shadowMapSize_);
	viewport.height = static_cast<float>(shadowMapSize_);
	viewport.maxDepth = 1.0f;
	const VkRect2D scissor{{0, 0}, {shadowMapSize_, shadowMapSize_}};
	VkPipelineViewportStateCreateInfo viewportState{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
	viewportState.viewportCount = 1;
	viewportState.pViewports = &viewport;
	viewportState.scissorCount = 1;
	viewportState.pScissors = &scissor;
	VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.depthBiasEnable = VK_TRUE;
	raster.depthBiasConstantFactor = 1.25f;
	raster.depthBiasSlopeFactor = 1.75f;
	raster.lineWidth = 1.0f;
	VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
	depth.depthTestEnable = VK_TRUE;
	depth.depthWriteEnable = VK_TRUE;
	depth.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
	VkPipelineColorBlendStateCreateInfo colorBlend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
	VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
	info.stageCount = 1;
	info.pStages = &stage;
	info.pVertexInputState = &vertexInput;
	info.pInputAssemblyState = &inputAssembly;
	info.pViewportState = &viewportState;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &multisample;
	info.pDepthStencilState = &depth;
	info.pColorBlendState = &colorBlend;
	info.layout = shadowLayout;
	info.renderPass = shadowRenderPass_;
	VkPipeline pipeline = VK_NULL_HANDLE;
	const VkResult result = vkCreateGraphicsPipelines(device_, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
	vkDestroyShaderModule(device_, module, nullptr);
	checkVk(result, "Failed to create custom material shadow pipeline");
	return pipeline;
}

void VkApp::drawCustomMeshRequest(
	VkCommandBuffer commandBuffer,
	std::uint32_t imageIndex,
	const MeshDrawRequest& request)
{
	if (request.mesh.index >= customMeshes_.size() ||
		request.material.index >= materials_.size())
	{
		return;
	}
	const CustomMeshResource& mesh = customMeshes_[request.mesh.index];
	const MaterialResource& material = materials_[request.material.index];
	if (!mesh.alive || !material.alive || mesh.indexCount == 0)
	{
		return;
	}
	vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, material.pipeline);
	vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
		material.layout, 0, 1, &descriptorSets_[imageIndex], 0, nullptr);
	const glm::mat4 model = request.transform.matrix();
	vkCmdPushConstants(commandBuffer, material.layout, VK_SHADER_STAGE_VERTEX_BIT,
		0, sizeof(model), &model);
	if (material.textureSet != VK_NULL_HANDLE)
	{
		vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
			material.layout, 1, 1, &material.textureSet, 0, nullptr);
		const std::array<glm::vec4, 2> parameters {material.description.parameters, material.description.parameters2};
		vkCmdPushConstants(commandBuffer, material.layout, VK_SHADER_STAGE_FRAGMENT_BIT,
			sizeof(glm::mat4), sizeof(parameters), parameters.data());
	}
	const VkDeviceSize offset = 0;
	{
		detail::PostState& post = detail::postState(this);
		if (post.previousStreamPipelines.count(material.pipeline) != 0)
		{
			// The vertices of the previous frame: a dynamic mesh's own copy, a static mesh's current vertices (it did not move).
			VkBuffer previous = mesh.vertexBuffer.buffer;
			auto found = post.previousMeshes.find(request.mesh.index);
			if (sceneVelocityActive() && mesh.dynamic && found != post.previousMeshes.end() && found->second.buffer.buffer != VK_NULL_HANDLE)
			{
				previous = found->second.buffer.buffer;
			}
			const std::array<VkBuffer, 2> buffers{mesh.vertexBuffer.buffer, previous};
			const std::array<VkDeviceSize, 2> offsets{0, 0};
			vkCmdBindVertexBuffers(commandBuffer, 0, 2, buffers.data(), offsets.data());
		}
		else
		{
			vkCmdBindVertexBuffers(commandBuffer, 0, 1, &mesh.vertexBuffer.buffer, &offset);
		}
	}
	vkCmdBindIndexBuffer(commandBuffer, mesh.indexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
	vkCmdDrawIndexed(commandBuffer, mesh.indexCount, 1, 0, 0, 0);
}

void VkApp::drawVolumeResource(
	VkCommandBuffer commandBuffer,
	std::uint32_t imageIndex,
	const VolumeResource& volume)
{
	if (volumePipeline_ == VK_NULL_HANDLE || !volume.alive || !volume.visible ||
		volume.proxyMesh.index >= customMeshes_.size())
	{
		return;
	}
		const CustomMeshResource& mesh = customMeshes_[volume.proxyMesh.index];
		const VolumeRenderDescription& description = volume.description;
		VolumePushConstants push;
		push.cameraWorld = glm::vec4(camera_.position, 1.0f);
		push.volumeMinimum = glm::vec4(description.volumeMin, 0.0f);
		push.volumeMaximum = glm::vec4(description.volumeMax, 0.0f);
		const glm::vec3 planeNormal = description.clipping.clipPlaneEnabled
			? glm::normalize(description.clipping.clipPlaneNormal) : glm::vec3(0.0f);
		push.clipPlane = glm::vec4(planeNormal, description.clipping.clipPlaneOffset);
		const std::optional<VolumeTransform> transform =
			transformFor(this, static_cast<std::uint32_t>(&volume - volumes_.data()));
		if (transform)
		{
			// The ray march stays in the volume's own space: bring the camera and the
			// (world-space) clip plane into it.
			push.cameraWorld = glm::inverse(transform->localToWorld) * push.cameraWorld;
			if (description.clipping.clipPlaneEnabled)
			{
				const glm::vec3 normal = glm::transpose(glm::mat3(transform->localToWorld)) * planeNormal;
				const float offset = description.clipping.clipPlaneOffset -
					glm::dot(planeNormal, glm::vec3(transform->localToWorld[3]));
				push.clipPlane = glm::vec4(normal, offset);
			}
		}
		push.clipBoxMinimum = glm::vec4(description.clipping.clipBoxMinimum, 0.0f);
		push.clipBoxMaximum = glm::vec4(description.clipping.clipBoxMaximum, 0.0f);
		push.settings = glm::vec4(description.densityScale, description.opacityScale,
			static_cast<float>(description.raymarchSteps), description.referenceStepLength);
		const int flags = (description.enableJitter ? 1 : 0) |
			(description.enableEarlyTermination ? 2 : 0) |
			(description.clipping.clipPlaneEnabled ? 4 : 0) |
			(description.clipping.clipBoxEnabled ? 8 : 0) |
			(description.opacityModel == VolumeOpacityModel::ExponentialExtinction ? 16 : 0) |
			(description.normalizeOpacityByStepLength ? 32 : 0) |
			(description.colorSource == VolumeColorSource::TextureRgba ? 64 : 0);
		const std::uint32_t slot = static_cast<std::uint32_t>(&volume - volumes_.data());
		const VolumeStyleDescription style = styleFor(this, slot);
		push.volumeMinimum.w = std::clamp(style.isoValue, 0.0f, 1.0f);
		push.volumeMaximum.w = std::clamp(style.shadingStrength, 0.0f, 1.0f);
		// Bit 8: stop at the scene depth copied this frame.
		const bool stops = detail::sceneDepthState(this).copied && volumeStopsAtSceneDepth(volume);
		push.flags = glm::ivec4(flags | (style.shading ? 128 : 0) | (stops ? 256 : 0), static_cast<int>(style.style), 0, 0);
		{
			// Bricked volumes: flags.z = brick size, and the volume's voxel counts ride in the
			// otherwise unused w components of cameraWorld and the clip-box limits.
			std::lock_guard<std::mutex> lock(brickMutex());
			auto it = brickTables().find(this);
			if (it != brickTables().end())
			{
				auto attached = it->second.attached.find(slot);
				if (attached != it->second.attached.end())
				{
					const BrickedState& state = brickedState(this, attached->second, "drawVolume");
					push.flags.z = static_cast<int>(state.description.brickSize);
					push.cameraWorld.w = static_cast<float>(state.description.voxels.x);
					push.clipBoxMinimum.w = static_cast<float>(state.description.voxels.y);
					push.clipBoxMaximum.w = static_cast<float>(state.description.voxels.z);
				}
			}
		}
		vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, volumePipeline_);
		vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
			volumePipelineLayout_, 0, 1, &descriptorSets_[imageIndex], 0, nullptr);
		vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
			volumePipelineLayout_, 1, 1, &volume.descriptor, 0, nullptr);
		const VkDescriptorSet sceneDepth = sceneDepthDescriptor();
		vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
			volumePipelineLayout_, 2, 1, &sceneDepth, 0, nullptr);
		vkCmdPushConstants(commandBuffer, volumePipelineLayout_,
			VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
			0, sizeof(push), &push);
		const VkDeviceSize offset = 0;
		vkCmdBindVertexBuffers(commandBuffer, 0, 1, &mesh.vertexBuffer.buffer, &offset);
		vkCmdBindIndexBuffer(commandBuffer, mesh.indexBuffer.buffer, 0, VK_INDEX_TYPE_UINT32);
		vkCmdDrawIndexed(commandBuffer, mesh.indexCount, 1, 0, 0, 0);
	}

void VkApp::rebuildOrderedDrawResources()
{
	struct Candidate
	{
		OrderedDrawResource resource;
		DrawOrderEntry order;
	};
	std::vector<Candidate> candidates;
	candidates.reserve(meshDrawRequests_.size() + volumes_.size());
	for (std::size_t index = 0; index < meshDrawRequests_.size(); ++index)
	{
		const MeshDrawRequest& request = meshDrawRequests_[index];
		candidates.push_back({{OrderedDrawKind::Mesh, index},
			{request.drawOptions.layer, request.drawOptions.sortKey,
				request.submissionIndex}});
	}
	for (std::size_t index = 0; index < volumes_.size(); ++index)
	{
		const VolumeResource& volume = volumes_[index];
		if (volume.alive && volume.visible)
		{
			candidates.push_back({{OrderedDrawKind::Volume, index},
				{volume.drawOptions.layer, volume.drawOptions.sortKey,
					volume.submissionIndex}});
		}
	}
	std::stable_sort(candidates.begin(), candidates.end(),
		[](const Candidate& left, const Candidate& right)
		{
			if (left.order.layer != right.order.layer)
			{
				return renderLayerOrdinal(left.order.layer) <
					renderLayerOrdinal(right.order.layer);
			}
			if (left.order.sortKey != right.order.sortKey)
			{
				return left.order.sortKey < right.order.sortKey;
			}
			return left.order.submissionIndex < right.order.submissionIndex;
		});
	orderedDrawResources_.clear();
	orderedDrawResources_.reserve(candidates.size());
	for (const Candidate& candidate : candidates)
	{
		orderedDrawResources_.push_back(candidate.resource);
	}
}

void VkApp::drawOrderedCustomResources(
	VkCommandBuffer commandBuffer,
	std::uint32_t imageIndex,
	bool onlyOverlayAndAbove)
{
	std::uint32_t const overlayOrdinal = renderLayerOrdinal(RenderLayer::Overlay);
	for (const OrderedDrawResource& resource : orderedDrawResources_)
	{
		if (resource.kind == OrderedDrawKind::Mesh &&
			resource.index < meshDrawRequests_.size())
		{
			bool const isOverlayAndAbove = renderLayerOrdinal(
				meshDrawRequests_[resource.index].drawOptions.layer) >= overlayOrdinal;
			if (isOverlayAndAbove != onlyOverlayAndAbove)
			{
				continue;
			}
			drawCustomMeshRequest(
				commandBuffer, imageIndex, meshDrawRequests_[resource.index]);
		}
		else if (resource.kind == OrderedDrawKind::Volume &&
			resource.index < volumes_.size())
		{
			bool const isOverlayAndAbove = renderLayerOrdinal(
				volumes_[resource.index].drawOptions.layer) >= overlayOrdinal;
			if (isOverlayAndAbove != onlyOverlayAndAbove)
			{
				continue;
			}
			if (!onlyOverlayAndAbove && volumeStopsAtSceneDepth(volumes_[resource.index]))
			{
				splitForSceneDepth(commandBuffer, imageIndex);
			}
			drawVolumeResource(commandBuffer, imageIndex, volumes_[resource.index]);
		}
	}
}

void VkApp::destroyCustomResources()
{
	{
		detail::PostState& post = detail::postState(this);
		for (auto& entry : post.previousMeshes)
		{
			destroyBuffer(device_, entry.second.buffer);
		}
		post.previousMeshes.clear();
		post.previousStreamPipelines.clear();
	}
	screenTexts_.clear();
	freeScreenTexts_.clear();
	screenTextMaterial_ = {};
	for (VolumeResource& volume : volumes_)
	{
		if (volume.descriptor != VK_NULL_HANDLE && textureDescriptorPool_ != VK_NULL_HANDLE)
		{
			vkFreeDescriptorSets(device_, textureDescriptorPool_, 1, &volume.descriptor);
		}
		volume.descriptor = VK_NULL_HANDLE;
	}
	volumes_.clear();
	freeVolumes_.clear();
	for (TransferFunctionResource& transfer : transferFunctions_)
	{
		if (transfer.texture)
		{
			destroyTexture(*transfer.texture);
		}
	}
	transferFunctions_.clear();
	freeTransferFunctions_.clear();
	for (Texture3DResource& texture : textures3D_)
	{
		if (texture.sampler != VK_NULL_HANDLE) vkDestroySampler(device_, texture.sampler, nullptr);
		if (texture.view != VK_NULL_HANDLE) vkDestroyImageView(device_, texture.view, nullptr);
		if (texture.image != VK_NULL_HANDLE) vkDestroyImage(device_, texture.image, nullptr);
		if (texture.memory != VK_NULL_HANDLE) vkFreeMemory(device_, texture.memory, nullptr);
	}
	textures3D_.clear();
	freeTextures3D_.clear();
	for (CustomMeshResource& mesh : customMeshes_)
	{
		destroyBuffer(device_, mesh.vertexBuffer);
		destroyBuffer(device_, mesh.indexBuffer);
	}
	customMeshes_.clear();
	freeCustomMeshes_.clear();
	meshDrawRequests_.clear();
	orderedDrawResources_.clear();
	for (MaterialResource& material : materials_)
	{
		if (material.pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device_, material.pipeline, nullptr);
		if (material.layout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device_, material.layout, nullptr);
		if (material.shadowPipeline != VK_NULL_HANDLE) vkDestroyPipeline(device_, material.shadowPipeline, nullptr);
		if (material.shadowLayout != VK_NULL_HANDLE) vkDestroyPipelineLayout(device_, material.shadowLayout, nullptr);
	}
	materials_.clear();
	freeMaterials_.clear();
	destroyTexture2DResources();
	destroyComputeResources();
}

}

namespace lightGraphics
{

void VkApp::updateTransferFunction(
	TransferFunctionHandle handle,
	const std::vector<TransferFunctionPoint>& points)
{
	if (handle.index >= transferFunctions_.size() ||
		!transferFunctions_[handle.index].alive ||
		transferFunctions_[handle.index].generation != handle.generation)
	{
		throw std::invalid_argument("Transfer-function handle is invalid or stale");
	}
	TransferFunctionResource& transfer = transferFunctions_[handle.index];
	if (!transfer.texture)
	{
		throw std::logic_error("Transfer function has no lookup texture");
	}
	const std::vector<TransferFunctionPoint> normalized =
		normalizeTransferFunctionPoints(points);
	const std::vector<std::uint8_t> pixels =
		sampleTransferFunctionRgba8(normalized);
	detail::Texture& texture = *transfer.texture;

	detail::Buffer staging;
	createBuffer(pixels.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
		VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
		staging);
	void* mapped = nullptr;
	checkVk(vkMapMemory(device_, staging.memory, 0, pixels.size(), 0, &mapped),
		"Failed to map transfer-function staging memory");
	std::memcpy(mapped, pixels.data(), pixels.size());
	vkUnmapMemory(device_, staging.memory);
	// The SHADER_READ -> TRANSFER_DST barrier waits for fragment-shader reads from
	// frames submitted earlier on this queue, so no device-idle wait is needed.
	transitionImageLayout(texture.image, VK_FORMAT_R8G8B8A8_SRGB,
		VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	copyBufferToImage(staging.buffer, texture.image,
		static_cast<uint32_t>(pixels.size() / 4), 1);
	transitionImageLayout(texture.image, VK_FORMAT_R8G8B8A8_SRGB,
		VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	destroyBuffer(device_, staging);
	transfer.points = normalized;
}

}
