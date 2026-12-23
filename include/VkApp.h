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

#include "Camera.h"
#include "Frustum.h"
#include "Light.h"
#include "PostProcess.h"
#include "VolumeRendering.h"
#include "pObject.h"

#include <vulkan/vulkan.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <deque>
#include <vector>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <array>
#include <thread>
#include <tuple>
#include <string>
#include <unordered_map>
#include <unordered_set>

#include <glm/glm.hpp>

struct GLFWwindow;

namespace lightGraphics::detail
{
	enum class RiggedSkinningBindCorrectionMode : int;
	struct ObjectRenderFlags;

	struct Vertex
	{
		glm::vec3 pos;
		glm::vec3 nrm;
		glm::vec2 uv{0.0f};
	};

	struct Mesh
	{
		std::vector<Vertex> vertices;
		std::vector<uint32_t> indices;
		ShapeType shapeType = ShapeType::SPHERE;
		std::string name;
	};
	using MeshPtr = std::shared_ptr<Mesh>;

	struct Instance
	{
		glm::mat4 model;
		glm::vec3 color;
		float shapeType;
	};

	struct Buffer
	{
		VkBuffer buffer = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkDeviceSize size = 0;
	};

	struct UniformBufferObject
	{
		glm::mat4 model;
		glm::mat4 view;
		glm::mat4 proj;
	};

	struct GpuLight
	{
		glm::vec4 positionRange;
		glm::vec4 directionType;
		glm::vec4 colorIntensity;
		glm::vec4 spotAngles;
		glm::vec4 shadowInfo;
	};

	struct LightingBufferObject
	{
		glm::vec4 ambientAndCount;
		GpuLight lights[lightGraphics::MaxForwardLights];
		glm::mat4 shadowMatrices[lightGraphics::MaxForwardLights];
	};

	struct ShadowPushConstants
	{
		glm::mat4 lightViewProj;
	};

	// Bound before each (shape type, texture[, opacity]) draw batch in the
	// flexible-shape pass; see ObjectDescription::textureTiling. xy = repeat
	// count. z = opacity (0..1), consumed only by flexibleShapeTransparentPipeline_
	// (see its own comment) -- the opaque and overlay passes always push 1.0
	// here regardless of what an individual object's own alpha is, since
	// only the transparent pass's objects are drawn with blending enabled.
	// w unused (kept for std140-friendly 16-byte alignment across drivers).
	struct FlexibleShapeTexturePushConstants
	{
		glm::vec4 tiling{1.0f, 1.0f, 1.0f, 0.0f};
	};

	struct Texture
	{
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
		VkImageView view = VK_NULL_HANDLE;
		VkSampler sampler = VK_NULL_HANDLE;
		VkDescriptorSet descriptor = VK_NULL_HANDLE;
		uint32_t width = 0;
		uint32_t height = 0;
		std::string path;
		// True when a noticeable share of texels (see createTextureFromPixels) is
		// see-through -- hair cards, eyelashes, a cornea shell. recordCommandBuffer
		// draws a rigged object's submeshes with such textures after its solid ones,
		// so their blended texels land on top of the body instead of the background.
		bool hasTranslucentTexels = false;
	};

	// rigged_mesh.frag's push constant block (keep the two in sync). A texel is
	// drawn only when alphaMin <= alpha < alphaMax; forceOpaque writes it at full
	// alpha (a see-through submesh's dense core, drawn like a solid surface).
	// roughness 1.0 switches specular off -- used for hair cards, whose flat
	// card normals otherwise catch the light as pale streaks.
	struct RiggedMeshPush
	{
		float opacity = 1.0f;
		float alphaMin = 0.05f;
		float alphaMax = 2.0f;
		float forceOpaque = 0.0f;
		float roughness = 0.4f;
	};

	// Maps a generation-checked handle to the current position of its object in a
	// dense, compacting vector (e.g. _objects_, lights_, riggedInstances_). The
	// vector itself keeps shifting elements down on removal exactly as before;
	// only currentIndex is kept in sync, so a handle stays valid for its object's
	// whole lifetime even when unrelated earlier entries are removed.
	struct HandleSlot
	{
		std::uint32_t generation = 1;
		bool alive = false;
		std::uint32_t currentIndex = 0;
	};
}

#ifdef LVG_WITH_UI
// Full GuiContext.h (not just Types.h + forward decls) because VkApp now stores a
// ui::GuiCreateInfo by value (setGuiCreateInfo(), below) -- GuiCreateInfo has no
// forward-declarable form. This stays cheap to include: GuiContext.h and everything it
// pulls in (Panel.h, Widget.h, Font.h, Theme.h, DrawList.h, InputState.h) is deliberately
// free of Vulkan and GLFW headers (docs/gui/01-architecture.md's layering rule), so this
// does not drag windowing or graphics-API types into every VkApp.h consumer.
#include <lightVulkanGraphics/ui/GuiContext.h>

namespace lightGraphics::ui
{
	class UiRenderer;
	class UiPlatformGlfw;
}
#endif

namespace lightGraphics
{
	class RiggedObject;
	class SceneGraph;
	struct EmbeddedTextureData;
	struct RiggedMesh;
	struct Bone;
	struct RiggedModel;
	struct DecodedTexturePixels;

	struct ObjectTag;
	struct LightTag;
	struct RiggedObjectTag;
	using ObjectHandle = ResourceHandle<ObjectTag>;
	using LightHandle = ResourceHandle<LightTag>;
	using RiggedObjectHandle = ResourceHandle<RiggedObjectTag>;

	// VkApp is not thread-safe. Scene mutation (addObject/removeObject, addLight/
	// removeLight, setObjectPosition and friends, addRiggedObject, etc.) and the
	// render loop (run()/drawFrame()) all read and write the same object/light/
	// rigged-instance containers with no synchronization, and must all happen on
	// the single thread that constructed this VkApp. A subset of the most
	// structurally risky entry points (container resize via add/remove, and the
	// render path itself) assert this in debug builds and log a warning in all
	// builds; the per-field setters funnel through the same check via
	// markObjectDirty(). This is a best-effort diagnostic net, not exhaustive
	// coverage or real synchronization — if you need to mutate the scene from a
	// worker thread, hand the data to the owning thread instead.
	// One presented frame read back from the swapchain (see VkApp::requestFrameCapture()).
	// rgba is width * height * 4 bytes, row 0 at the top, alpha 255. Colours are the bytes
	// the window shows (sRGB-encoded on an sRGB swapchain), ready to save as an image.
	struct CapturedFrame
	{
		bool ok = false;
		std::string error;          // set when ok is false
		uint32_t width = 0;
		uint32_t height = 0;
		std::vector<std::uint8_t> rgba;
	};

	class VkApp
	{
	public:
		// ==================== CORE LIFECYCLE & CONFIGURATION ====================

		enum class LogLevel
		{
			Error,
			Warning,
			Info,
			Debug
		};
		using LogCallback = std::function<void(LogLevel, const std::string&)>;

		VkApp();
		virtual ~VkApp();
		void init(int width, int height, const char* title);
		void finalizeScene();
		void run();
		void cleanup();
		void setShaderPath(const std::string &path);
		void setDebugOutput(bool enabled) { debugOutput = enabled; }
		bool getDebugOutput() const { return debugOutput; }
		void setLogCallback(LogCallback callback) { logCallback_ = callback; }
		void setManageGlfwLifecycle(bool manage) { manageGlfwLifecycle_ = manage; }
		bool getManageGlfwLifecycle() const { return manageGlfwLifecycle_; }
		// The window is created hidden and run() reveals it automatically once its event
		// loop starts (see run()). Exposed publicly in case a consumer drives its own
		// loop instead of calling run().
		void showWindow();
		// For a consumer whose own updateCallback_ runs a slow synchronous reload (e.g.
		// loading a different model) with the window already visible and focused: the
		// window manager isn't gated by run() having started here the way it is at
		// startup, so a long enough gap with nothing pumping events reads as a hung
		// application the same way the pre-showWindow() startup case once did. Hiding
		// around such a reload and showing again after avoids that; a brief loading
		// flicker is preferable to an OS "not responding" dialog.
		void hideWindow();
		// Caps how many distinct textures/solid-color textures can exist at once
		// (each consumes one descriptor set from a fixed-size pool sized at init()
		// time). Must be called before init(); has no effect afterward. Raise this
		// if a scene with many distinct textures throws "texture descriptor pool
		// exhausted" from createTextureFromPixels/createSolidColorTexture.
		void setMaxTextureCount(uint32_t count) { maxTextureDescriptorCount_ = count; }
		uint32_t getMaxTextureCount() const { return maxTextureDescriptorCount_; }
		// Solid color the swapchain is cleared to before drawing each frame --
		// what shows through wherever no geometry (floor, walls, skybox, etc.)
		// covers the view. Alpha is ignored (the swapchain has no alpha channel);
		// takes effect on the next recorded frame, no re-init needed.
		void setClearColor(const glm::vec4& color) { clearColor_ = color; }
		glm::vec4 getClearColor() const { return clearColor_; }

		// ==================== OBJECTS ====================

		// The raw pointer overload copies the object; the caller keeps ownership.
		ObjectHandle addObject(lightGraphics::pObject *newObject);
		ObjectHandle addObject(const lightGraphics::pObject& obj);
		ObjectHandle addObject(lightGraphics::ShapeType type, const glm::vec3& position,
		               const glm::vec3& size, const glm::vec4& color,
		               const glm::quat& rotation = glm::quat(1,0,0,0),
		               const std::string& name = "", float mass = 1.0f);
		ObjectHandle addObject(const lightGraphics::ObjectDescription& description);
		ObjectHandle addHexahedral(const glm::vec3& position, const glm::vec3& size,
		                   const glm::vec4& color,
		                   const glm::quat& rotation = glm::quat(1,0,0,0),
		                   const std::string& name = "Hexahedral",
		                   float mass = 1.0f);
		void removeObject(size_t index);
		void removeObject(ObjectHandle handle);
		void clearObjects();
		void updateObject(size_t index, const lightGraphics::pObject& obj);
		void updateObject(size_t index, const lightGraphics::ObjectDescription& description);
		size_t getObjectCount() const { return _objects_.size(); }
		const lightGraphics::pObject& getObject(size_t index) const { return _objects_[index]; }
		lightGraphics::ObjectDescription getObjectDescription(size_t index) const;
		bool isObjectHandleValid(ObjectHandle handle) const noexcept;
		size_t resolveObjectHandle(ObjectHandle handle) const;
		ObjectHandle objectHandleAt(size_t index) const;
		// Registers a substring that marks an object as a debug overlay: such
		// objects are excluded from shadow casting and drawn in a second pass
		// with the depth buffer cleared first, so they stay visible on top of
		// whatever they're marking regardless of true depth (e.g. a small
		// marker embedded inside a mesh) instead of being hidden by normal
		// depth testing. Matching is substring-based against pObject::name
		// (see addObject); callers own their own naming convention and
		// register whatever substrings they use -- this class has no
		// built-in list. Registering the same substring twice is harmless.
		void addDebugOverlayNameSubstring(const std::string& substring);

		size_t addRiggedObject(const std::shared_ptr<RiggedObject>& riggedObject);
		RiggedObjectHandle addRiggedObjectHandle(const std::shared_ptr<RiggedObject>& riggedObject);
		void removeRiggedObject(size_t index);
		void removeRiggedObject(RiggedObjectHandle handle);
		size_t getRiggedObjectCount() const { return riggedInstances_.size(); }
		bool isRiggedObjectHandleValid(RiggedObjectHandle handle) const noexcept;
		size_t resolveRiggedObjectHandle(RiggedObjectHandle handle) const;
		RiggedObjectHandle riggedObjectHandleAt(size_t index) const;

		// Decodes (but does not upload) every texture a model's meshes reference,
		// mirroring addRiggedObject()'s own texture-resolution order/keys exactly so a
		// primed entry is a guaranteed cache hit there. Pure CPU (stb_image decode
		// only) and touches no VkApp state -- unlike every other method on this class,
		// safe to call from a background thread while the main thread keeps rendering.
		// Pair with primeTextureCache() (main-thread-only) before addRiggedObject().
		std::unordered_map<std::string, DecodedTexturePixels> prefetchModelTextures(
			const RiggedModel& model) const;
		// Main-thread-only (see VkApp class doc comment) — uploads each already-decoded
		// entry and inserts it into the texture cache under the same key
		// prefetchModelTextures() used, so addRiggedObject()'s existing
		// getOrCreateTexture()/createTextureFromEmbedded() calls need no changes at
		// all: a primed key is just a cache hit, skipping decode entirely.
		void primeTextureCache(const std::unordered_map<std::string, DecodedTexturePixels>& decoded);
		// ==================== LIGHTS ====================

		// Main-thread-only — see the VkApp class doc comment.
		size_t addLight(const lightGraphics::LightSource& light);
		LightHandle addLightHandle(const lightGraphics::LightSource& light);
		size_t addDirectionalLight(const glm::vec3& direction,
		                           const glm::vec3& color = glm::vec3(1.0f),
		                           float intensity = 1.0f,
		                           const std::string& name = "");
		size_t addPointLight(const glm::vec3& position,
		                     const glm::vec3& color = glm::vec3(1.0f),
		                     float intensity = 1.0f,
		                     float range = 10.0f,
		                     const std::string& name = "");
		size_t addSpotLight(const glm::vec3& position,
		                    const glm::vec3& direction,
		                    const glm::vec3& color = glm::vec3(1.0f),
		                    float intensity = 1.0f,
		                    float range = 10.0f,
		                    float innerConeAngleRadians = glm::radians(20.0f),
		                    float outerConeAngleRadians = glm::radians(30.0f),
		                    const std::string& name = "");
		void removeLight(size_t index);
		void removeLight(LightHandle handle);
		void clearLights();
		void updateLight(size_t index, const lightGraphics::LightSource& light);
		size_t getLightCount() const { return lights_.size(); }
		const lightGraphics::LightSource& getLight(size_t index) const { return lights_[index]; }
		bool isLightHandleValid(LightHandle handle) const noexcept;
		size_t resolveLightHandle(LightHandle handle) const;
		LightHandle lightHandleAt(size_t index) const;
		void setLightPosition(size_t index, const glm::vec3& position);
		void setLightDirection(size_t index, const glm::vec3& direction);
		void setLightColor(size_t index, const glm::vec3& color);
		void setLightIntensity(size_t index, float intensity);
		void setLightRange(size_t index, float range);
		void setLightEnabled(size_t index, bool enabled);
		void setAmbientLight(const glm::vec3& ambientColor);
		glm::vec3 getAmbientLight() const { return ambientLight_; }
		// Directional lights: pins the shadow map's centre (its extent is the light's
		// shadowOrthoSize). By default the centre is the average position of all visible
		// objects, which drifts as objects move or are added; pin it to a level's centre
		// or follow the player for a tighter, sharper shadow region. nullopt restores the
		// default. (3.2+)
		void setLightShadowCenter(size_t index, std::optional<glm::vec3> center);
		std::optional<glm::vec3> getLightShadowCenter(size_t index) const;
		void setShadowRenderingEnabled(bool enabled) { shadowRenderingEnabled_ = enabled; }
		bool getShadowRenderingEnabled() const { return shadowRenderingEnabled_; }

		// View-frustum culling for the flexible-shape instanced draw (SPHERE/CUBE/CONE/
		// CYLINDER/CAPSULE/ARROW/LINE/HEX; see ShapeType) -- objects whose bounding sphere
		// falls entirely outside the camera's current view are skipped before they reach
		// the instance buffer or a draw call at all. On by default: it is a pure
		// performance win with no behavioural change for anything actually visible (the
		// bounding-sphere test is deliberately conservative -- see Frustum.h's
		// sphereIntersects() comment). Does not affect the shadow pass (a shadow caster
		// outside the camera's view can still cast a visible shadow, so camera-frustum
		// culling would be wrong to apply there) or rigged/mesh objects (ShapeType::MESH/
		// HUMAN), which this pass doesn't draw.
		void setFrustumCullingEnabled(bool enabled) { frustumCullingEnabled_ = enabled; }
		bool getFrustumCullingEnabled() const { return frustumCullingEnabled_; }
		// Counts from the most recent recordCommandBuffer() call, for a consumer's own
		// performance overlay -- see examples/perf_overlay_demo.cpp. Both are the total
		// object count when culling is off (nothing was tested, so nothing was excluded).
		size_t getLastFrustumCulledCount() const { return lastFrustumCulledCount_; }
		size_t getLastFrustumVisibleCount() const { return lastFrustumVisibleCount_; }
		// True once init() has created a Vulkan device. Scene-building APIs
		// (objects, lights, rigged objects) are safe to call before that: no
		// GLFW window or Vulkan device is required to build up and inspect
		// scene content, only to render it.
		bool isDeviceInitialized() const noexcept { return device_ != VK_NULL_HANDLE; }
		glm::mat4 getObjectModelMatrix(size_t index) const;
		void setObjectModelMatrixOverride(size_t index, const glm::mat4& model);
		void clearObjectModelMatrixOverride(size_t index);
		void setLightTransformMatrixOverride(size_t index, const glm::mat4& transform);
		void clearLightTransformMatrixOverride(size_t index);
		void setRiggedObjectTransformMatrixOverride(size_t index, const glm::mat4& transform);
		void clearRiggedObjectTransformMatrixOverride(size_t index);
		SceneGraph& sceneGraph();
		const SceneGraph& sceneGraph() const;

		// ==================== OBJECT PROPERTY UPDATES ====================

		// Object property update methods for physics simulation. Main-thread-only —
		// see the VkApp class doc comment.
		void setObjectPosition(size_t index, const glm::vec3& position);
		void setObjectScale(size_t index, const glm::vec3& scale);
		void setObjectRotation(size_t index, const glm::quat& rotation);
		void setObjectColor(size_t index, const glm::vec4& color);
		// Path to an image file (PNG/JPG/etc.) to texture this object with.
		// Empty clears it back to a flat lit color. Flexible shapes only
		// (SPHERE/CUBE/CONE/CYLINDER/CAPSULE/ARROW/HEX) -- rigged meshes and
		// screen text are unaffected. The file is loaded and cached the first
		// time any object references it.
		void setObjectTexturePath(size_t index, const std::string& path);
		// How many times the texture repeats across the shape's UV range.
		void setObjectTextureTiling(size_t index, const glm::vec2& tiling);
		// Hides an object without removing it: a hidden object is not drawn, casts no
		// shadow, is not counted in the frustum statistics and does not pull the
		// directional shadow centre. Cheaper than remove + re-add for pooled objects, and
		// keeps indices and handles stable. Objects start visible. (3.2+)
		void setObjectVisible(size_t index, bool visible);
		bool isObjectVisible(size_t index) const;
		// Self-illumination for flexible shapes: 0 = normally lit, 1 = drawn at its full
		// flat colour regardless of lights and shadows (projectiles, indicator lamps,
		// holograms). Values in between blend. Quantised to 16 levels. (3.2+)
		// Whether a shape object is drawn into the shadow maps (true by default). Turn it off
		// for guide lines and markers, which should not shade the scene; it still receives
		// shadows. See LVG_HAS_OBJECT_SHADOW_FLAG.
		void setObjectCastsShadow(size_t index, bool castsShadow);
		void setObjectEmissive(size_t index, float emissive);
		float getObjectEmissive(size_t index) const;
		void updateObjectProperties(size_t index, const glm::vec3& position,
		                            const glm::vec3& scale, const glm::quat& rotation);

		// Optimized batch update methods
		void updateObjectPositions(const std::vector<std::pair<size_t, glm::vec3>>& updates);
		void updateObjectProperties(const std::vector<std::tuple<size_t, glm::vec3, glm::vec3, glm::quat>>& updates);
		void flushPendingUpdates(); // Force immediate update of all pending changes

		// Physics update callback
		void setUpdateCallback(std::function<void(float)> callback);

		// ==================== CAMERA ====================

		// Camera control API
		void setKeyboardCameraEnabled(bool enabled);
		bool getKeyboardCameraEnabled() const { return keyboardCameraEnabled_; }
		void setCameraPosition(const glm::vec3& pos);
		glm::vec3 getCameraPosition() const { return camera_.position; }
		void moveCameraForward(float distance);
		void moveCameraRight(float distance);
		void moveCameraUp(float distance);
		void setCameraYawPitch(float yawDeg, float pitchDeg);
		void addCameraYawPitch(float yawDeltaDeg, float pitchDeltaDeg);
		void setCameraLookAt(const glm::vec3& eye, const glm::vec3& target, const glm::vec3& up = glm::vec3(0,1,0));
		void setCameraLookAtLevel(const glm::vec3& eye, const glm::vec3& target,
		                          const glm::vec3& up = glm::vec3(0,1,0));
		void setCameraFov(float fovDeg);
		float getCameraFov() const { return camera_.fov; }
		void setCameraPlanes(float zNear, float zFar);
		// Perspective (default) or orthographic projection. In orthographic mode the
		// visible volume is orthoHeight world units tall (width = height * aspect); the
		// field of view is ignored and scroll zoom changes the height instead. (3.2+)
		void setCameraProjection(Camera::Projection projection);
		Camera::Projection getCameraProjection() const;
		// Shifts the projected image by (x, y) in normalised device coordinates (x to the right, y downwards; the window spans
		// -1..1) WITHOUT turning the camera: an off-axis (lens-shift) projection, so objects keep their on-axis perspective.
		// Use it to show a 3D view inside a sub-rectangle of the window (an embedded viewport): shift by the rectangle's centre
		// offset and narrow the field of view to its size. Default (0, 0) is the ordinary centred projection. (3.6+)
		// When disabled, real mouse/keyboard input is no longer forwarded to the GUI, so a test can drive it purely through
		// ui::GuiContext::inject*() without the real cursor overwriting the injected position each frame. Default on. (3.6+)
		void setUiInputReplayEnabled(bool enabled);
		bool uiInputReplayEnabled() const;
		void setCameraProjectionShift(const glm::vec2& ndcShift);
		glm::vec2 getCameraProjectionShift() const;
		void setCameraOrthoHeight(float height);
		float getCameraOrthoHeight() const;
		// Built-in mouse camera controls (right-drag look/orbit, wheel zoom/dolly). On by
		// default; applications with their own mouse handling switch them off instead
		// of intercepting GLFW callbacks. Does not affect the GUI. (3.2+)
		void setMouseCameraEnabled(bool enabled);
		bool getMouseCameraEnabled() const;
		void setCameraSensitivity(float sens);
		glm::vec3 getCameraForward() const;
		glm::vec3 getCameraRight() const;
		glm::vec3 getCameraUp() const;

		// Orbit camera API. While orbit mode is on, the camera sits at
		//   target - orbitRadius * (cos az cos el, sin el, sin az cos el)
		// looking at the target (az = azimuth, el = elevation, degrees; note a positive
		// elevation puts the camera BELOW the target, looking up). Every setter below --
		// and right-drag, the wheel and A/D/Q/E -- moves the camera immediately, and
		// turning orbit mode on snaps the camera to the stored orbit. With orbit mode off
		// the setters only store values for later.
		void setOrbitEnabled(bool enabled);
		bool getOrbitEnabled() const { return orbitEnabled_; }
		void setOrbitTarget(const glm::vec3& target);
		glm::vec3 getOrbitTarget() const { return orbitTarget_; }
		void setOrbitRadius(float radius);
		float getOrbitRadius() const { return orbitRadius_; }
		void setOrbitAngles(float azimuthDeg, float elevationDeg);
		float getOrbitAzimuth() const { return orbitAzimuthDeg_; }
		float getOrbitElevation() const { return orbitElevationDeg_; }
		void addOrbitAngles(float deltaAzimuthDeg, float deltaElevationDeg);
		void panOrbitTarget(float deltaRight, float deltaUp);
		void dollyOrbitRadius(float deltaRadius);
		void setOrbitSensitivities(float rotate, float pan, float dolly);

		// ==================== GEOMETRY HELPERS ====================

		// Cylinder connection helpers
		glm::quat rotationFromDirection(const glm::vec3& direction, const glm::vec3& up = glm::vec3(0, 1, 0));
		void addCylinderBetweenPoints(const glm::vec3& pointA, const glm::vec3& pointB,
		                              float radius, const glm::vec4& color,
		                              const std::string& name = "Cylinder", float mass = 1.0f);
		void addCylinderAlongAxis(const glm::vec3& center, const glm::vec3& axis,
		                          float length, float radius, const glm::vec4& color,
		                          const std::string& name = "Cylinder", float mass = 1.0f);
		void addCylinderConnectingSpheres(const glm::vec3& sphereA, const glm::vec3& sphereB,
		                                  float sphereRadiusA, float sphereRadiusB,
		                                  const glm::vec4& color, const std::string& name = "Connector",
		                                  float mass = 1.0f);

		// Arrow orientation helper. The built-in ARROW mesh (ShapeType::ARROW) is authored
		// along +Y with its local origin at the shaft/head boundary rather than at the tail,
		// so placing one to visually span two world-space points needs this instead of the
		// plain position/size/rotation used by the cylinder helpers above. Callers typically
		// pass the result straight to setObjectPosition/setObjectRotation/setObjectScale.
		void computeArrowTransform(const glm::vec3& tail, const glm::vec3& tip, float shaftRadius,
		                           glm::vec3& outPosition, glm::quat& outRotation, glm::vec3& outScale);

		// ==================== LATTICE GENERATION API ====================

		// Convert pObjects to rendering data
		void updateInstanceData();

		// Current rendering mode
		enum class RenderMode
		{
			FLEXIBLE_SHAPES,
			WIREFRAME,
			UNLIT,
			ORIGINAL_SPHERES,
			LINE
		};

		// Rendering mode control
		void setRenderMode(RenderMode mode);
		VkPipeline getCurrentPipeline();

		// ==================== CUSTOM MESH / MATERIAL / TEXT RESOURCES ====================

		// Client-defined mesh, material, texture, and volume resources.
		MeshHandle createStaticMesh(const MeshData& meshData);
		MeshHandle createDynamicMesh(
			std::size_t maximumVertexCount,
			std::size_t maximumIndexCount);
		void updateDynamicMesh(MeshHandle handle, const MeshData& meshData);
		void drawMesh(
			MeshHandle handle,
			const Transform& transform,
			MaterialHandle material);
		void drawMesh(
			MeshHandle handle,
			const Transform& transform,
			MaterialHandle material,
			const DrawOptions& options);
		void clearMeshDraws();
		void destroyMesh(MeshHandle handle);

		MaterialHandle createMaterial(const MaterialDescription& description);
		void destroyMaterial(MaterialHandle handle);

		ScreenTextHandle createScreenText(
			const ScreenTextDescription& description);
		void updateScreenText(
			ScreenTextHandle handle,
			const ScreenTextDescription& description);
		void updateScreenText(
			ScreenTextHandle handle,
			const std::string& text);
		void setScreenTextVisible(ScreenTextHandle handle, bool visible);
		void destroyScreenText(ScreenTextHandle handle);

		// ==================== 2D TEXTURES AND TEXTURED MATERIALS (3.4) ====================

		// Creates a 2D texture from tightly packed RGBA8 pixels (width*height*4 bytes). Used by MaterialDescription::textures.
		Texture2DHandle createTexture2D(const Texture2DDescription& description, const void* rgba8, std::size_t byteSize);
		// Decodes a PNG/JPEG/BMP/TGA from memory (stb) and creates the texture from it. Returns an invalid handle if the
		// data cannot be decoded. `width`/`height` receive the decoded size when non-null.
		Texture2DHandle createTexture2DFromImage(const void* data, std::size_t byteSize, Texture2DFormat format, bool repeat,
			std::uint32_t* width = nullptr, std::uint32_t* height = nullptr);
		// 3.5: same, taking every option (format, repeat, filter, generateMipmaps) from `options`. Its width and height are ignored:
		// the decoded size is used (and reported through `width`/`height`).
		Texture2DHandle createTexture2DFromImage(const void* data, std::size_t byteSize, const Texture2DDescription& options,
			std::uint32_t* width = nullptr, std::uint32_t* height = nullptr);
		// Replaces all pixels (same size as at creation). Materials using the texture show the new pixels.
		void updateTexture2D(Texture2DHandle handle, const void* rgba8, std::size_t byteSize);
		// 3.6: the same with a chain from buildTexture2DMipChain (built on any thread), so these calls only upload. The chain must
		// match the description: texture2DMipLevelCount levels of the right sizes, else std::invalid_argument.
		Texture2DHandle createTexture2D(const Texture2DDescription& description, const Texture2DMipChain& mips);
		void updateTexture2D(Texture2DHandle handle, const Texture2DMipChain& mips);
		// Frees it once the GPU is done with it. Destroy materials that use it first.
		void destroyTexture2D(Texture2DHandle handle);

		// ==================== POST-PROCESSING (3.8) ====================
		// Installs a post-process chain (see PostProcess.h): the scene is drawn into a floating-point target and every pass of the
		// chain runs a full-screen fragment shader, the last one writing the swapchain image, with the GUI drawn on top. Rebuilds the
		// swapchain-sized resources and the pipelines (like a window resize), so call it between frames, not every frame. Throws
		// std::invalid_argument for a chain validatePostProcessChain() rejects and std::runtime_error if the device cannot sample its
		// depth format. Textures named by the chain must outlive it.
		void setPostProcess(const PostProcessChain& chain);
		// Back to drawing the scene straight into the swapchain image.
		void clearPostProcess();
		bool postProcessActive() const;
		// 3.10: how many frames the installed chain has drawn since it was installed or the swapchain was recreated (the history of a
		// keepHistory pass is valid when this is above 0). It counts frames recorded, so an application that changes what it draws from frame
		// to frame can tell a new frame from a repeated update.
		std::uint64_t postProcessFrame() const;
		// 3.12: per-object motion vectors. With a post-process chain installed and this on, the scene pass gets a second colour target
		// (RG16F) that custom materials can write their screen-space velocity into, readable by the chain as PostInputKind::SceneVelocity.
		// A material takes part when its fragment shader declares `layout(location = 1) out vec2` (the pipeline then writes it; every other
		// material leaves it at 0) and its vertex shader may declare `layout(location = 8) in vec3 inPreviousPosition`, the vertex's position
		// in the previous frame (static meshes: the same position; dynamic meshes: what updateDynamicMesh held before the last change). Rebuilds
		// the swapchain-sized resources and the pipelines like setPostProcess, so call it between frames. Without a post chain it has no effect
		// until one is installed. Throws std::runtime_error if the device cannot render RG16F.
		void setSceneVelocity(bool enabled);
		bool sceneVelocityActive() const;

		// ==================== COMPUTE (3.4) ====================
		// A small synchronous compute API for tools and simulations: storage buffers, kernels, and one blocking submission.
		// It runs on the graphics queue after any pending uploads, so it is ordered with them. Requires init().
		GpuBufferHandle createGpuBuffer(std::size_t byteSize);
		void destroyGpuBuffer(GpuBufferHandle handle);
		// Blocking copies between host memory and a buffer.
		void uploadGpuBuffer(GpuBufferHandle handle, const void* data, std::size_t byteSize, std::size_t byteOffset = 0);
		void downloadGpuBuffer(GpuBufferHandle handle, void* data, std::size_t byteSize, std::size_t byteOffset = 0);
		ComputeKernelHandle createComputeKernel(const ComputeKernelDescription& description);
		void destroyComputeKernel(ComputeKernelHandle handle);
		// Calls `record` with a recorder, submits everything it recorded and waits for completion.
		void runCompute(const std::function<void(ComputeRecorder&)>& record);

		// ==================== VOLUME RENDERING ====================

		Texture3DHandle createTexture3D(
			const Texture3DDescription& description,
			const void* data,
			std::size_t byteSize);
		void updateTexture3D(
			Texture3DHandle handle,
			const void* data,
			std::size_t byteSize);
		void destroyTexture3D(Texture3DHandle handle);
		// Overwrites sub-boxes of an existing texture (3.3). All updates go through one
		// staging buffer and one submission, so streaming many small pieces is cheap.
		void updateTexture3DRegions(
			Texture3DHandle handle,
			const std::vector<Texture3DRegionUpdate>& regions);

		// ---- bricked (sparse) volumes (3.3); see VolumeRendering.h ----
		BrickedTextureHandle createBrickedTexture(const BrickedTextureDescription& description);
		// Throws if a volume still uses it.
		void destroyBrickedTexture(BrickedTextureHandle handle);
		// The atlas: pass it as VolumeRenderDescription::volumeTexture, then attach the bricks
		// with setVolumeBricks. Owned by the bricked texture; do not destroy it yourself.
		Texture3DHandle brickedAtlas(BrickedTextureHandle handle) const;
		// Makes the bricks resident (replacing any that were) and returns how many fit; with
		// `allowEviction` the least recently used bricks make room. Bricks that did not fit
		// are left non-resident.
		std::size_t uploadBricks(
			BrickedTextureHandle handle,
			const std::vector<BrickUpload>& bricks,
			bool allowEviction = true);
		void evictBricks(BrickedTextureHandle handle, const std::vector<glm::uvec3>& bricks);
		void evictAllBricks(BrickedTextureHandle handle);
		[[nodiscard]] bool isBrickResident(BrickedTextureHandle handle, glm::uvec3 brick) const;
		[[nodiscard]] std::size_t residentBrickCount(BrickedTextureHandle handle) const;
		[[nodiscard]] std::size_t brickCapacity(BrickedTextureHandle handle) const;
		[[nodiscard]] glm::uvec3 brickGrid(BrickedTextureHandle handle) const;
		// Renders `volume` through `bricks`: its volumeTexture must be the atlas, and its
		// volumeMin/Max span the whole `voxels` extent. An invalid handle detaches.
		void setVolumeBricks(VolumeHandle volume, BrickedTextureHandle bricks);
		// Levels of detail (LVG_HAS_BRICK_LEVELS): 1..8 levels sharing the one atlas. Level L
		// is the volume at 1/2^L of `description.voxels` (rounded up), cut into bricks of the
		// same size, so a level-L brick covers 2^L level-0 bricks along each axis. Samples come
		// from the finest resident brick covering them; keep a coarse level resident and
		// nothing is empty while finer bricks stream in. The calls above act on level 0.
		BrickedTextureHandle createBrickedTexture(const BrickedTextureDescription& description, std::uint32_t levels);
		std::size_t uploadBricks(BrickedTextureHandle handle, std::uint32_t level,
			const std::vector<BrickUpload>& bricks, bool allowEviction = true);
		void evictBricks(BrickedTextureHandle handle, std::uint32_t level, const std::vector<glm::uvec3>& bricks);
		[[nodiscard]] bool isBrickResident(BrickedTextureHandle handle, std::uint32_t level, glm::uvec3 brick) const;
		[[nodiscard]] glm::uvec3 brickGrid(BrickedTextureHandle handle, std::uint32_t level) const;

		TransferFunctionHandle createTransferFunction(
			const std::vector<TransferFunctionPoint>& points);
		TransferFunctionHandle createTransferFunction(
			TransferFunctionPreset preset);
		// Re-uploads an existing transfer function in place: volumes using it pick up the
		// new curve on the next frame. No device-idle wait and no handle churn, so it is
		// cheap enough to call every frame while a user drags a control point.
		void updateTransferFunction(
			TransferFunctionHandle handle,
			const std::vector<TransferFunctionPoint>& points);
		void destroyTransferFunction(TransferFunctionHandle handle);

		VolumeHandle createVolume(const VolumeRenderDescription& description);
		void updateVolume(
			VolumeHandle handle,
			const VolumeRenderDescription& description);
		void drawVolume(VolumeHandle handle);
		void drawVolume(VolumeHandle handle, const DrawOptions& options);
		void hideVolume(VolumeHandle handle);
		void destroyVolume(VolumeHandle handle);
		// Render style (MIP, MinIP, isosurface, average, shaded composite); 3.2+. A new
		// volume starts as Composite without shading. Throws on a stale handle.
		void setVolumeStyle(VolumeHandle handle, const VolumeStyleDescription& style);
		// Places the volume (its volumeMin/Max box) in the world with an affine,
		// invertible transform: rotation, mirroring, shear and translation. The clip plane
		// stays in world space and the clip box in texture space. Identity restores the box.
		void setVolumeTransform(VolumeHandle handle, const glm::mat4& localToWorld);
		// Whether the volume stops at solid surfaces (on by default): its ray march ends where it
		// meets what was drawn before it with depth (the opaque scene, custom meshes in lower layers),
		// so a solid inside or behind the volume is covered only by the volume in front of it.
		// Off, the volume is drawn over everything its proxy box's front faces pass the depth test
		// for (as every volume was drawn before LVG_HAS_VOLUME_DEPTH_OCCLUSION). Volumes in
		// RenderLayer::Overlay and above never stop. A
		// device that cannot copy and sample its depth format draws every volume as if it were off
		// (volumeDepthOcclusionSupported()). Throws on a stale handle.
		void setVolumeDepthOcclusion(VolumeHandle handle, bool enabled);
		[[nodiscard]] bool volumeDepthOcclusion(VolumeHandle handle) const;
		[[nodiscard]] bool volumeDepthOcclusionSupported() const;
		VolumeStyleDescription getVolumeStyle(VolumeHandle handle) const;

		// ==================== FRAME CAPTURE ====================

		// Reads back the next frame the window presents -- the 3D scene and the GUI, exactly
		// as shown -- and calls `onCaptured` with it on this (the owner) thread, during
		// that frame's drawFrame(). Several requests made before one frame are all served
		// by it. The read-back waits for that one frame on the GPU, so it costs a frame's
		// latency, not a device-wide stall. If the surface cannot be read back (no
		// TRANSFER_SRC usage, or a format other than 8-bit RGBA/BGRA) the callback still
		// runs, with ok = false and an error.
		void requestFrameCapture(std::function<void(const CapturedFrame&)> onCaptured);
		// Writes an RGBA frame as a PNG (lossless; stored without compression, so expect
		// width * height * 4 bytes). Returns false and fills `error` on failure.
		static bool writePng(const std::string& path, const CapturedFrame& frame, std::string* error = nullptr);

		GLFWwindow* getWindowPointer() const { return window_; }
		// Size in pixels of the images actually rendered and presented -- the space screen
		// text positions, frame captures and the projection aspect ratio use. It can
		// differ from the window size in screen coordinates (HiDPI) and is (0, 0) before
		// init(). Updated whenever the swapchain is recreated, e.g. after a resize. (3.3+)
		glm::uvec2 getSwapchainExtent() const noexcept
		{
			return glm::uvec2(swapChainExtent_.width, swapChainExtent_.height);
		}
		// True when the swapchain is sRGB-encoded by the hardware, so a custom fragment shader must write LINEAR colour; false when
		// it is UNORM and the shader must write the sRGB-encoded value itself. Valid after init(). (3.6+)
		bool swapchainIsSrgb() const noexcept
		{
			return swapChainImageFormat_ == VK_FORMAT_B8G8R8A8_SRGB || swapChainImageFormat_ == VK_FORMAT_R8G8B8A8_SRGB;
		}

	private:
		// See the class doc comment above: the thread that constructs this VkApp is
		// its only valid caller for scene mutation and rendering.
		std::thread::id ownerThreadId_;
		void assertOwnerThread(const char* where) const;

		bool debugOutput = false;
		LogCallback logCallback_;
		uint32_t maxTextureDescriptorCount_ = 256;
		glm::vec4 clearColor_{0.0f, 0.05f, 0.08f, 1.0f};
		// Window
		GLFWwindow* window_ = nullptr;
		bool manageGlfwLifecycle_ = true;
		bool glfwLifecycleAcquired_ = false;
		int width_;
		int height_;
		std::atomic<bool> framebufferResized_{false};
		// drawFrame() has logged that presents report VK_SUBOPTIMAL_KHR at an unchanged
		// window size (it keeps the swapchain; logged once).
		bool suboptimalNoted_ = false;
		std::uint64_t swapchainRebuilds_ = 0;

		// Geometry counts
		uint32_t indexCount = 0;
		uint32_t instanceCount = 0;

		// Scene state
		bool sceneFinalized_ = false;
		bool shadowRenderingEnabled_ = true;
		bool frustumCullingEnabled_ = true;
		// Updated once per recordCommandBuffer() call; see getLastFrustumCulledCount()'s
		// own comment.
		size_t lastFrustumCulledCount_ = 0;
		size_t lastFrustumVisibleCount_ = 0;

		// Camera and input
		Camera camera_;
		bool mouseLook_ = false;
		bool firstMouse_ = true;
		double lastX_ = 0.0;
		double lastY_ = 0.0;
		double prevTime_ = 0.0;
		bool riggedNextKeyDown_ = false;
		bool riggedPrevKeyDown_ = false;
		bool riggedStopKeyDown_ = false;
		float scaleFactor = 1.0;
		uint32_t qFamGfx = 0, qFamPresent = 0;
		bool keyboardCameraEnabled_ = true; // allow programmatic control toggle
		// Orbit state
		bool orbitEnabled_ = false;
		glm::vec3 orbitTarget_ = glm::vec3(0.0f);
		float orbitRadius_ = 5.0f;
		float orbitAzimuthDeg_ = -90.0f;   // yaw-like around target
		float orbitElevationDeg_ = 15.0f;  // pitch-like around target
		float orbitRotateSens_ = 0.25f;
		float orbitPanSens_ = 0.01f;
		float orbitDollySens_ = 0.5f;
		bool supportsNonSolidFill_ = false;
		bool supportsWideLines_ = false;
		bool validationEnabled_ = false;

		// Vulkan core
		VkInstance inst = VK_NULL_HANDLE;
		VkDebugUtilsMessengerEXT debugMessenger_ = VK_NULL_HANDLE;
		VkSurfaceKHR surface_ = VK_NULL_HANDLE;
		VkPhysicalDevice physicalDevice_ = VK_NULL_HANDLE;
		VkPhysicalDeviceType physicalDeviceType_ = VK_PHYSICAL_DEVICE_TYPE_OTHER;
		VkDevice device_ = VK_NULL_HANDLE;
		VkQueue graphicsQueue_ = VK_NULL_HANDLE;
		VkQueue presentQueue_ = VK_NULL_HANDLE;

		// Swapchain and related
		VkSwapchainKHR swapChain_ = VK_NULL_HANDLE;
		std::vector<VkImage> swapChainImages_;
		VkFormat swapChainImageFormat_ = VK_FORMAT_B8G8R8A8_UNORM;
		VkExtent2D swapChainExtent_{};
		std::vector<VkImageView> swapChainImageViews_;
		std::vector<VkFramebuffer> swapChainFramebuffers_;

		// Render pass / pipeline
		VkRenderPass renderPass_ = VK_NULL_HANDLE;
		VkRenderPass shadowRenderPass_ = VK_NULL_HANDLE;
		VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
		VkPipelineLayout shadowPipelineLayout_ = VK_NULL_HANDLE;
		VkPipeline graphicsPipeline_ = VK_NULL_HANDLE;
		VkPipeline shadowPipeline_ = VK_NULL_HANDLE;
		// Shadow pass for rigged submeshes with see-through textures (hair cards,
		// eye cornea shells): samples the texture and discards transparent
		// texels. Set 0 is textureSetLayout_, so the submesh's own texture
		// descriptor binds directly. Null if textureSetLayout_ wasn't available,
		// in which case those submeshes fall back to shadowPipeline_.
		VkPipelineLayout shadowCutoutPipelineLayout_ = VK_NULL_HANDLE;
		VkPipeline shadowCutoutPipeline_ = VK_NULL_HANDLE;
		// 3.7: depth-only pipeline for drawMesh meshes with DrawOptions::castsShadow (vertex layout of MeshVertex, push constants = light view-projection
		// and the mesh's model matrix).
		VkPipelineLayout shadowMeshPipelineLayout_ = VK_NULL_HANDLE;
		VkPipeline shadowMeshPipeline_ = VK_NULL_HANDLE;

		// Multiple pipelines for different rendering modes
		VkPipeline flexibleShapePipeline_ = VK_NULL_HANDLE;
		VkPipeline flexibleShapeOverlayPipeline_ = VK_NULL_HANDLE;
		// Alpha-blended variant of flexibleShapePipeline_: any object whose own
		// colour alpha is below 1.0 draws through this pipeline instead of the
		// opaque one -- see recordCommandBuffer's transparent-object pass and
		// its own doc comment there. Depth-tested against the opaque scene
		// (unlike the overlay pipeline, which disables depth testing entirely)
		// so a transparent object is properly hidden behind real geometry, but
		// does not write depth itself and does not cull back faces, so it
		// stays visible from either side and never blocks other transparent
		// draws behind it.
		VkPipeline flexibleShapeTransparentPipeline_ = VK_NULL_HANDLE;
		VkPipelineLayout flexibleShapePipelineLayout_ = VK_NULL_HANDLE;
		VkPipeline wireframePipeline_ = VK_NULL_HANDLE;
		VkPipeline unlitPipeline_ = VK_NULL_HANDLE;
		VkPipeline linePipeline_ = VK_NULL_HANDLE;
		VkPipeline riggedPipeline_ = VK_NULL_HANDLE;
		// Same shaders/layout/blend/depth state as riggedPipeline_, but with
		// back-face culling enabled -- used instead of riggedPipeline_ for any
		// rigged instance whose current colour alpha is < 1.0 (see the opacity
		// push constant and CharacterModel's stability-display feature, the only
		// thing that sets this today). riggedPipeline_ itself uses
		// VK_CULL_MODE_NONE (both faces of every triangle render), which is
		// harmless while opaque -- depth write correctly resolves which face is
		// nearest -- but while translucent it means the FAR side of a closed
		// mesh's own volume (e.g. the inside of a sleeve, or the back of a
		// torso) blends in on top of the near side, reading as a patchy,
		// inconsistent transparency rather than a uniform see-through look.
		// Depth test/write stay exactly as they are for the opaque pipeline
		// (unmodified): a first attempt at fixing this instead disabled depth
		// write, which fixed the patchiness but broke ordering *between*
		// genuinely separate meshes at different depths on the same character
		// (e.g. a dogi mesh layered over the body mesh underneath), since with
		// nothing writing depth, which one reads as "on top" degenerated into
		// whichever happened to draw later -- visible as the body showing
		// through the dogi instead of the dogi correctly layering over it.
		// Culling the far side instead avoids that: two genuinely different
		// meshes still resolve correctly via ordinary depth test/write, the same
		// as while opaque.
		VkPipeline riggedTransparentPipeline_ = VK_NULL_HANDLE;
		// Soft-edge pass for submeshes with see-through textures (hair cards,
		// eyelashes): blends the texels below the alpha cutout without writing
		// depth, after their dense core has been drawn as solid -- see
		// recordCommandBuffer's rigged-mesh passes. Cull none, like hair itself.
		VkPipeline riggedFringePipeline_ = VK_NULL_HANDLE;
		VkPipelineLayout riggedPipelineLayout_ = VK_NULL_HANDLE;

	private:
		// GPU skinning compute pipeline (rigged_skin.comp); see ensureSkinningPipeline().
		VkDescriptorSetLayout skinSetLayout_ = VK_NULL_HANDLE;
		VkPipelineLayout skinPipelineLayout_ = VK_NULL_HANDLE;
		VkPipeline skinPipeline_ = VK_NULL_HANDLE;
		bool skinPipelineAttempted_ = false;

		RenderMode currentRenderMode_ = RenderMode::FLEXIBLE_SHAPES;

		// Custom shader path (overrides automatic detection)
		std::string customShaderPath_;

		// Command infrastructure
		VkCommandPool commandPool_ = VK_NULL_HANDLE;
		std::vector<VkCommandBuffer> commandBuffers_;

		// Depth
		VkImage depthImage_ = VK_NULL_HANDLE;
		VkDeviceMemory depthImageMemory_ = VK_NULL_HANDLE;
		VkImageView depthImageView_ = VK_NULL_HANDLE;
		VkFormat shadowDepthFormat_ = VK_FORMAT_UNDEFINED;
		VkImage shadowImage_ = VK_NULL_HANDLE;
		VkDeviceMemory shadowImageMemory_ = VK_NULL_HANDLE;
		VkImageView shadowImageView_ = VK_NULL_HANDLE;
		VkSampler shadowSampler_ = VK_NULL_HANDLE;
		std::vector<VkImageView> shadowLayerImageViews_;
		std::vector<VkFramebuffer> shadowFramebuffers_;
		uint32_t shadowMapSize_ = 1024;
		uint32_t shadowLayerCount_ = static_cast<uint32_t>(lightGraphics::MaxForwardLights);

#ifdef LVG_WITH_UI
		// ---- LVGUI (see docs/gui/) ----
		// The core library owns and drives the GUI's Vulkan backend; the dependency
		// runs core -> LightVulkanGraphicsUI and never the reverse. These are
		// unique_ptrs to incomplete types, so ~VkApp must stay out-of-line.
		std::unique_ptr<ui::UiRenderer> uiRenderer_;

		// Raw GLFW input capture (docs/gui/04). Installed in createWindow() so
		// input capture starts as soon as the window exists, independent of Vulkan
		// readiness. GuiContext.h must never see a GLFW header (docs/gui/01's layering
		// rule), so it cannot itself be an installCallbacks() target; forwardInputToGui()
		// replays this object's already-resolved per-frame InputState into guiContext_
		// via the same inject* calls a platform layer would use.
		std::unique_ptr<ui::UiPlatformGlfw> uiPlatform_;

		// The GUI itself (docs/gui/01-05). Owns the theme, font, and panels, and
		// produces the DrawList uiRenderer_ plays back each frame.
		std::unique_ptr<ui::GuiContext> guiContext_;

		// Logical display size as of this frame's guiContext_->beginFrame() call, kept
		// so recordUi() can pass it to UiRenderer::record()'s logicalSize parameter
		// (docs/gui/06, "DPI and content scale") without re-querying GLFW mid-recording.
		ui::Vec2 uiLastDisplaySize_{};

		void initUi();
		void destroyUi();
		void forwardInputToGui();
		void recordUi(VkCommandBuffer cmd);
		std::string findFontPath(const std::string& fontName);
		// Uploads guiContext_->headingFont()'s atlas as a registered texture and reports
		// the id back via GuiContext::setHeadingFontTextureId() -- shared by initUi()
		// (first upload) and the per-frame DPI-rebake check in mainLoop() (re-upload
		// after GuiContext::rebakeFont() redid the CPU-side pixels; registerUiTexture()
		// has no update-in-place path, so this unregisters the stale one first). No-op if
		// !guiContext_->hasHeadingFont(). See docs/gui/03-text-and-fonts.md, "Headings".
		void registerHeadingFontTexture();
		// Pushes any font atlas that gained dynamic glyphs (ui::Font::atlasRevision()) to the
		// GPU. Called once per frame after the GUI draw list is built, before drawFrame().
		void syncUiFontAtlases();
		// Rebuilds uiFrameList_ for this frame: atlas-rendered screen texts followed by the
		// GUI's own draw list, so one UiRenderer::record() draws both (record() uses
		// per-frame buffers, so it cannot be called twice per frame). Run after the GUI's
		// endFrame(); may bake glyphs, so syncUiFontAtlases() must follow.
		void buildUiFrameList();
		ui::DrawList uiFrameList_;
		bool uiFrameListActive_ = false;

	public:
		// The input hand-off guards (docs/gui/04, "The camera hand-off" and
		// "Application shortcuts"). Public because an application's own shortcuts need
		// the same answer the camera does: while a TextBox has focus or a modal is up,
		// the GUI owns the keyboard, and a shortcut firing under a Save As dialog can
		// do real damage -- one consumer's "r" shortcut reloaded its whole scene as the
		// user typed a filename, discarding their unsaved work. Defined out-of-line in
		// VkAppUi.cpp -- inline bodies here would give every translation unit that
		// includes VkApp.h a reason to recompile whenever GuiContext's own
		// implementation (not just its interface) changes.
		bool uiWantsMouse() const;
		bool uiWantsKeyboard() const;
		// docs/gui/04-input-and-events.md, "Scroll wheel": narrower than uiWantsMouse() --
		// true only when something under the cursor will actually consume this wheel tick
		// (a panel with overflow to scroll, a widget that claims the wheel itself, or an
		// open popup), so hovering a panel with nothing to scroll doesn't also blind the
		// camera's zoom/dolly.
		bool uiWantsScroll() const;

	public:
		// Configure the GUI before init() brings it up -- same "must be called before
		// init(); has no effect afterward" convention as setMaxTextureCount(). Fields left
		// at GuiCreateInfo's own defaults keep VkApp's current behaviour: an empty
		// fontPath still resolves through findFontPath("Inter-Regular.ttf") rather than
		// being passed through to throw (see initUi()), and fontSize/theme/atlas size
		// keep GuiCreateInfo's normal defaults (14px, Theme::dark(), 512x512).
		//
		// GuiCreateInfo::fontSize is authoritative over GuiCreateInfo::theme.fontSize --
		// GuiContext's constructor overwrites the latter from the former, so setting only
		// fontSize (leaving theme at its default) is enough to resize both the baked
		// atlas and every widget's layout metrics consistently; there is no need to also
		// touch theme.fontSize by hand (see GuiCreateInfo::fontSize's own comment).
		void setGuiCreateInfo(const ui::GuiCreateInfo& info) { guiCreateInfo_ = info; }

		bool hasGui() const { return guiContext_ != nullptr; }
		ui::GuiContext& gui();   // asserts hasGui()

		// Uploads an RGBA8 pixel buffer (row-major, `width * height * 4` bytes, no
		// padding between rows) for use with the ui::Image widget (docs/gui/05-widgets.md,
		// "Image") -- returns a ui::TextureId to pass to Image's constructor or
		// setTextureId(). Requires hasGui(); throws if called before init() has brought
		// up the GUI, same as every other GUI-dependent call here.
		//
		// This is deliberately independent of the scene's own texture system
		// (createTextureFromPixels()/createSolidColorTexture(), textureDescriptorPool_,
		// above) rather than sharing it -- the UI backend's descriptor set is already its
		// own isolated pipeline (docs/gui/02-rendering.md's "one pipeline, one descriptor
		// set" goal), and coupling it to the scene's texture lifetime would mean a UI
		// image could be silently invalidated by whatever the scene-texture system is
		// doing with its own cache and descriptor pool, for no benefit an Image widget
		// actually needs. Interop with an existing scene render target (rather than a
		// fresh CPU-uploaded buffer) is tracked as a follow-up in docs/gui/ROADMAP.md, not
		// attempted here.
		ui::TextureId registerUiTexture(const std::uint8_t* rgbaPixels, uint32_t width, uint32_t height);
		// Safe to call with an id that is already unregistered, or that was never valid.
		void unregisterUiTexture(ui::TextureId id);

	private:
		ui::GuiCreateInfo guiCreateInfo_{};
#endif

	public:
		// GLFW_PRESS/GLFW_RELEASE for `key`, reported as RELEASE whenever the GUI owns
		// the keyboard (and when there is no window). This is what application shortcuts
		// should poll instead of glfwGetKey(): a key held while a text field has focus
		// reads as released, so a shortcut can neither fire while someone is typing nor
		// fire again on the way back out -- held/released edge tracking stays consistent
		// across the transition, which skipping the poll entirely would not give you.
		// Declared outside the LVG_WITH_UI block above: it exists (and simply never
		// defers to a GUI) in a -DLVG_BUILD_UI=OFF build too, where the rigged-animation
		// shortcuts in VkAppRigged.cpp still call it.
		int pollKey(int key) const;

	private:
		// Sync
		static constexpr int MAX_FRAMES_IN_FLIGHT = 2;
		std::vector<VkSemaphore> imageAvailableSemaphores_;
		std::vector<VkSemaphore> renderFinishedSemaphores_;
		VkSemaphore semImage{}, semRender{};

		std::vector<VkFence> inFlight_;
		size_t currentFrame_ = 0;

		// Descriptors / UBOs
		VkDescriptorSetLayout descriptorSetLayout_ = VK_NULL_HANDLE;
		VkDescriptorSetLayout textureSetLayout_ = VK_NULL_HANDLE;
		VkDescriptorSetLayout volumeSetLayout_ = VK_NULL_HANDLE;
		VkDescriptorPool descriptorPool_ = VK_NULL_HANDLE;
		VkDescriptorPool textureDescriptorPool_ = VK_NULL_HANDLE;
		std::vector<VkBuffer> uniformBuffers_;
		std::vector<VkDeviceMemory> uniformBuffersMemory_;
		std::vector<VkDescriptorSet> descriptorSets_;
		std::vector<void*> uniformBuffersMapped_;
		std::vector<detail::Buffer> lightingBuffers_;
		std::vector<void*> lightingBuffersMapped_;

		// Timing
		std::chrono::steady_clock::time_point tPrev;

		// Sphere scene data (buffers etc.)
		detail::Buffer vbo, ibo, instanceBuf;
		std::vector<detail::Buffer> ubos;

		// Mesh buffers
		VkBuffer vertexBuffer_ = VK_NULL_HANDLE;
		VkDeviceMemory vertexMemory_ = VK_NULL_HANDLE;

		VkBuffer indexBuffer_ = VK_NULL_HANDLE;
		VkDeviceMemory indexMemory_ = VK_NULL_HANDLE;
		uint32_t indexCount_ = 0;

		// Instance buffer (optional — comment out if you don't use instancing)
		VkBuffer instanceBuffer_ = VK_NULL_HANDLE;
		VkDeviceMemory instanceMemory_ = VK_NULL_HANDLE;
		uint32_t instanceCount_ = 0;

		// Performance optimization data structures
		std::vector<bool> dirtyObjects_; // Track which objects need updating
		bool instanceDataDirty_ = false; // Global dirty flag for instance data
		std::vector<std::optional<glm::mat4>> objectModelMatrixOverrides_;
		std::vector<lightGraphics::LightSource> lights_;
		std::vector<std::optional<glm::mat4>> lightTransformMatrixOverrides_;
		std::vector<detail::HandleSlot> lightSlots_;
		std::vector<std::uint32_t> freeLightSlots_;
		std::vector<std::uint32_t> lightSlotForIndex_;
		glm::vec3 ambientLight_{0.1f, 0.1f, 0.15f};
		// Populated by buildLightingBufferObject() (called once per frame, before
		// recordShadowPass() in the same frame — see drawFrame()) so recordShadowPass
		// can reuse each shadow-casting light's view-projection matrix instead of
		// recomputing it a second time. Indexed by light index, valid only for
		// entries a shadow-casting light actually wrote this frame; recordShadowPass
		// falls back to a direct call if an index isn't cached (e.g. out of range).
		mutable std::vector<glm::mat4> cachedShadowMatrices_;
		// Double-buffered (per-frame) instance buffers to avoid stalls
		detail::Buffer instanceBufs_[MAX_FRAMES_IN_FLIGHT]{};
		void* instanceBufferMappedPerFrame_[MAX_FRAMES_IN_FLIGHT]{}; // Persistently mapped per frame
		VkDeviceSize instanceBufferSizes_[MAX_FRAMES_IN_FLIGHT]{}; // Size per frame
		// Per-frame instance buffer layout, written during recordCommandBuffer() from
		// instanceDataCache_ (no per-pass rebuild):
		//   [0, N)      main flexible-shape pass: opaque groups, then overlay, then
		//               transparent objects (frustum-culled, so at most N in total);
		//   [N, N + S)  shadow casters (not culled; S <= N).
		// N = object count; the buffers are sized for 2N. The shadow range used to start
		// at 0 too, so the main pass overwrote it during recording and shadow draws read
		// the main pass's (culled, reordered) instances.
		// Scratch for the per-frame shape grouping, kept so the vectors' capacity is
		// reused instead of reallocated every frame.
		std::vector<std::vector<size_t>> shadowShapeGroupsScratch_;
		std::vector<std::vector<size_t>> mainShapeGroupsScratch_;
		std::vector<std::vector<size_t>> overlayShapeGroupsScratch_;
		std::vector<std::vector<size_t>> transparentShapeGroupsScratch_;
		std::vector<detail::Instance> instanceWriteScratch_;
		// False until updateInstanceDataOptimized() has rebuilt every object's cache entry
		// once after finalizeScene(): before it, setters do not mark objects dirty.
		bool instanceCacheBuiltSinceFinalize_ = false;
		// Set for every frame index whenever instanceDataCache_ changes, cleared only
		// for the one index updateInstanceDataOptimized() actually memcpy's into this
		// call -- see that function's own comment for why a global instanceDataDirty_
		// flag alone isn't enough: it would either skip syncing a sibling frame's
		// buffer entirely, or (the bug this replaced) write into that sibling's
		// buffer immediately, racing whatever still-in-flight command buffer might
		// still be reading it.
		bool instanceBufferNeedsSync_[MAX_FRAMES_IN_FLIGHT]{};
		std::vector<detail::Instance> instanceDataCache_; // Cache for instance data
		struct RiggedMeshRenderData
		{
			const RiggedMesh* mesh = nullptr;
			detail::Buffer vertexBuffers[MAX_FRAMES_IN_FLIGHT]{};
			detail::Buffer vertexUploadBuffers[MAX_FRAMES_IN_FLIGHT]{};
			void* vertexUploadMapped[MAX_FRAMES_IN_FLIGHT]{};
			detail::Buffer indexBuffer;
			std::vector<detail::Vertex> skinnedVertices;
			// Persistent scratch buffer for updateRiggedInstances() so it isn't
			// reallocated every mesh, every instance, every frame.
			std::vector<glm::mat4> finalBoneMatrices;
			// True once skinnedVertices holds a real skinned pose (as opposed to
			// being freshly resized/default-constructed) — lets updateRiggedInstances()
			// know it's safe to reuse skinnedVertices as-is when the instance's pose
			// hasn't changed since last frame, skipping the per-vertex skin blend.
			bool hasValidSkinnedVertices = false;
			// Per frame-in-flight index: whether that index's GPU vertex buffer still
			// needs a copy of the current skinnedVertices. Set for every index
			// whenever skinnedVertices actually changes, cleared only for the one
			// index updateRiggedInstances() actually uploads into this call -- same
			// shape as instanceBufferNeedsSync_ (see its own comment), except there's
			// no cross-frame race to fix here (this function only ever touches
			// [currentFrame_]'s own buffers already): this flag exists purely to skip
			// re-uploading a vertex buffer that hasn't changed, which otherwise
			// happens every single frame forever for a mesh that's never animated
			// (e.g. a static background mesh loaded via the rigged-object path) or
			// simply held in a static pose.
			//
			// Cleared only once a frame that rebuilt that index's buffer has been
			// submitted (markRiggedFrameSubmitted()): the copy or skinning dispatch is
			// recorded into the frame's own command buffer (recordRiggedUploads()), and
			// a command buffer recorded but never submitted (createCommandBuffers())
			// must not count.
			bool vertexBufferNeedsSync[MAX_FRAMES_IN_FLIGHT]{};
			uint32_t indexCount = 0;
			std::shared_ptr<detail::Texture> texture;
			// GPU skinning (rigged_skin.comp; RiggedInstanceRenderData::gpuSkinning):
			// the mesh's RiggedVertex data, uploaded once with its bone indices already
			// remapped through uniqueBoneIndex; one descriptor set per frame in flight
			// binding it, the instance's bone buffer for that frame and that frame's
			// vertexBuffers[] entry (the output).
			detail::Buffer skinSourceBuffer;
			VkDescriptorSet skinDescriptorSets[MAX_FRAMES_IN_FLIGHT]{};
			uint32_t vertexCount = 0;
			// Mesh bone i's entry in RiggedInstanceRenderData::uniqueBoneMatrices.
			std::vector<uint32_t> uniqueBoneIndex;
			// Bones rigged_skin.comp may read for this mesh this frame: the instance's
			// unique count, or 0 when the mesh is not skinned (no bones, or no pose).
			uint32_t skinBoneCount = 0;
		};
		// The mesh's own MeshTranslucency if set, else its texture's
		// hasTranslucentTexels. Read every frame, so an app can change a mesh's
		// setting after the object is added to the scene.
		static bool isTranslucentRiggedMesh(const RiggedMeshRenderData& meshData);
		struct RiggedInstanceRenderData
		{
			std::shared_ptr<RiggedObject> object;
				// The RiggedModel actually used to build `meshes` below, pinned at
				// registration time -- each RiggedMeshRenderData::mesh is a raw pointer
				// into this model's own mesh vector. object->getModel() can be
				// reassigned later (RiggedObject::setModel()/loadModel()), which would
				// otherwise free the model those raw pointers point into out from under
				// this instance; keeping our own shared_ptr here is what keeps them
				// valid for this instance's whole lifetime regardless of what `object`
				// does afterward.
				std::shared_ptr<RiggedModel> model;
			detail::Buffer instanceBuffers[MAX_FRAMES_IN_FLIGHT]{};
			detail::Buffer instanceUploadBuffers[MAX_FRAMES_IN_FLIGHT]{};
			void* instanceUploadMapped[MAX_FRAMES_IN_FLIGHT]{};
			glm::mat4 uprightCorrection = glm::mat4(1.0f);
			std::optional<glm::mat4> transformMatrixOverride;
			detail::RiggedSkinningBindCorrectionMode skinningCorrectionMode{};
			int activeAnimationIndex = -1;
			bool animationLoop = true;
			std::vector<RiggedMeshRenderData> meshes;
			// Last frame's bone transforms, so updateRiggedInstances() can skip
			// re-skinning entirely when a character's pose hasn't changed (e.g. a
			// held static pose) instead of re-blending every vertex every frame.
			std::vector<glm::mat4> lastBoneTransforms;
			bool hasLastBoneTransforms = false;
			// True: vertices are skinned on the GPU by rigged_skin.comp, and only the
			// final bone matrices travel from the CPU (boneBuffers, persistently
			// mapped, one per frame in flight). False: the CPU blends every vertex and
			// uploads it through RiggedMeshRenderData::vertexUploadBuffers.
			bool gpuSkinning = false;
			// Distinct final bone matrices across all of this instance's meshes. Meshes
			// usually share one skeleton and bind pose (Worker.fbx: 12 meshes reference 744
			// mesh bones, all from 85 skeleton bones), so each distinct matrix is built once
			// per frame from a representative mesh bone. Two mesh bones share an entry only
			// when every input buildRiggedFinalBoneMatrix() reads differs in neither (same
			// skeleton bone, bit-identical offset and mesh bind matrices), so the shared
			// result is exactly what each would have produced.
			struct UniqueBone
			{
				const RiggedMesh* mesh = nullptr;
				const Bone* bone = nullptr;
			};
			std::vector<UniqueBone> uniqueBones;
			std::vector<glm::mat4> uniqueBoneMatrices;
			// The memory every buffer of this instance is bound into (one device-local and
			// one host-visible allocation; see createRiggedInstanceBuffers()). The buffers'
			// own Buffer::memory is then VK_NULL_HANDLE. Both stay VK_NULL_HANDLE if the
			// fallback of one allocation per buffer was needed.
			VkDeviceMemory deviceMemory = VK_NULL_HANDLE;
			VkDeviceMemory hostMemory = VK_NULL_HANDLE;
			detail::Buffer boneBuffers[MAX_FRAMES_IN_FLIGHT]{};
			void* boneMapped[MAX_FRAMES_IN_FLIGHT]{};
			VkDescriptorPool skinDescriptorPool = VK_NULL_HANDLE;
		};
		std::vector<RiggedInstanceRenderData> riggedInstances_;
		// Skinning correction mode chosen for each RiggedModel at its first registration
		// (see addRiggedObject()); entries whose model has gone are dropped on the next add.
		struct ModelSkinningMode
		{
			std::weak_ptr<RiggedModel> model;
			detail::RiggedSkinningBindCorrectionMode mode{};
		};
		std::unordered_map<const RiggedModel*, ModelSkinningMode> skinningModeByModel_;
		std::vector<detail::HandleSlot> riggedObjectSlots_;
		std::vector<std::uint32_t> freeRiggedObjectSlots_;
		std::vector<std::uint32_t> riggedObjectSlotForIndex_;
		std::unordered_map<std::string, std::shared_ptr<detail::Texture>> textureCache_;
		std::shared_ptr<detail::Texture> defaultTexture_;

		struct CustomMeshResource
		{
			std::uint32_t generation = 1;
			bool alive = false;
			bool dynamic = false;
			std::size_t maximumVertexCount = 0;
			std::size_t maximumIndexCount = 0;
			detail::Buffer vertexBuffer;
			detail::Buffer indexBuffer;
			std::uint32_t vertexCount = 0;
			std::uint32_t indexCount = 0;
		};

		struct MaterialResource
		{
			std::uint32_t generation = 1;
			bool alive = false;
			MaterialDescription description;
			VkPipeline pipeline = VK_NULL_HANDLE;
			VkPipelineLayout layout = VK_NULL_HANDLE;
			// 3.4: descriptor set 1 (textured materials only; owned by the Texture2D side table).
			VkDescriptorSet textureSet = VK_NULL_HANDLE;
			// 3.13: ShaderProgramDescription::shadowVertexShader's depth-only pipeline (null when none, or while the shadow pass does not exist).
			VkPipeline shadowPipeline = VK_NULL_HANDLE;
			VkPipelineLayout shadowLayout = VK_NULL_HANDLE;
		};

		struct ScreenTextResource
		{
			std::uint32_t generation = 1;
			bool alive = false;
			ScreenTextDescription description;
			MeshHandle mesh;
			// True = drawn from the GUI font atlas each frame (buildUiFrameList()); no mesh.
			bool atlas = false;
		};

		struct Texture3DResource
		{
			std::uint32_t generation = 1;
			bool alive = false;
			Texture3DDescription description;
			VkImage image = VK_NULL_HANDLE;
			VkDeviceMemory memory = VK_NULL_HANDLE;
			VkImageView view = VK_NULL_HANDLE;
			VkSampler sampler = VK_NULL_HANDLE;
		};

		struct TransferFunctionResource
		{
			std::uint32_t generation = 1;
			bool alive = false;
			std::vector<TransferFunctionPoint> points;
			std::shared_ptr<detail::Texture> texture;
		};

		struct VolumeResource
		{
			std::uint32_t generation = 1;
			bool alive = false;
			bool visible = false;
			VolumeRenderDescription description;
			MeshHandle proxyMesh;
			VkDescriptorSet descriptor = VK_NULL_HANDLE;
			DrawOptions drawOptions{RenderLayer::Overlay, 0.0f};
			std::uint64_t submissionIndex = 0;
		};

		struct MeshDrawRequest
		{
			MeshHandle mesh;
			MaterialHandle material;
			Transform transform;
			DrawOptions drawOptions;
			std::uint64_t submissionIndex = 0;
		};

		enum class OrderedDrawKind
		{
			Mesh,
			Volume
		};

		struct OrderedDrawResource
		{
			OrderedDrawKind kind = OrderedDrawKind::Mesh;
			std::size_t index = 0;
		};

		std::vector<CustomMeshResource> customMeshes_;
		std::vector<std::uint32_t> freeCustomMeshes_;
		std::vector<MaterialResource> materials_;
		std::vector<std::uint32_t> freeMaterials_;
		std::vector<ScreenTextResource> screenTexts_;
		std::vector<std::uint32_t> freeScreenTexts_;
		MaterialHandle screenTextMaterial_;
		std::vector<Texture3DResource> textures3D_;
		std::vector<std::uint32_t> freeTextures3D_;
		std::vector<TransferFunctionResource> transferFunctions_;
		std::vector<std::uint32_t> freeTransferFunctions_;
		std::vector<VolumeResource> volumes_;
		std::vector<std::uint32_t> freeVolumes_;
		std::vector<MeshDrawRequest> meshDrawRequests_;
		VkPipeline volumePipeline_ = VK_NULL_HANDLE;
		VkPipelineLayout volumePipelineLayout_ = VK_NULL_HANDLE;
		std::vector<OrderedDrawResource> orderedDrawResources_;
		std::uint64_t nextDrawSubmissionIndex_ = 1;

	private:
		void logMessage(LogLevel level, const std::string& message) const;
		glm::vec3 camForward() const;
		void make_sphere(float r, int stacks, int slices,
							std::vector<detail::Vertex>& verts, std::vector<uint32_t>& idx);
		// Pointer-returning overloads for procedural geometry
		detail::MeshPtr make_sphere(float r, int stacks, int slices);
		void make_cone(float radius, float height, int slices,
					std::vector<detail::Vertex>& verts, std::vector<uint32_t>& idx);
		detail::MeshPtr make_cone(float radius, float height, int slices);
		void makeCapsule(float radius, float halfHeight, int slices, int stacks,
							std::vector<detail::Vertex>& verts, std::vector<uint32_t>& idx);
		detail::MeshPtr makeCapsule(float radius, float halfHeight, int slices, int stacks);
			void makeLine(glm::vec3 const &a, glm::vec3 const &b, std::vector<detail::Vertex> &verts, std::vector<uint32_t> &idx);
			detail::MeshPtr makeLine(glm::vec3 const &a, glm::vec3 const &b);

			void makeHexahedral(float size,
								std::vector<detail::Vertex>& verts, std::vector<uint32_t>& idx);
			void makeHexahedral(const glm::vec3& size,
								std::vector<detail::Vertex>& verts, std::vector<uint32_t>& idx);
			detail::MeshPtr makeHexahedral(float size);
			detail::MeshPtr makeHexahedral(const glm::vec3& size);

			void make_cylinder(float radius, float height, int slices,
							std::vector<detail::Vertex>& verts, std::vector<uint32_t>& idx);

		// Performance optimization methods
		void markObjectDirty(size_t index);
		void markLightingDirty();
		lightGraphics::LightSource lightForUpload(size_t index) const;
		glm::mat4 shadowMatrixForLight(size_t index) const;
		glm::vec3 shadowSceneCenter() const;
		detail::LightingBufferObject buildLightingBufferObject() const;
		void updateInstanceDataOptimized();
		void ensureInstanceBufferSizeForFrame(uint32_t frameIndex, VkDeviceSize requiredSize);
		detail::Instance makeInstanceForObject(size_t index) const;
		// The same, with the object's render flags already looked up (the lookup takes a
		// global mutex, so loops over many objects fetch AppExtras once instead).
		detail::Instance makeInstanceForObject(size_t index, const detail::ObjectRenderFlags& flags) const;
		// instanceDataCache_[index] -- current for every object once
		// updateInstanceDataOptimized() has run this frame -- or, if the cache has not
		// caught up (it always has during recordCommandBuffer()), a fresh build.
		detail::Instance cachedInstanceForObject(size_t index) const;
		// Writes the cached instances of objectIndices, in order, to instances
		// [firstInstance, firstInstance + size) of currentFrame_'s instance buffer.
		void writeCachedInstances(uint32_t firstInstance, const std::vector<size_t>& objectIndices);
		void clearObjectModelMatrixOverrideInternal(size_t index);

		// Shared bookkeeping for the generation-checked handle indirection tables
		// (objectSlots_/lightSlots_/riggedObjectSlots_). Each table maps a handle
		// to the current position of its entry within a dense, compacting vector.
		static std::uint32_t allocateHandleSlot(std::vector<detail::HandleSlot>& slots,
		                                        std::vector<std::uint32_t>& freeSlots,
		                                        std::uint32_t currentIndex);
		static void releaseHandleSlot(std::vector<detail::HandleSlot>& slots,
		                              std::vector<std::uint32_t>& freeSlots,
		                              std::uint32_t slot);
		static void reindexHandleSlotsFrom(std::vector<detail::HandleSlot>& slots,
		                                   const std::vector<std::uint32_t>& slotForIndex,
		                                   std::size_t startIndex);
		static bool isHandleSlotValid(const std::vector<detail::HandleSlot>& slots,
		                              std::uint32_t index,
		                              std::uint32_t generation) noexcept;
		static std::size_t resolveHandleSlot(const std::vector<detail::HandleSlot>& slots,
		                                     std::uint32_t index,
		                                     std::uint32_t generation,
		                                     const char* what);
		void updateRiggedInstances();
		// Records this frame's rigged uploads/skinning dispatches into cmd (outside
		// any render pass, before the shadow pass); see vertexBufferNeedsSync.
		void recordRiggedUploads(VkCommandBuffer cmd);
		void markRiggedFrameSubmitted(uint32_t frameIndex);
		// Creates the skinning compute pipeline on first use; false (CPU skinning)
		// when the graphics queue has no compute, the shader is missing, or
		// LIGHT_VULKAN_GRAPHICS_SKINNING_DEVICE=cpu.
		bool ensureSkinningPipeline();
		void destroySkinningPipeline();
		void destroyRiggedInstance(RiggedInstanceRenderData& instance);
		void destroyRiggedInstances();
		detail::MeshPtr make_cylinder(float radius, float height, int slices);
		void makeArrow(float shaftRadius, float shaftLength, float headRadius, float headLength, int slices,
					std::vector<detail::Vertex>& verts, std::vector<uint32_t>& idx);
		detail::MeshPtr makeArrow(float shaftRadius, float shaftLength, float headRadius, float headLength, int slices);
		// GLFW callbacks
		static void framebufferResizeCallback(GLFWwindow* window, int width, int height);
		static void mouseButtonCallback(GLFWwindow* window, int button, int action, int mods);
		static void cursorPosCallback(GLFWwindow* window, double xpos, double ypos);
		static void scrollCallback(GLFWwindow* window, double xoffset, double yoffset);

		// App handlers
		void onFramebufferResize(int width, int height);
		void onMouseButton(int button, int action, int mods);
		void onCursorPos(double xpos, double ypos);
		void onScroll(double xoffset, double yoffset);

		// Lifecycle helpers
		void createWindow(int w, int h, const char* title);
		void initVulkan();
		void setupDebugMessenger();
		void mainLoop();

		// Vulkan creation chain
		void createInstance();
		void createSurface();
		void pickPhysicalDevice();
		void createLogicalDevice();
		void createSwapChain();
		void createImageViews();
		void createRenderPass();
		void createShadowRenderPass();
		void createDescriptorSetLayout();
		void createGraphicsPipeline();
		void createShadowPipeline();
		void createOriginalSpherePipeline();
		void createFlexibleShapePipeline();
		void createRiggedPipeline();
		void createWireframePipeline();
		void createUnlitPipeline();
		void createLinePipeline();
		void createVolumePipeline();
		void createCommandPool();
		void createDepthResources();
		void createShadowResources();
		// Post-processing (VkAppPostProcess.cpp): the scene colour target before the framebuffers, the passes after them.
		void createPostSceneTargets();
		void createPostPasses();
		void destroyPostResources();
		void recordPostProcess(VkCommandBuffer cmd, uint32_t imageIndex);
		VkRenderPass uiRenderPass() const;
		bool texture2DBinding(Texture2DHandle handle, VkImageView& view, VkSampler& sampler);
		void createFramebuffers();
		void createUniformBuffers();
		void createDescriptorPool();
		void createDescriptorSets();
		void createCommandBuffers();
		void createSyncObjects();
		// renderFinishedSemaphores_, one per swapchain image (see the definition).
		void createRenderFinishedSemaphores();
		void destroyRenderFinishedSemaphores();

		// Scene creation hooks
		void createSceneResources();

		// Teardown swapchain dependent
		void cleanupSwapChain();

		// Rebuild swapchain
		void recreateSwapChain();
		// The size the swapchain would have if it were created now, in pixels.
		VkExtent2D currentSurfaceExtent();
		// Logs (LVG_CONSOLE_OUTPUT) why the swapchain is rebuilt: the first few, then
		// every 100th, so a rebuild on every frame shows in the log without flooding it.
		void noteSwapchainRebuild(const char* reason);

		// Per-frame
		void updateCameraFromKeyboard(float dtSeconds);
		// Places camera_ on the orbit (position and yaw/pitch); see the orbit API comment.
		void syncCameraToOrbit();
		// Frame capture (VkAppCapture.cpp), serving requestFrameCapture(): prepare before
		// recording the frame, record into its command buffer after the main render pass,
		// finish (wait for the frame's fence, deliver) after it is submitted.
		void prepareFrameCapture(uint32_t imageIndex);
		void recordFrameCapture(VkCommandBuffer cmd, uint32_t imageIndex);
		void finishFrameCapture(VkFence frameFence);
		void handleRiggedAnimationInput();
		void updateUniformBuffer(uint32_t imageIndex);
		void updateLightingBuffer(uint32_t imageIndex);
		void recordShadowPass(VkCommandBuffer cmd);
		void recordCommandBuffer(VkCommandBuffer cmd, uint32_t imageIndex);
		void drawFrame();

		// Depth helpers
		VkFormat findSupportedFormat(const std::vector<VkFormat>& candidates, VkImageTiling tiling, VkFormatFeatureFlags features);
		VkFormat findDepthFormat();
		VkFormat findShadowDepthFormat();
		bool hasStencilComponent(VkFormat format);

		// Image helpers
		void createImage(uint32_t width, uint32_t height, VkFormat format, VkImageTiling tiling,
			VkImageUsageFlags usage, VkMemoryPropertyFlags properties, VkImage& image, VkDeviceMemory& imageMemory,
			VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT);

		VkImageView createImageView(VkImage image, VkFormat format, VkImageAspectFlags aspectMask);
		void copyBufferToImage(VkBuffer buffer, VkImage image, uint32_t width, uint32_t height);
		void copyBufferToImage3D(
			VkBuffer buffer,
			VkImage image,
			std::uint32_t width,
			std::uint32_t height,
			std::uint32_t depth);

		// One-shot command helpers. These record into the open upload batch rather than
		// submitting and waiting per call: endSingleTimeCommands() returns at once, and
		// the batch is submitted by flushUploads() -- from drawFrame() just before the
		// frame (same queue, so the frame sees the uploads), or earlier once it is large.
		// Never wait on the GPU here; nothing recorded this way may be read back on the
		// host without flushUploads(true) first.
		VkCommandBuffer beginSingleTimeCommands();
		void endSingleTimeCommands(VkCommandBuffer cmd);

		// One buffer to create inside createBuffersInOneAllocation(). `mapped`, if given,
		// receives the buffer's persistent host pointer (host-visible memory only).
		struct BufferRequest
		{
			detail::Buffer* buffer = nullptr;
			VkDeviceSize size = 0;
			VkBufferUsageFlags usage = 0;
			void** mapped = nullptr;
		};
		// Creates every requested buffer and binds them all into one allocation of
		// `properties` memory, which it returns (and, for host-visible memory, maps once,
		// filling each request's `mapped`). The buffers' own Buffer::memory stays
		// VK_NULL_HANDLE: free the returned allocation after destroying them. If no single
		// memory type suits every buffer, falls back to one allocation per buffer (each
		// Buffer then owns its memory, as from createBuffer()) and returns VK_NULL_HANDLE.
		// Allocations are slow and their number is limited (often to 4096), so objects
		// made of many buffers should use this rather than createBuffer() per buffer.
		VkDeviceMemory createBuffersInOneAllocation(const std::vector<BufferRequest>& requests,
		                                            VkMemoryPropertyFlags properties);
		// All of a rigged instance's GPU buffers, in two allocations, with the initial
		// index and skin-source data uploaded through one staging buffer.
		void createRiggedInstanceBuffers(RiggedInstanceRenderData& instance);

		// ---- Upload batching and deferred destruction (VkAppBuffer.cpp) ----
		// Submits the open upload batch (with its own fence); waitForCompletion also waits
		// for it and destroys whatever that makes safe.
		void flushUploads(bool waitForCompletion);
		// Runs `destroy` once every submission made so far has completed, so the GPU can
		// no longer be using what it destroys. Replaces vkDeviceWaitIdle() before
		// destroying a resource that frames in flight or pending uploads may reference.
		void retire(std::function<void()> destroy);
		// 3.4 helpers (state lives in side tables, see VkAppTexture2D.cpp / VkAppCompute.cpp).
		VkDescriptorSet createMaterialTextureSet(const MaterialDescription& description);
		void freeMaterialTextureSet(VkDescriptorSet set);
		VkDescriptorSetLayout materialTextureSetLayout();
		void destroyTexture2DResources();
		Texture2DHandle createTexture2DStorage(const Texture2DDescription& description);
		void uploadTexture2DChain(Texture2DHandle handle, const std::vector<std::vector<std::uint8_t>>& chain);
		void destroyComputeResources();
		// True while recorded or submitted uploads may still reference a resource being
		// destroyed: destroyBuffer()/destroyTexture() then defer through retire().
		bool uploadsMayReferenceResources() const;
		// Destroys every retired resource that is now safe (polls the upload fences).
		void collectRetired();
		// The device is idle: destroys everything retired and frees finished uploads.
		void drainRetired();
		struct RetiredResource
		{
			std::uint64_t safeAfterSerial = 0;
			std::function<void()> destroy;
		};
		struct InFlightUpload
		{
			VkCommandBuffer cmd = VK_NULL_HANDLE;
			VkFence fence = VK_NULL_HANDLE;
			std::uint64_t serial = 0;
		};
		VkCommandBuffer uploadCmd_ = VK_NULL_HANDLE;
		std::size_t uploadCommandCount_ = 0;
		std::vector<InFlightUpload> uploadsInFlight_;
		std::deque<RetiredResource> retired_;
		// Every tracked queue submission (upload batches and frames) gets the next serial.
		// A fence signal guarantees all earlier submissions on the queue have completed,
		// so once a submission with serial S is known complete, so is everything <= S.
		std::uint64_t submitSerial_ = 0;
		std::uint64_t completedSerial_ = 0;
		std::uint64_t frameSubmitSerial_[MAX_FRAMES_IN_FLIGHT]{};

		// Layout transition
		void transitionImageLayout(VkImage image, VkFormat format, VkImageLayout oldLayout, VkImageLayout newLayout);

		// Utilities
		uint32_t findMemoryType(uint32_t typeFilter, VkMemoryPropertyFlags props);
		std::vector<char> readFile(const std::string& path);
		std::string findShaderPath(const std::string& shaderName);

		// Geometry generation
		void make_cube(std::vector<detail::Vertex>& verts, std::vector<uint32_t>& idx);
		detail::MeshPtr make_cube();
		void make_arrow(float headRadius, float headLength, float shaftRadius, float shaftLength, int slices, std::vector<detail::Vertex>& verts, std::vector<uint32_t>& idx);
		detail::MeshPtr make_arrow(float headRadius, float headLength, float shaftRadius, float shaftLength, int slices);
		void make_line(std::vector<detail::Vertex>& verts, std::vector<uint32_t>& idx);
		detail::MeshPtr make_line();
		detail::MeshPtr make_line(const glm::vec3& a, const glm::vec3& b);
		void make_hexahedral(std::vector<detail::Vertex>& verts, std::vector<uint32_t>& idx); // unit box
		void make_hexahedral(const glm::vec3& size, std::vector<detail::Vertex>& verts, std::vector<uint32_t>& idx); // axis-aligned box with varying x/y/z
		detail::MeshPtr make_hexahedral(float size);
		detail::MeshPtr make_hexahedral(const glm::vec3& size);
		void generateAllShapeGeometry(std::vector<detail::Vertex>& allVertices, std::vector<uint32_t>& allIndices);
		void storeShapeGeometryOffsets();

		void createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags props, detail::Buffer& out);
		void copyBuffer(VkBuffer src, VkBuffer dst, VkDeviceSize size);


		void createBufferRaw(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags properties,
							VkBuffer& buffer, VkDeviceMemory& memory);

		void populateDebugMessengerCreateInfo(VkDebugUtilsMessengerCreateInfoEXT& createInfo) const;
		void logSelectedPhysicalDeviceInfo(VkPhysicalDevice device) const;
		bool validateRiggedMesh(const RiggedMesh& mesh) const;
		static VKAPI_ATTR VkBool32 VKAPI_CALL debugUtilsMessengerCallback(
		    VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
		    VkDebugUtilsMessageTypeFlagsEXT messageTypes,
		    const VkDebugUtilsMessengerCallbackDataEXT* callbackData,
		    void* userData);

		void destroyBuffer(VkDevice device, detail::Buffer& buf);
		void createTextureDescriptorPool();
		void destroyTextureResources();
		std::shared_ptr<detail::Texture> createTextureFromPixels(
			const void* pixels,
			uint32_t width,
			uint32_t height,
			VkSamplerAddressMode addressMode = VK_SAMPLER_ADDRESS_MODE_REPEAT);
		std::shared_ptr<detail::Texture> createSolidColorTexture(uint8_t r, uint8_t g, uint8_t b, uint8_t a);
		std::shared_ptr<detail::Texture> getOrCreateSolidColorTexture(const glm::vec4& color);
		std::shared_ptr<detail::Texture> createTextureFromFile(const std::string& path);
		std::shared_ptr<detail::Texture> createTextureFromEmbedded(const EmbeddedTextureData& source, const std::string& cacheKey);
		std::shared_ptr<detail::Texture> getOrCreateTexture(const std::string& path);
		void destroyTexture(detail::Texture& texture);
		MaterialHandle getOrCreateScreenTextMaterial();
		void updateScreenTextMesh(ScreenTextResource& resource);
		void rebuildScreenTextMeshes();
		void destroyCustomResources();
		void rebuildCustomPipelines();
		void advancePreviousVertices(); // 3.12: once per drawn frame, before recording (VkAppVolume.cpp)
		// 3.13: the shadow-pass pipeline of a material with a shadowVertexShader (null if the shadow pass does not exist yet).
		VkPipeline createMaterialShadowPipeline(const MaterialDescription& description, VkPipelineLayout shadowLayout);
		VkPipeline createMaterialPipeline(
			const MaterialDescription& description,
			VkPipelineLayout layout);
		void createVolumeDescriptor(VolumeResource& volume);
		Texture3DHandle createTexture3DInternal(
			const Texture3DDescription& description,
			const void* data,
			std::size_t byteSize);
		void rebuildOrderedDrawResources();
		// onlyOverlayAndAbove selects which half of orderedDrawResources_ (already
		// sorted by RenderLayer ordinal, see rebuildOrderedDrawResources()) to
		// draw: false draws everything below RenderLayer::Overlay, true draws
		// RenderLayer::Overlay and above. recordCommandBuffer() calls this twice
		// around the ragdoll/collision-capsule debug overlay's own draw (see its
		// own comment) so RenderLayer::Overlay resources like ScreenText -- whose
		// whole point is staying visible over everything, the debug overlay
		// included -- aren't drawn before it and then covered by it, while
		// resources below that layer (regular custom meshes, volumes) still draw
		// before the debug overlay's depth-clear, so they keep testing against
		// the opaque scene's real depth.
		void drawOrderedCustomResources(
			VkCommandBuffer commandBuffer,
			std::uint32_t imageIndex,
			bool onlyOverlayAndAbove);
		void drawCustomMeshRequest(
			VkCommandBuffer commandBuffer,
			std::uint32_t imageIndex,
			const MeshDrawRequest& request);
		void drawVolumeResource(
			VkCommandBuffer commandBuffer,
			std::uint32_t imageIndex,
			const VolumeResource& volume);
		// Volumes stopping at solid surfaces (VkAppSceneDepth.cpp, include/internal/VkAppSceneDepth.h).
		bool sceneDepthFormatSupported();
		void createSceneDepthResources();
		void destroySceneDepthResources(bool everything);
		VkRenderPass beginSceneDepthFrame();
		void splitForSceneDepth(VkCommandBuffer commandBuffer, std::uint32_t imageIndex);
		void finishSceneDepthFrame(VkCommandBuffer commandBuffer, std::uint32_t imageIndex);
		bool volumeStopsAtSceneDepth(const VolumeResource& volume) const;
		VkDescriptorSetLayout sceneDepthSetLayout();
		VkDescriptorSet sceneDepthDescriptor();


		std::vector<detail::Buffer> uniformBuffers2_;          // using Buffer struct
		// Track which fence is using each swapchain image to avoid double-submit
		std::vector<VkFence> imagesInFlight_;

		std::vector<lightGraphics::pObject> _objects_;
		std::vector<detail::HandleSlot> objectSlots_;
		std::vector<std::uint32_t> freeObjectSlots_;
		std::vector<std::uint32_t> objectSlotForIndex_;
		std::unique_ptr<SceneGraph> sceneGraph_;

		// See addDebugOverlayNameSubstring().
		std::unordered_set<std::string> debugOverlayNameSubstrings_;
		bool isDebugOverlayObjectName(const std::string& name) const;

		// Physics update callback
		std::function<void(float)> updateCallback_;

		// Shape geometry offsets and counts
		struct ShapeGeometry {
			uint32_t vertexOffset;
			uint32_t vertexCount;
			uint32_t indexOffset;
			uint32_t indexCount;
			// Local-space bounding-sphere radius (distance from the origin to the
			// farthest vertex of this shape's reference mesh, e.g. 0.5 for the unit
			// sphere) -- computed once in storeShapeGeometryOffsets() from the actual
			// generated vertices, not hand-derived per shape, so it tracks the real
			// geometry if that generation ever changes. Used by the frustum-culling
			// check in recordCommandBuffer(): worldRadius = boundingRadius * (the
			// object's largest scale-matrix column length), see that check's own
			// comment for why the column-length bound is safe for a rotated/non-
			// uniformly-scaled instance.
			float boundingRadius = 0.0f;
		};
		std::vector<ShapeGeometry> shapeGeometries_;
	};
} // namespace lightGraphics
