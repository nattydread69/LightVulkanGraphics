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

#include "SceneGraph.h"

#include <glm/glm.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <filesystem>
#include <string>
#include <vector>

// Defined from 3.3: bricked (sparse) volumes, BrickPool, updateTexture3DRegions.
#define LVG_HAS_BRICKED_VOLUMES 1
// Defined from 3.4: 2D textures, textured and splat-map mesh materials (MaterialDescription::textures), and the
// general compute API (GpuBuffer, ComputeKernel, VkApp::runCompute).
#define LVG_HAS_MATERIAL_TEXTURES 1
#define LVG_HAS_COMPUTE 1
// Defined from 3.5: ShaderSelection::TexturedUnlit and Texture2DDescription::filter.
#define LVG_HAS_TEXTURED_UNLIT 1
#define LVG_HAS_TEXTURE_FILTER 1
// Defined from 3.6: ShaderSelection::CustomTextured and the floating-point Texture2DFormat values.
#define LVG_HAS_CUSTOM_TEXTURED 1
#define LVG_HAS_FLOAT_TEXTURE2D 1
#define LVG_HAS_SWAPCHAIN_SRGB_QUERY 1
#define LVG_HAS_CAMERA_PROJECTION_SHIFT 1
// Defined from 3.6: buildTexture2DMipChain and the createTexture2D / updateTexture2D overloads taking a Texture2DMipChain.
#define LVG_HAS_TEXTURE2D_MIP_CHAIN 1
// Defined from 3.7: DrawOptions::castsShadow (drawMesh meshes in the shadow pass) and, for CustomTextured shaders, the lighting uniform and shadow maps
// at descriptor set 0, bindings 1 and 2 (the layout of flexible_shape.frag), which every mesh material already had.
#define LVG_HAS_MESH_SHADOW_CASTERS 1
// VkApp::setVolumeTransform.
#define LVG_HAS_VOLUME_TRANSFORM 1
// Bricked textures with several levels of detail (createBrickedTexture(description, levels)).
#define LVG_HAS_BRICK_LEVELS 1
// VkApp::setVolumeDepthOcclusion: volumes stop at solid surfaces (on by default).
#define LVG_HAS_VOLUME_DEPTH_OCCLUSION 1
// VkApp::setObjectCastsShadow: leave a shape object out of the shadow maps.
#define LVG_HAS_OBJECT_SHADOW_FLAG 1
// ShaderSelection::SceneLit: mesh materials lit and shadowed by the scene's lights.
#define LVG_HAS_SCENE_LIT 1

namespace lightGraphics
{

template <typename Tag>
struct ResourceHandle
{
	std::uint32_t index = UINT32_MAX;
	std::uint32_t generation = 0;

	[[nodiscard]] bool isValid() const noexcept
	{
		return index != UINT32_MAX && generation != 0;
	}
};

struct MeshTag;
struct MaterialTag;
struct ScreenTextTag;
struct Texture3DTag;
struct TransferFunctionTag;
struct VolumeTag;
struct BrickedTextureTag;
struct Texture2DTag;
struct GpuBufferTag;
struct ComputeKernelTag;

using MeshHandle = ResourceHandle<MeshTag>;
using MaterialHandle = ResourceHandle<MaterialTag>;
using ScreenTextHandle = ResourceHandle<ScreenTextTag>;
using Texture3DHandle = ResourceHandle<Texture3DTag>;
using TransferFunctionHandle = ResourceHandle<TransferFunctionTag>;
using VolumeHandle = ResourceHandle<VolumeTag>;
using BrickedTextureHandle = ResourceHandle<BrickedTextureTag>;
using Texture2DHandle = ResourceHandle<Texture2DTag>;
using GpuBufferHandle = ResourceHandle<GpuBufferTag>;
using ComputeKernelHandle = ResourceHandle<ComputeKernelTag>;

struct MeshVertex
{
	glm::vec3 position{0.0f};
	glm::vec3 normal{0.0f, 1.0f, 0.0f};
	glm::vec4 color{1.0f};
	glm::vec2 uv{0.0f};
};

struct MeshData
{
	std::vector<MeshVertex> vertices;
	std::vector<std::uint32_t> indices;
};

struct ScreenTextDescription
{
	std::string text;
	glm::vec2 positionPixels{16.0f, 16.0f};
	float scale = 1.0f;
	glm::vec4 color{1.0f};
	std::size_t maximumCharacters = 256;
	bool visible = true;
	float sortKey = 1000.0f;
	// A dark copy of the glyphs is drawn offset behind the real text so it
	// stays legible over bright/busy backgrounds, without needing a
	// texture-atlas font. Capacity is always reserved for this second pass
	// (see EASY_FONT_TEXT_PASSES in ScreenText.cpp) so toggling it on later
	// never requires recreating the mesh.
	bool shadowEnabled = true;
	glm::vec4 shadowColor{0.0f, 0.0f, 0.0f, 0.75f};
	glm::vec2 shadowOffsetPixels{1.5f, 1.5f};
	// An optional solid rectangle drawn behind the glyphs (e.g. so a status
	// panel stays readable over busy 3D content). Sized to the text's own
	// pixel bounding box plus backgroundPaddingPixels on every side.
	// Capacity for it is always reserved (see ScreenText.cpp) so toggling it
	// on later never requires recreating the mesh.
	bool backgroundEnabled = false;
	glm::vec4 backgroundColor{0.0f, 0.0f, 0.0f, 0.6f};
	float backgroundPaddingPixels = 6.0f;

	// ---- font-atlas rendering ----
	// When the GUI is available (built with LVG_WITH_UI and initialised) the text is drawn
	// from the GUI's real TrueType atlas -- anti-aliased, kerned, full Latin/Greek/punctuation
	// and anything the GUI's fallback faces cover -- instead of the blocky stb_easy_font
	// strokes. It is drawn by the UI renderer in the same pass, just under the GUI panels,
	// so `sortKey` orders it against other screen texts but NOT against scene overlay
	// meshes. Read at creation: changing it in updateScreenText() has no effect. Set false
	// to force the legacy stroke font (ASCII only; also the automatic fallback when no GUI
	// exists).
	bool useFontAtlas = true;
	// Atlas rendering only: use the GUI's monospace / bold face (when it has one).
	bool monospace = false;
	bool bold = false;
	// Atlas rendering only: glyph height in framebuffer pixels before `scale`. 0 = the GUI
	// font size scaled by the display content scale, i.e. exactly the size the atlas was
	// baked at (crispest).
	float fontPixelSize = 0.0f;
};

enum class CullMode
{
	None,
	Front,
	Back
};

enum class PolygonMode
{
	Fill,
	Line
};

enum class ShaderSelection
{
	VertexColorLit,
	VertexColorUnlit,
	VolumeRaymarch,
	Custom,
	// 3.4: the mesh colour (and lighting) of VertexColorLit multiplied by `MaterialDescription::textures[0]` sampled at
	// (uv * parameters.xy). Needs textures[0].
	Textured,
	// 3.4: terrain splat-map for up to 8 layers. textures[0] and textures[1] = weights of layers 0-3 and 4-7 (RGBA, one layer per
	// channel) sampled at the mesh uv (0..1 across the terrain); textures[2..9] = the layer colours, each tiled with a world-space
	// period in metres (parameters.xyzw for layers 0-3, parameters2.xyzw for layers 4-7; sampled at world xz). Unused layers
	// (no texture) have weight 0 in a correct weight map. The result is multiplied by the vertex colour and lit like VertexColorLit.
	TerrainSplat,
	// 3.5: like Textured but with no lighting: `MaterialDescription::textures[0]` (sampled at uv * parameters.xy) multiplied by the
	// vertex colour and written as is, alpha included (enable `alphaBlendingEnabled` for soft edges). For sprites and other artwork
	// that must keep its own colours. Needs textures[0].
	TexturedUnlit,
	// 3.6: your own SPIR-V (ShaderProgramDescription::vertexShader / fragmentShader, as for Custom) with the 3.4 texture set:
	// `MaterialDescription::textures[i]` is `layout(set = 1, binding = i) uniform sampler2D` (unset slots read a white texel) and
	// `parameters` / `parameters2` arrive as the fragment push constants after the model matrix, exactly as for Textured. Descriptor
	// set 0 is the camera uniform and the vertex push constant is the model matrix, as for every mesh material. All textures are
	// optional. Use it for physically based or other multi-texture shading that the built-in shaders do not cover.
	// 3.7: the fragment stage may also declare the scene lighting and the shadow maps, which every mesh material's pipeline layout contains:
	//   layout(set = 0, binding = 1) uniform Lighting { vec4 ambientAndCount; ShaderLight lights[16]; mat4 shadowMatrices[16]; } lighting;
	//   layout(set = 0, binding = 2) uniform sampler2DArrayShadow shadowMaps;
	// with ShaderLight and the shadow lookup (shadowInfo.x = layer or < 0, .y = depth bias, .z = normal bias, .w = strength) exactly as in
	// shaders/flexible_shape.frag. A mesh casts shadows only when drawn with DrawOptions::castsShadow.
	CustomTextured,
	// 3.14: VertexColorLit for a mesh that belongs in the lit scene: lit by the lights of addLight() and ambient light, and receiving their
	// shadows, exactly as shape objects are (shaders/flexible_shape.frag), instead of by the fixed light of VertexColorLit and Textured. The
	// vertex colour is multiplied by `MaterialDescription::textures[0]` sampled at (uv * parameters.xy), white when unset. parameters2.x is
	// the roughness in [0, 1]; the default 1 has no highlight. As for every mesh material it casts shadows only when drawn with
	// DrawOptions::castsShadow. The alpha of the vertex colour times that of the texture is the opacity.
	SceneLit
};

struct ShaderProgramDescription
{
	ShaderSelection selection = ShaderSelection::VertexColorLit;
	std::filesystem::path vertexShader;
	std::filesystem::path fragmentShader;
	// 3.13, CustomTextured only: SPIR-V of a vertex shader for the shadow pass. A mesh drawn with this material and DrawOptions::castsShadow is
	// drawn into the shadow maps with it instead of the plain position-only shader, so shadows can follow what the vertex shader does to the
	// mesh (displacement from a height map, wind, a pose). Empty = the plain shader, as before. Its interface: vertex inputs location 0..3 =
	// MeshVertex (position, normal, colour, uv) in binding 0; push constants (vertex stage) = mat4 lightViewProj at offset 0 then mat4 model at
	// offset 64; descriptor set 1 = the material's textures exactly as for the material's own vertex shader (set 0, the camera, is not bound:
	// do not declare it); write gl_Position = lightViewProj * (the same world position the main vertex shader rasterises). There is no
	// fragment shader (depth only), no previous-position stream, and no culling (both faces are drawn).
	std::filesystem::path shadowVertexShader;
};

struct MaterialDescription
{
	bool alphaBlendingEnabled = false;
	bool depthTestEnabled = true;
	bool depthWriteEnabled = true;
	CullMode cullMode = CullMode::Back;
	PolygonMode polygonMode = PolygonMode::Fill;
	ShaderProgramDescription shaderProgram;
	// 3.4: textures for the Textured, TexturedUnlit and TerrainSplat shaders (slot i is binding i of descriptor set 1). Unused slots are
	// left default; the material samples a white texel there. The textures must outlive the material.
	std::array<Texture2DHandle, 16> textures {};
	// 3.4: per-material constants for those shaders (see ShaderSelection::Textured / TerrainSplat).
	glm::vec4 parameters {1.0f, 1.0f, 1.0f, 1.0f};
	glm::vec4 parameters2 {1.0f, 1.0f, 1.0f, 1.0f};
};

// ---- 2D textures (3.4) ----
enum class Texture2DFormat
{
	// 8-bit RGBA, sRGB-encoded: sampled values are linearised by the hardware (colour maps).
	RGBA8_SRGB,
	// 8-bit RGBA, linear (weights, masks, data).
	RGBA8_UNORM,
	// 3.6: 16-bit floating-point RGBA (8 bytes per texel; HDR images, lookup tables). Linearly filterable. No mip chain is built:
	// `generateMipmaps` is ignored. `rgba8` arguments then carry width * height * 8 bytes of IEEE half floats.
	RGBA16_SFLOAT,
	// 3.6: 32-bit floating-point RGBA (16 bytes per texel; exact numeric data such as a parameter table read with texelFetch).
	// Not guaranteed to be linearly filterable, so create it with Texture2DFilter::Nearest. No mip chain; `generateMipmaps` is
	// ignored. Data is width * height * 16 bytes of IEEE floats.
	RGBA32_SFLOAT
};

// How a texture is sampled when magnified or minified. Nearest keeps hard texel edges (pixel art); Linear blends.
enum class Texture2DFilter
{
	Linear,
	Nearest
};

struct Texture2DDescription
{
	std::uint32_t width = 0;
	std::uint32_t height = 0;
	Texture2DFormat format = Texture2DFormat::RGBA8_SRGB;
	// Repeat addressing (tiled surfaces); otherwise clamp to edge.
	bool repeat = true;
	// Builds a full mip chain on the CPU (box filter) at creation and on every update.
	bool generateMipmaps = true;
	// 3.5: sampling filter. Nearest also selects nearest mip selection; pair it with generateMipmaps = false for crisp pixel art.
	Texture2DFilter filter = Texture2DFilter::Linear;
};

// 3.6: a ready-made mip chain, so a large texture's (CPU) mip generation can run on a worker thread instead of inside
// createTexture2D / updateTexture2D on the thread that owns the VkApp. levels[0] is the base image (width * height texels), each
// following level is half the size in each dimension (rounded down, at least 1), down to 1x1. Texels are packed like the
// single-image calls (4 bytes for the 8-bit formats). Floating-point formats and generateMipmaps = false have exactly one level.
struct Texture2DMipChain
{
	std::vector<std::vector<std::uint8_t>> levels;
};

// 3.6: the number of levels a texture with this description has (1 for float formats or generateMipmaps = false).
std::uint32_t texture2DMipLevelCount(const Texture2DDescription& description);

// 3.6: builds the chain createTexture2D would build from `rgba8` itself (same box filter, sRGB averaged in linear light). Pure CPU
// work with no Vulkan or VkApp state: safe to call from any thread. Throws std::invalid_argument for a bad size or byteSize.
Texture2DMipChain buildTexture2DMipChain(const Texture2DDescription& description, const void* rgba8, std::size_t byteSize);

// ---- compute (3.4) ----
struct ComputeKernelDescription
{
	// SPIR-V compute shader (GLSL: #version 450, local_size set by the shader).
	std::filesystem::path spirv;
	// Storage buffers bound in order at set 0, bindings 0..storageBufferCount-1.
	std::uint32_t storageBufferCount = 0;
	// Size of the push-constant block (0 = none, at most 128).
	std::uint32_t pushConstantBytes = 0;
};

class ComputeRecorder
{
public:
	virtual ~ComputeRecorder() = default;
	// Records one dispatch of `kernel` over `buffers` (one per declared storage buffer). Consecutive dispatches are
	// separated by a full memory barrier, so each sees the previous one's writes.
	virtual void dispatch(ComputeKernelHandle kernel, std::vector<GpuBufferHandle> const& buffers, void const* pushConstants,
		std::size_t pushConstantBytes, std::uint32_t groupsX, std::uint32_t groupsY = 1, std::uint32_t groupsZ = 1) = 0;
	// Copies bytes between two GPU buffers inside the recording.
	virtual void copy(GpuBufferHandle source, GpuBufferHandle destination, std::size_t bytes) = 0;
};

enum class TextureFormat
{
	R8_UNORM,
	R16_UNORM,
	R16_SFLOAT,
	R32_SFLOAT,
	RGBA8_UNORM
};

struct Texture3DDescription
{
	std::uint32_t width = 0;
	std::uint32_t height = 0;
	std::uint32_t depth = 0;
	TextureFormat format = TextureFormat::R32_SFLOAT;
	bool generateMipmaps = false;
};

struct TransferFunctionPoint
{
	float scalar = 0.0f;
	glm::vec4 color{0.0f};
};

enum class TransferFunctionPreset
{
	DensityDeficitCyan,
	CrossOverlapOrange,
	InvalidEndpointRed,
	SoftNeutralFog
};

struct ClippingDescription
{
	bool clipPlaneEnabled = false;
	glm::vec3 clipPlaneNormal{0.0f, 0.0f, 1.0f};
	float clipPlaneOffset = 0.0f;
	bool clipBoxEnabled = false;
	glm::vec3 clipBoxMinimum{0.0f};
	glm::vec3 clipBoxMaximum{1.0f};
};

enum class VolumeOpacityModel
{
	LinearAlpha,
	ExponentialExtinction
};

// Where a volume's colour comes from. Opacity always comes from the transfer
// function's alpha.
//  - TransferFunction: the texture's red channel is the scalar, and the transfer
//    function maps it to both colour and alpha.
//  - TextureRgba: the texture must be RGBA8_UNORM. Its RGB is the colour, and its
//    alpha is the scalar the transfer function maps to opacity (the transfer
//    function's own colour is ignored). This lets colour show one quantity and
//    opacity another, e.g. colour by speed and opacity by density.
enum class VolumeColorSource
{
	TransferFunction,
	TextureRgba
};

// How a volume is turned into an image (lightVulkanGraphics 3.2; set with
// VkApp::setVolumeStyle -- VolumeRenderDescription is unchanged for ABI stability).
//  - Composite: front-to-back emission/absorption through the transfer function.
//  - MaximumIntensity / MinimumIntensity: the largest / smallest scalar along each ray
//    (MIP / MinIP), coloured by the transfer function, whose opacity (times
//    opacityScale x 4) sets how strongly it shows.
//  - Isosurface: the first point where the scalar reaches isoValue, lit by the
//    gradient; opaque.
//  - Average: the mean scalar along each ray (a simulated radiograph).
enum class VolumeRenderStyle
{
	Composite,
	MaximumIntensity,
	MinimumIntensity,
	Isosurface,
	Average
};

struct VolumeStyleDescription
{
	VolumeRenderStyle style = VolumeRenderStyle::Composite;
	// Gradient (headlight) shading in Composite; Isosurface is always shaded.
	bool shading = false;
	// 0 = flat .. 1 = fully lit.
	float shadingStrength = 0.75f;
	// Normalised scalar (0..1 after densityScale) for Isosurface.
	float isoValue = 0.5f;
};

[[nodiscard]] const char* volumeRenderStyleName(VolumeRenderStyle style);

enum class RenderLayer
{
	Opaque,
	Volume,
	Transparent,
	Overlay,
	User0,
	User1
};

struct DrawOptions
{
	RenderLayer layer = RenderLayer::Opaque;
	float sortKey = 0.0f;
	// 3.7: the mesh also renders into the shadow maps of the shadow-casting directional and spot lights (depth only, the same pass as the shape
	// objects), so it shadows other things. Default false: static meshes never cast shadows, as before. Used by drawMesh only.
	bool castsShadow = false;
};

struct DrawOrderEntry
{
	RenderLayer layer = RenderLayer::Opaque;
	float sortKey = 0.0f;
	std::uint64_t submissionIndex = 0;
};

struct VolumeRenderDescription
{
	Texture3DHandle volumeTexture;
	TransferFunctionHandle transferFunction;
	glm::vec3 volumeMin{-1.0f};
	glm::vec3 volumeMax{1.0f};
	float densityScale = 1.0f;
	float opacityScale = 1.0f;
	std::uint32_t raymarchSteps = 128;
	bool enableJitter = false;
	bool enableEarlyTermination = true;
	ClippingDescription clipping;
	VolumeOpacityModel opacityModel = VolumeOpacityModel::ExponentialExtinction;
	VolumeColorSource colorSource = VolumeColorSource::TransferFunction;
	float referenceStepLength = 1.0f;
	bool normalizeOpacityByStepLength = true;
};


// ---------------------------------------------------------------------------------------
// Bricked (sparse) volumes (3.3)
//
// A volume too large for one 3D texture -- or one that is mostly empty -- is split into
// cubic bricks of `brickSize` voxels. Only the bricks the application chooses to make
// resident occupy GPU memory: they live in an atlas (a single Texture3D) and an indirection
// texture (one RGBA8 texel per brick) tells the ray marcher where each one is. Samples in a
// non-resident brick read as zero, so empty space costs nothing but a lookup.
//
// Every brick is stored with a one-voxel border copied from its neighbours
// ((brickSize + 2)^3 samples), so hardware trilinear filtering is seamless across brick
// faces. At the volume's outer faces the application replicates the edge voxels.
// ---------------------------------------------------------------------------------------

struct Texture3DRegionUpdate
{
	glm::uvec3 offset{0u};
	glm::uvec3 extent{1u};
	const void* data = nullptr;
	// Must equal extent.x * extent.y * extent.z * the texture's texel size.
	std::size_t byteSize = 0;
};

struct BrickedTextureDescription
{
	// Size of the whole volume in voxels (any size; not limited by maxImageDimension3D).
	glm::uvec3 voxels{0u};
	// Voxels per brick edge, excluding the 1-voxel border. 8..254.
	std::uint32_t brickSize = 64;
	// Scalar format of the atlas. RGBA8_UNORM is allowed (colour volumes).
	TextureFormat format = TextureFormat::R16_UNORM;
	// Atlas capacity in bricks per axis (1..255). The atlas is
	// atlasBricks * (brickSize + 2) texels per axis and must fit the device's 3D limit.
	glm::uvec3 atlasBricks{8u};
};

struct BrickUpload
{
	// Brick coordinates in the brick grid (voxel / brickSize).
	glm::uvec3 brick{0u};
	// (brickSize + 2)^3 samples in the atlas format, x fastest; the border comes first.
	const void* data = nullptr;
	std::size_t byteSize = 0;
};

// Which atlas slot holds which brick, with least-recently-used eviction. Pure bookkeeping
// (no Vulkan), exposed so applications can plan uploads and so it can be tested alone.
class BrickPool
{
public:
	BrickPool(glm::uvec3 gridBricks, glm::uvec3 atlasBricks);

	struct Placement
	{
		glm::uvec3 slot{0u};
		// True when another brick had to be evicted to make room.
		bool evicted = false;
		glm::uvec3 evictedBrick{0u};
	};

	// Slot for `brick`: its current one (marked used), a free one, or -- when
	// `allowEviction` -- that of the least recently used brick. Empty when full.
	std::optional<Placement> acquire(glm::uvec3 brick, bool allowEviction);
	bool release(glm::uvec3 brick);
	void touch(glm::uvec3 brick);
	[[nodiscard]] bool resident(glm::uvec3 brick) const;
	[[nodiscard]] std::optional<glm::uvec3> slotOf(glm::uvec3 brick) const;
	[[nodiscard]] std::size_t residentCount() const noexcept { return resident_; }
	[[nodiscard]] std::size_t capacity() const noexcept { return slotBrick_.size(); }
	[[nodiscard]] glm::uvec3 grid() const noexcept { return grid_; }
	[[nodiscard]] glm::uvec3 atlasBricks() const noexcept { return atlas_; }
	// RGBA8 indirection texel: slot x, y, z and 255 (resident), or all zero.
	[[nodiscard]] static std::array<std::uint8_t, 4> encode(const std::optional<glm::uvec3>& slot);

private:
	[[nodiscard]] std::size_t brickIndex(glm::uvec3 brick) const;
	[[nodiscard]] std::size_t slotIndex(glm::uvec3 slot) const;
	[[nodiscard]] glm::uvec3 slotCoordinate(std::size_t index) const;

	glm::uvec3 grid_;
	glm::uvec3 atlas_;
	std::vector<std::int64_t> brickSlot_;   // per brick: slot index or -1
	std::vector<std::int64_t> slotBrick_;   // per slot: brick index or -1
	std::vector<std::uint64_t> slotUsed_;   // per slot: last use tick
	std::vector<std::size_t> freeSlots_;
	std::uint64_t tick_ = 0;
	std::size_t resident_ = 0;
};

void validateBrickedTextureDescription(const BrickedTextureDescription& description);
[[nodiscard]] glm::uvec3 brickGridSize(const BrickedTextureDescription& description);

void validateMeshData(const MeshData& meshData);
void validateScreenTextDescription(
	const ScreenTextDescription& description);
[[nodiscard]] MeshData buildScreenTextMesh(
	const ScreenTextDescription& description,
	std::uint32_t framebufferWidth,
	std::uint32_t framebufferHeight);
void validateDynamicMeshCapacity(
	std::size_t maximumVertexCount,
	std::size_t maximumIndexCount);
void validateDynamicMeshUpdate(
	std::size_t maximumVertexCount,
	std::size_t maximumIndexCount,
	const MeshData& meshData);
void validateMaterialDescription(const MaterialDescription& description);
[[nodiscard]] std::size_t textureFormatByteSize(TextureFormat format);
[[nodiscard]] std::size_t texture3DByteSize(
	const Texture3DDescription& description);
void validateTexture3DDescription(const Texture3DDescription& description);
[[nodiscard]] std::vector<TransferFunctionPoint> normalizeTransferFunctionPoints(
	const std::vector<TransferFunctionPoint>& points);
[[nodiscard]] std::vector<std::uint8_t> sampleTransferFunctionRgba8(
	const std::vector<TransferFunctionPoint>& points,
	std::size_t sampleCount = 256);
[[nodiscard]] std::vector<TransferFunctionPoint> transferFunctionPreset(
	TransferFunctionPreset preset);
void validateClippingDescription(const ClippingDescription& clipping);
void validateVolumeRenderDescription(const VolumeRenderDescription& description);
[[nodiscard]] const char* volumeOpacityModelName(VolumeOpacityModel model);
[[nodiscard]] VolumeOpacityModel parseVolumeOpacityModel(const std::string& name);
[[nodiscard]] const char* volumeColorSourceName(VolumeColorSource source);
[[nodiscard]] VolumeColorSource parseVolumeColorSource(const std::string& name);
[[nodiscard]] const char* renderLayerName(RenderLayer layer);
[[nodiscard]] RenderLayer parseRenderLayer(const std::string& name);
[[nodiscard]] std::uint32_t renderLayerOrdinal(RenderLayer layer);
void validateDrawOptions(const DrawOptions& options);
[[nodiscard]] std::vector<DrawOrderEntry> sortDrawOrder(
	std::vector<DrawOrderEntry> entries);

}
