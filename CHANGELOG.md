# Changelog

All notable changes to this project will be documented in this file.

The format is based on Keep a Changelog, and the project follows semantic versioning for public releases.

## Unreleased

### Mesh materials lit by the scene
- `ShaderSelection::SceneLit`: a mesh material lit by `addLight()` and ambient light and receiving their shadows, as shape objects are, in place
  of the fixed light of `VertexColorLit` and `Textured`. `textures[0]` is optional, `parameters.xy` tiles it and `parameters2.x` is the
  roughness. Meshes cast shadows with `DrawOptions::castsShadow`, as before. Existing materials draw as they did. Feature macro
  `LVG_HAS_SCENE_LIT`; the new enumerator is last, so no value or layout changed. New shaders `scene_lit_mesh.vert` and `.frag`.
- Checked against the closed form of its lighting by `scene_lit_integration_test`.

### Shape objects can be left out of the shadow maps
- `VkApp::setObjectCastsShadow(index, false)` (default `true`, so nothing changes for existing code) keeps a shape object, such as a guide
  line or a measurement marker, from casting shadows. It still receives them. Feature macro `LVG_HAS_OBJECT_SHADOW_FLAG`. No class or
  struct layout changed.

### Volumes stop at solid surfaces
- A volume's ray march now ends at the opaque scene drawn before it, so a mesh inside or behind a fog is covered only by the fog in
  front of it (it used to be covered by all of it). On by default for volumes below `RenderLayer::Overlay`; `VkApp::setVolumeDepthOcclusion(volume, false)`
  restores the old drawing for one volume, `volumeDepthOcclusion` reads it back and `volumeDepthOcclusionSupported()` says whether the device
  can copy and sample its depth format (if not, no volume stops). Feature macro `LVG_HAS_VOLUME_DEPTH_OCCLUSION`.
- How: in a frame with such a volume the scene pass is ended before the first one, the depth is copied into a sampled image and the pass
  goes on in a second render pass; both are compatible with the scene pass (the same attachments and, from `detail::scenePassDependencies`,
  the same dependencies), so framebuffers and pipelines are shared. Frames without one are recorded exactly as before. The depth image
  gains `TRANSFER_SRC` usage where the format allows it.
- The volume pipeline layout gains descriptor set 2 (the scene depth, `sampler2D`); `volume_raymarch.vert` passes the view-space position
  and the projection's depth and w rows, and `volume_raymarch.frag` stops each style at the surface (the cut sample counts for its part in
  front). No class or struct layout changed: the state lives in a side table (`include/internal/VkAppSceneDepth.h`).
- Checked by `volume_depth_occlusion_integration_test` (closed form of a uniform fog in front of and around an opaque square, with
  the setting on and off, a stretched volume and a post-process chain), with validation layers clean on lavapipe.

### Levels of detail in bricked volumes
- `createBrickedTexture(description, levels)` with per-level `uploadBricks` / `evictBricks` / `isBrickResident` /
  `brickGrid`: up to eight levels share one atlas and each sample uses the finest resident brick covering it.
  Feature macro `LVG_HAS_BRICK_LEVELS`. Existing calls act on level 0; no class or struct layout changed.

### Volume transforms
- `VkApp::setVolumeTransform(volume, localToWorld)` draws a volume rotated, mirrored, sheared or moved. The clip plane
  stays in world space. Feature macro `LVG_HAS_VOLUME_TRANSFORM`. No class layout, descriptor or push-constant change;
  `volume_raymarch.vert` now takes texture coordinates from the normal attribute of the proxy cube.
  Checked by `volume_transform_integration_test`.

### macOS groundwork: Vulkan portability (MoltenVK)
- `VkApp` and the splash screen enable `VK_KHR_portability_enumeration` and set `VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR`
  when the loader offers it. Since loader 1.3.216 MoltenVK is not enumerated without both, so on macOS no GPU was found.
- A device that advertises `VK_KHR_portability_subset` now has it enabled at device creation, as the specification requires.
  The splash screen (a Vulkan 1.0 instance) also enables `VK_KHR_get_physical_device_properties2` in that case.
- Portability devices are scored 10000 lower, so a fully conformant GPU is always chosen when one exists: device selection
  on Linux and Windows is unchanged. Decisions live in `include/internal/VkAppPortability.h`, tested by `portability_test`
  without a GPU. No public header or class layout changed (ABI-compatible).
- Not yet built or run on a Mac: app bundling, MoltenVK packaging and Retina scaling remain to be verified there.

### 3.13: a vertex shader for the shadow pass
- `ShaderProgramDescription::shadowVertexShader` (`CustomTextured` only; anything else with it set throws `std::invalid_argument`): a mesh drawn with that
  material and `DrawOptions::castsShadow` is drawn into the shadow maps with this shader instead of the plain position-only one, so the shadow follows what the
  material's own vertex shader does (displacement from a height map, wind, a pose). Inputs: `MeshVertex` at locations 0 to 3; vertex push constants
  `mat4 lightViewProj` then `mat4 model`; set 1 = the material's textures (set 0 is not bound); depth only, no culling, the same bias as the other casters.
  Empty (the default) keeps the old behaviour exactly. The pipeline is built with the material, rebuilt with the other custom pipelines, and freed with it.
- Checked by `scene_shadow_hook_integration_test`: two casters whose camera view is clipped away, one with a shadow shader that shifts it 1.5 sideways; its shadow
  on a wall (read from a frame capture) is where the shader put it, the plain caster's is where the mesh is, and the original place stays lit. Validation layers
  (synchronisation included) clean.

### 3.12: scene velocity (per-object motion vectors)
- `VkApp::setSceneVelocity(bool)` / `sceneVelocityActive()` and `PostInputKind::SceneVelocity`: with a post-process chain the scene pass gets a second
  colour attachment (RG16F, cleared to 0) that custom materials write their screen-space velocity into (`layout(location = 1) out vec2` in the
  fragment shader, found by reading the SPIR-V) and the chain reads. Vertex shaders can declare `layout(location = 8) in vec3 inPreviousPosition`: the
  vertex's position in the previous frame (static meshes: the current one; dynamic meshes: what the last drawn frame had, kept in a side buffer by
  `updateDynamicMesh` / once per drawn frame). Details in `docs/post_processing.md`.
- How: the scene pass, the split scene-depth passes and the framebuffers get a third attachment when it is on; the six built-in scene pipelines and every
  material pipeline get a second blend attachment (no blending, write mask 0 unless the material writes velocity); the device is created with
  `independentBlend` where available (the call throws where it is not). The state lives in the post-process side table; no class or struct layout
  changed. With velocity off nothing changes.
- Checked by `scene_velocity_integration_test` (a still mesh, a moved dynamic mesh, twice the distance, two updates between frames, and the settle
  after), with validation layers (synchronisation included) clean.

### 3.11.1: the UI is told about the new render pass before it is recorded
- `recreateSwapChain()` recorded the command buffers (which record the UI) before `UiRenderer::onRenderPassRecreated`, so after a render-pass change
  (turning a post-process chain on or off, a resize) the UI's old pipelines were bound in a pass with different attachments:
  `VUID-vkCmdDrawIndexed-renderPass-02684` from the Khronos validation layer (found by running SoundMaterials under it). The notification now comes first.

### 3.11: material textures in the vertex stage
- The material texture bindings (descriptor set 1, bindings 0-15) are visible to the vertex stage as well as the fragment stage, so a `CustomTextured` vertex
  shader can sample them: displacement from a height map, a parameter table read with `texelFetch`. Nothing changes for shaders that do not: the same
  bindings, the same sampler objects, no new API. (The built-in shaders and the shadow pass do not sample them in the vertex stage.)
- A shader that samples in the vertex stage can only use what the device allows there (`maxPerStageDescriptorSamplers` is far above 16 on every desktop GPU).

### 3.10: post-process history
- `PostProcessPass::keepHistory` and `PostInputKind::PassHistory` (`PostProcess.h`, `docs/post_processing.md`): a pass can keep its output of the previous frame
  as an input of any pass (itself included), for temporal anti-aliasing, accumulation and the like. The pass gets two targets that swap every frame; the
  history is transparent black (alpha 0) until the first frame has been drawn and after the swapchain or the chain is recreated.
  `VkApp::postProcessFrame()` counts the frames the chain has drawn, so an application can keep per-frame state (such as the previous camera) in step with it.
- Not changed for chains without `keepHistory`: same targets, same descriptor sets.

### 3.9: sixteen material texture slots
- `MaterialDescription::textures` has 16 entries (was 10): bindings 10 to 15 of descriptor set 1 are available to `CustomTextured` shaders and
  unset slots still read a white texel. For shaders that need more maps than ten (physically based shading with extension maps). The built-in
  shaders are unchanged (`TerrainSplat` still uses slots 0-9).
- `MaterialDescription` is six handles larger: applications built against an older header must be rebuilt. The descriptor set layout and pool
  size follow the new count (`kMaterialTextureSlots`).

### 3.8: post-processing chain
- `VkApp::setPostProcess(PostProcessChain)` / `clearPostProcess()` / `postProcessActive()` (`PostProcess.h`, documented in `docs/post_processing.md`): the scene
  is drawn into a floating-point (RGBA16F) colour target with its depth buffer kept readable, then a chain of full-screen passes with application
  fragment shaders turns it into the swapchain image. A pass reads the scene colour, the scene depth (nearest filtered), the output of any earlier
  pass (each at its own `scale` of the swapchain size) and application textures; the last pass writes the swapchain and the GUI is drawn on top of
  it. Built-in vertex shader `fullscreen.vert`. Tone mapping, bloom, ambient occlusion from depth and colour grading are therefore ordinary
  shaders in the application. `validatePostProcessChain()` checks a chain without a device.
- Without a chain nothing changes: the same render pass, framebuffers and pipelines as before. Installing or removing one rebuilds the
  swapchain-sized resources and pipelines like a resize (do it between frames). A device that cannot sample its depth format or render RGBA16F is
  reported by `std::runtime_error` from `setPostProcess`.
- Internal: the scene render pass takes an RGBA16F colour attachment and a stored, shader-readable depth attachment when a chain is installed
  (`createRenderPass`), the depth image gets `VK_IMAGE_USAGE_SAMPLED_BIT`, the GUI renderer is built against the chain's last pass
  (`uiRenderPass()`), and `VkAppTexture2D.cpp` gained `texture2DBinding()`. Tests: `validatePostProcessChain` in `test_core_types`; the Vulkan side is exercised
  by SoundMaterials' click-through test, there is no stand-alone Vulkan integration test yet.

### 3.7: static meshes can cast shadows; custom shaders can read the lights and shadow maps
- `DrawOptions::castsShadow` (default `false`, so nothing changes for existing code): a `drawMesh` mesh with it set is also rendered into the
  shadow maps of the shadow-casting directional and spot lights, in the same depth-only pass as the shape objects
  (`shadow_mesh.vert`, a pipeline with the `MeshVertex` layout and the model matrix as a push constant). Before, only shape objects and rigged
  meshes cast shadows. Feature macro `LVG_HAS_MESH_SHADOW_CASTERS`.
- Receiving needs no change: every mesh material, `CustomTextured` included, already has the lighting uniform (set 0, binding 1) and the shadow maps
  (set 0, binding 2, `sampler2DArrayShadow`) in its pipeline layout, as `flexible_shape.frag` uses them. This is now documented in
  `ShaderSelection::CustomTextured`; the matrices, the layer (`shadowInfo.x`), the bias (`y`, `z`) and the strength (`w`) are the ones `flexible_shape.frag`
  reads.

### 3.6: reusable two-handle RangeSlider
- `lightGraphics::ui::RangeSlider` selects two ordered values in arbitrary finite numeric bounds, including negative ranges.
  It provides a shaded interval, click/drag handles with capture outside the panel, Shift fine dragging, keyboard endpoint
  selection/adjustment, optional snapping, format/unit display and change/commit callbacks. Values remain double precision.
- Available through `ui/Ui.h` or `ui/widgets/RangeSlider.h` (`LVG_UI_HAS_RANGE_SLIDER`). No recording, export or time-unit
  assumptions; SoundAttitude supplies those in its own UI. Covered by headless input/precision/boundary tests.

### Fixed: part-drawn frames on Intel graphics under Windows (three swapchain images)
- Swapchains now ask for three images in every present mode (as vkcube and the Khronos samples do). FIFO and
  IMMEDIATE asked for the surface minimum, two, so every frame cleared and redrew the image that had been on screen
  until the previous present. On an Intel laptop under Windows (driver 32.0.101.8724, FIFO, windowed) a phone video of
  `demoVulkanGraphics` showed frames with only the clear colour and frames with the scene but no screen text (the last
  thing drawn), more often with heavier GPU work (the animated Worker). vkcube, with three images, did not flicker there.
  With three images, the image being redrawn left the screen a whole present earlier. This explains the earlier
  findings: FIFO made no difference, waiting for each frame after presenting (`LVG_SERIALIZE_FRAMES`) did not help,
  and capture did, because its readback delays the start of the next frame. Not yet confirmed on the laptop.
- `LVG_SWAPCHAIN_IMAGES=N` still overrides the count (`2` restores the old behaviour); invalid values are now ignored
  instead of being read with `atoi`. Costs one more swapchain-sized image (8 MB at 2000x1000). New test:
  `swapchain_images_test`.

### Queue-family selection
- Prefer a queue family that supports both graphics and presentation instead of allowing a later present-only family to replace it. Devices that require separate families retain the existing concurrent-sharing fallback. Debug diagnostics now list each family's capabilities and presentation support. Added headless coverage for combined and separate queue selection. This avoids an unnecessary split where possible; resolution of the reported Windows flicker remains unverified.

### Fixed: shadow-map synchronization scope
- Shadow-map dependencies now order the whole image instead of only matching framebuffer pixels (`BY_REGION`). Scene fragments sample projected shadow texels at different coordinates and layers, so pixel-local dependencies do not cover those reads or reuse of the shadow map. The outgoing dependency also covers both early and late depth tests. Added a headless regression test for the sampling and reuse scopes. This corrects synchronization independently of whether it resolves any particular driver's visible artifacts.

### Fixed: synchronization validation was not enabled by debug builds
- Guard validation features on the Vulkan extension macro, rather than enum values (which the preprocessor never considered defined). Query the enabled Khronos layer for its extensions as well as the loader, so its synchronization and best-practices checks are requested when available. Release builds keep validation off; logging still follows the existing callback/debug-output settings.
- Added a headless regression test that checks the feature chain and creates a real validation-enabled Vulkan instance when the SDK layer is installed.

### Presentation diagnostics
- `LVG_PRESENT_PROBE=pixel` or `frame` copies one pixel or the full swapchain image on the GPU before presenting, with the same image transitions as frame capture. It uses a buffer per frame in flight, reused after that frame's fence, and adds no CPU readback, image files or extra fence wait. Buffers are released after device idle on resize/shutdown. This opt-in comparison helps investigate flicker suppressed by capture; it is not a confirmed fix. Requires a readable RGBA8/BGRA8 swapchain and logs when active. Unset or other values leave rendering unchanged.
- `demoVulkanGraphics --frame-delay-ms N` adds a CPU delay of 0–1000 ms per frame, with no capture or extra GPU wait, to test the effect of slower frame pacing separately. The default is zero.
- `demoVulkanGraphics --diagnostics` enables console and debug logging before renderer initialization, including the selected GPU and the actual CPU/GPU skinning path (with fallback reasons). It preserves the scene and normal frame overlap; validation still follows the build type. Without the flag, logging defaults are unchanged. `LVG_CONSOLE_OUTPUT` retains its existing override behaviour.
- `LVG_SERIALIZE_FRAMES=1` (or `on`) waits for each rendered frame after presenting, without capturing it. This is a diagnostic for timing-sensitive flicker that disappears during capture; it can reduce throughput. Unset, `0`, and other values keep normal frame overlap. With `LVG_CONSOLE_OUTPUT=1`, swapchain creation logs when the diagnostic is active. Presentation mode and image count are unchanged.
- With `LVG_CONSOLE_OUTPUT=1` each swapchain creation prints its format, colour space, present mode, image count (and the
  range the surface allows) and extent. `LVG_SWAPCHAIN_IMAGES=N` asks for N swapchain images, within the surface's limits.
- `demoVulkanGraphics --capture OUT.png --capture-count N` reads back N consecutive frames, prints each one's mean colour and
  checksum, and saves the first and any that differ from it.

### Fixed: swapchain rebuilt on every frame when presents report VK_SUBOPTIMAL_KHR
- `drawFrame()` rebuilt the whole swapchain (device idle, every swapchain resource destroyed and recreated) on every
  `VK_SUBOPTIMAL_KHR` from `vkQueuePresentKHR`. A driver that reports it on every present at an unchanged window size
  makes that every frame, and the whole window flickers (seen with Intel graphics on Windows). A suboptimal present now
  rebuilds only when the window's size has changed; out-of-date and resize rebuilds are unchanged. With
  `LVG_CONSOLE_OUTPUT=1` each rebuild and its reason is logged (the first five, then every 100th), and a suboptimal
  present that was kept is logged once.
- Splash screen: one render-finished semaphore per swapchain image (one shared semaphore could be signalled while a
  present still waited on it), and the first layout transition now chains on the image-acquired wait. Both were
  validation errors.

### Fixed: skinned FBX rigs with Assimp 5.3
- The FBX skin-offset workaround for Assimp 5.4.x (which computes bone offsets from the wrong mesh-node transform) also ran on
  Assimp 5.3.x, whose offsets are already correct, so a rig under a transformed node (Worker.fbx's x100 `CharacterArmature`) rendered
  about 100 times too large and distorted. It now runs on 5.4.x only. `worker_skinning_sanity` passes with 5.3, 5.4.3 and 6.x.

### 3.6: custom textured shaders and floating-point textures
- New `ShaderSelection::CustomTextured` (appended to the enum): application SPIR-V (`vertexShader` / `fragmentShader`, as for `Custom`)
  together with the 3.4 texture set. `MaterialDescription::textures[i]` is `set = 1, binding = i`; unset slots read a white texel; all
  textures are optional; `parameters` / `parameters2` are the fragment push constants after the model matrix (as for `Textured`).
  It exists so applications can write multi-texture (for example physically based) shaders without the engine knowing about them.
- New `Texture2DFormat::RGBA16_SFLOAT` (8 bytes per texel, linearly filterable, for HDR images and lookup tables) and
  `Texture2DFormat::RGBA32_SFLOAT` (16 bytes per texel, create with `Texture2DFilter::Nearest`; for exact numeric data read with
  `texelFetch`, e.g. a per-material parameter table updated with `updateTexture2D`). Float textures have a single mip level
  (`generateMipmaps` is ignored). `createTexture2D` / `updateTexture2D` take `width * height * bytes-per-texel` bytes for the format.
- New `VkApp::setUiInputReplayEnabled(bool)`: stop forwarding real input to the GUI so tests can drive it with `inject*()` alone.
- New `VkApp::setCameraProjectionShift(ndc)` / `getCameraProjectionShift()` (`LVG_HAS_CAMERA_PROJECTION_SHIFT`): an off-axis (lens-shift) projection
  for embedding a 3D view in a sub-rectangle of the window without turning the camera. Default (0, 0) changes nothing.
- New `VkApp::swapchainIsSrgb()` (`LVG_HAS_SWAPCHAIN_SRGB_QUERY`): whether a custom fragment shader writes linear colour (sRGB swapchain) or
  must encode sRGB itself (UNORM swapchain).
- Defines `LVG_HAS_CUSTOM_TEXTURED` and `LVG_HAS_FLOAT_TEXTURE2D`. Additive: no existing enum value, struct layout or function
  signature changed. Tests: `test_core_types` (validation) and the extended `material_texture_compute_integration_test` (float textures,
  a CustomTextured material, size checks). Motivated by SoundMaterials' GPU material preview, which uses nothing else from the engine.
- New `Texture2DMipChain`, `texture2DMipLevelCount()` and `buildTexture2DMipChain()` (`LVG_HAS_TEXTURE2D_MIP_CHAIN`), with
  `VkApp::createTexture2D(description, mips)` and `VkApp::updateTexture2D(handle, mips)`. The CPU box-filter mip chain was built
  inside `createTexture2D` / `updateTexture2D` on the thread that owns the VkApp (about 1.5 s for a 4608x2304 atlas pair, a visible
  stall). `buildTexture2DMipChain` does the same work with no Vulkan state, so it can run on a worker thread, and the new overloads
  only validate (`std::invalid_argument` for a wrong level count or size) and upload. The chain is the one the single-image calls
  build, so results are identical. Additive; existing signatures unchanged. Tests: `test_core_types` (levels, sizes, sRGB averaging,
  float and no-mip textures) and `material_texture_compute_integration_test` (create/update from a chain, mismatches rejected).
  Motivated by SoundScene's PBR terrain atlases.

### 3.5: GraphicsUnavailableError
- New `lightGraphics::GraphicsUnavailableError` (`LightVulkanGraphicsLogging.h`, macro `LVG_HAS_GRAPHICS_UNAVAILABLE_ERROR`), thrown by `VkApp::init` when the window or Vulkan cannot be started (no loader or ICD, no suitable GPU, no display). `what()` is a sentence for the end user and `technicalDetail()` keeps the underlying error. Later failures keep their original exception types. It derives from `std::runtime_error`, so existing handlers still catch it; no ABI change to existing classes. A missing `libvulkan` itself still fails at load time because the library links the loader directly.

### 3.5: unlit textured materials and nearest-neighbour textures
- New `ShaderSelection::TexturedUnlit` (appended to the enum, so existing values are unchanged): `textures[0]` multiplied by the vertex
  colour and written with no lighting, alpha included. Use it with `alphaBlendingEnabled` for sprites and other artwork that must keep
  its own colours. Shader `textured_mesh_unlit.frag` (shares `textured_mesh.vert`); it needs `textures[0]` like `Textured`.
- New `Texture2DDescription::filter` (`Texture2DFilter::Linear` default, or `Nearest`). Nearest also selects nearest mip selection;
  pair it with `generateMipmaps = false` for crisp pixel art. The default is the 3.4 behaviour, so existing textures are unchanged.
- New `createTexture2DFromImage(data, size, const Texture2DDescription& options, ...)` overload, so decoded images can use any option
  (filter, repeat, format, mip chain). The existing overload is unchanged and forwards to it.
- Defines `LVG_HAS_TEXTURED_UNLIT` and `LVG_HAS_TEXTURE_FILTER`. Version 3.5.0. Additive: `VkApp` and the other public classes did not
  change layout (`Texture2DDescription` is a plain description struct introduced in 3.4 and gained one defaulted field at the end), so
  `libLightVulkanGraphics.so.3` keeps its ABI, but applications that build `Texture2DDescription` should recompile. Rebuild the shaders
  to pick up `textured_mesh_unlit.frag`. Tests: `test_core_types` (validation, default filter) and the extended
  `material_texture_compute_integration_test`.

### GUI: OpenFolderDialog
- New `OpenFolderDialog` (`widgets/OpenFolderDialog.h`, included by `Ui.h`): a modal folder picker built on `FileDialogBase`.
  `FileDialogBase` gained a protected `setFoldersOnly()` for it. Existing dialogs are unchanged. New test:
  `lvgui_openfolderdialog_tests`.

### 3.4: 2D textures, textured and splat-map materials, compute
- New `createTexture2D` / `createTexture2DFromImage` / `updateTexture2D` / `destroyTexture2D` (CPU mip chains, repeat or clamp,
  sRGB or linear).
- `MaterialDescription` gained `textures` (10 slots), `parameters` and `parameters2`; new `ShaderSelection::Textured` and
  `ShaderSelection::TerrainSplat` (up to 8 layers from two RGBA weight maps) with shaders `textured_mesh.*` and `splat_terrain.frag`.
  Recompile applications against the new header; existing materials are unchanged.
- New compute API: `createGpuBuffer`, `createComputeKernel`, `runCompute` (+ `ComputeRecorder`), `upload/downloadGpuBuffer`.
- Defines `LVG_HAS_MATERIAL_TEXTURES` and `LVG_HAS_COMPUTE`. Version 3.4.0. See docs/materials_and_compute.md. New GPU test:
  `material_texture_compute_integration_test`.

### GUI: no texture cap, no gradient banding
- `registerUiTexture()` is no longer limited to 64 textures: `UiRenderer` adds descriptor pools of 64 as needed.
- The UI fragment shaders dither colour (stochastic rounding, so values already on an 8-bit level stay exact) before the
  8-bit write, which removes banding in dark gradients despite 8-bit vertex colours. sRGB swapchains dither in sRGB space.
  Rebuild shaders to pick it up.

### Packaging and Assimp
- Assimp is now built from a pinned tag as a private static library by default (`LVG_USE_SYSTEM_ASSIMP=OFF`), so
  release packages have no Assimp dependency. `-DLVG_USE_SYSTEM_ASSIMP=ON` restores the old system/`ASSIMP_ROOT`
  discovery for distro packaging. `ASSIMP_USE_FETCHCONTENT` is deprecated (bundled is the default).
- Added CPack packaging (`cmake/LvgCPack.cmake`): `.deb` with dpkg-mappable dependencies, `.tar.gz`/`.zip`
  elsewhere; third-party licence texts are installed. CI builds packages on Linux/Windows/macOS and installs the
  `.deb` in a clean container to compile a consumer.
- The package-consumer smoke test now calls `FBXLoader::loadModel` so a missing Assimp fails at link time.

### Newlines in `Label` text
- A newline in `Label` text is now a hard line break instead of a stray glyph. `Label` lays out, sizes (`preferredSize`),
  draws and selects each line, with or without word wrap: with wrapping on, every paragraph wraps to the width on its own;
  with it off, the text is only broken at newlines (top-aligned, as wide as the widest line, one line height per line).
  Copying a selection puts a newline where the text has one and a space where it only wrapped. A `"\r\n"` pair breaks once.
  Text without a newline lays out exactly as before.
- The change is in the shared `wrapText()` (`include/internal/ui/TextWrap.h`), so `LogView`, the `SaveFileDialog` message and the
  `AboutBox` description also honour newlines. No public header or class layout changed (no ABI change); an application
  gets the fix by relinking against the rebuilt library. New test: `lvgui_label_multiline_tests`.

### TextArea: a multi-line text editor
- New `TextArea` widget (`widgets/TextArea.h`) for pasting or editing a lot of text: newlines, word wrap,
  Up/Down/PageUp/PageDown, wheel scrolling and a draggable scrollbar, selection, Ctrl+C/X/V, middle-click paste.
  Height is set in rows (`setVisibleRows`); Enter inserts a newline and Ctrl+Enter fires `onSubmit`. The
  `gui_demo` "Prompt..." button opens one in a large modal. See docs/gui/05-widgets.md, "TextArea".

### Text selection and copy in the GUI
- `Label`, `LogView` and `ListBox` text can be selected with the mouse (drag, double-click a word,
  triple-click a line/label; a ListBox drag spans rows); Ctrl+C copies the selection from anywhere in
  the UI, and copies the selected row / tree node for `ListBox` / `TreeView`. Middle-click in a
  `TextBox` pastes the most recent selection (in-application "primary" text; GLFW cannot reach the
  system PRIMARY selection). A `TextBox` selection joins the same mechanism; password boxes never publish.
- Middle-click uses the real X11 PRIMARY selection on X11/XWayland (new `PlatformHooks::setPrimaryText` /
  `getPrimaryText`, implemented by `X11Primary`, an own X connection loaded via `dlopen`), both directions between
  LVG and other programs. On native Wayland it uses the `zwp_primary_selection_unstable_v1` protocol instead
  (`WaylandPrimary`: its own seat/keyboard/pointer/device on a private event queue of GLFW's `wl_display`,
  libwayland-client loaded via `dlopen`; set `LVG_DEBUG_PRIMARY=1` to log it). `X11Primary` now handles
  selections larger than one X property (INCR), both receiving and serving. A drag can run across
  several `Label`s of a panel (`GuiContext::TextSpan`).
- New `GuiContext::publishSelection/clearSelection/selectionOwner/selectedText/primaryText`,
  `Label::setSelectable`, and `Widget::keepsFocusOnPress()`. A selectable `Label` now takes mouse
  capture but still never steals or clears keyboard focus. See docs/gui/05-widgets.md, "Text selection".

### Loose ends: parallel animation, per-model skinning mode, capture synchronisation
- **`lightGraphics::updateAnimations(objects, dt)`** (`RiggedAnimation.h`): advances a set of
  rigged objects on a small worker pool. The result is bit-identical to calling
  `updateAnimation()` on each in turn (the new `rigged_animation_parallel` test checks
  this). With 128 Workers, frames go from 3.50 to 2.81 ms. The library now links
  `Threads::Threads`, and the installed package config finds it.
- **Behaviour change:** the skinning correction mode is chosen once per `RiggedModel`, at
  its first `addRiggedObject()`, and reused by every later instance of that model. Before,
  each instance was judged on its own pose, which cost three full skins of the model per
  instance and could in principle skin instances of one model differently.
  `LIGHT_VULKAN_GRAPHICS_RIGGED_SKINNING_MODE` still overrides every instance. Loading 128
  Workers: 1.38 to 1.16 s.
- `requestFrameCapture()`: the read-back is recorded into the frame's own command buffer
  after the main render pass, which gained an explicit end dependency to the transfer
  stage. The last validation message, `SYNC-HAZARD-WRITE-AFTER-PRESENT` on captured frames,
  is gone.
- `perf_overlay_demo --serial-animation`.

### No GPU stalls for uploads or destroys (performance roadmap, Stage 4)
- Uploads (`copyBuffer()`, textures, volumes, rigged objects) are recorded into one batch
  that `drawFrame()` submits just before the frame. They no longer submit and
  `vkQueueWaitIdle()` one by one.
- Removing a rigged object and `destroyMesh/Material/Texture3D/TransferFunction/Volume()`
  no longer call `vkDeviceWaitIdle()`. The GPU resources are destroyed once the frames and
  uploads that may use them have completed (`retire()`). Staging buffers are deferred the
  same way automatically.
- A rigged object's buffers share one device-local and one host-visible allocation, with
  initial data uploaded through one staging buffer: about 3 allocations instead of about 78
  for Worker.fbx. That is faster, and well inside drivers' 4096-allocation limits for
  crowds. New internal helper: `createBuffersInOneAllocation()`.
- Fixed: adding a rigged object to a running scene freed every frame's command buffer while
  frames could still be executing them (`createCommandBuffers()`). It was masked by the
  upload stalls above.
- Loading 128 Workers: 3.18 to 1.45 s. Adding and removing characters while running:
  p99 frame 23.7 to 5.7 ms. Numbers: `docs/performance_roadmap.md`.
- `perf_overlay_demo`: `--churn FRAMES`, a `SETUP` timing line, and `max_ms` in `BENCH`.

### Synchronisation and teardown fixes (validation clean)
- The main render pass has a `VK_SUBPASS_EXTERNAL` dependency. Its swapchain-image layout
  transition is now ordered after the image-acquired semaphore, and the clear of the shared
  depth image after the previous frame's depth tests.
- Render-finished semaphores are one per swapchain image, not per frame in flight, and are
  rebuilt with the swapchain. Before, a semaphore could be signalled while its previous
  presentation still waited on it.
- `flexibleShapeTransparentPipeline_` is destroyed at shutdown and on swapchain cleanup
  (it leaked).
- Frame capture: the wait on the render-finished semaphore starts at the readback barrier's
  source stage.
- With the Khronos validation layer and synchronisation validation, normal runs now report
  no messages (there were 15 per run). The one exception: a frame read back with
  `requestFrameCapture()` still reports `SYNC-HAZARD-WRITE-AFTER-PRESENT` once, as it did
  before.

### Rigged models: cheaper per character (performance roadmap, Stage 3)
- Each distinct final bone matrix is built once per pose change, however many meshes use
  it. Worker.fbx's 744 mesh bones reduce to 62 distinct matrices. On the GPU skinning path
  the vertices' bone indices are remapped at upload, so only those 62 matrices are uploaded
  per frame. Entries are shared only when all their inputs are bit-identical, so every result
  is unchanged.
- Animation evaluation: a per-bone channel table (`Animation::channelIndexByBone`) replaces
  a string-keyed map lookup per bone per frame. Keyframes are binary-searched when sorted
  (`Animation::keysSortedByTime`, checked at load). Bone matrices are composed directly.
- 128 animated characters: 9.1 to 3.5 ms per frame. Numbers: `docs/performance_roadmap.md`.

### Flexible shapes: instances built once per frame (performance roadmap, Stage 2)
- Each object's instance (model matrix, colour, shape) is built once, and only when the
  object changes, in `updateInstanceDataOptimized()`. The shadow, main, overlay and
  transparent passes copy it from that cache. Before this, they rebuilt every visible object
  from scratch every frame, once per pass and once per shadow-casting light, and each rebuild
  took a global mutex (`detail::appExtras()`). Per-frame name and texture-path string copies,
  per-pass temporary vectors and a whole-cache copy that was always overwritten are gone too.
  Numbers: `docs/performance_roadmap.md`.
- **Fixed: wrong shadows whenever frustum culling removed an object.** The shadow pass and
  the main pass wrote their instances to the same range of the frame's instance buffer, both
  while recording, so shadow draws used the main pass's culled, reordered list. Off-screen
  objects cast no shadow, and transparent and debug-overlay objects cast shadows they never
  should. Culling is on by default. The shadow casters now have their own range
  (`[N, 2N)`; the per-frame instance buffers are sized for 2N).
- Fixed: the instance cache could go stale for an object changed before `finalizeScene()`,
  because the setters do not mark objects dirty before then. The cache is now fully rebuilt
  until the first update after `finalizeScene()`.
- `pObject::getNameRef()` / `getTexturePathRef()`: copy-free accessors.
- `perf_overlay_demo`: `--static`, `--no-cull` and `--capture OUT.png`.

### Image loading
- **`loadImageRgba()` / `decodeImageRgba()`** (`ImageLoad.h`): decode PNG, JPEG, BMP, TGA,
  GIF, PSD, HDR, PIC or PNM, from a file or from memory, into 8-bit RGBA (`ImageRgba`). It is
  the decoder LVG uses for its own textures and splash screens, so applications no longer need
  their own image library. SoundRigs dropped its vendored `stb_image.h` for it.
- The libraries no longer export any `stb*` symbols. stb_image is compiled once,
  privately, in `src/ImageLoad.cpp`, and stb_truetype in `src/ui/Font.cpp` (`STBTT_STATIC`;
  `src/ui/FontImpl.cpp` removed). Before this, the static libraries exported 43 `stbi_*` and 59
  `stbtt_*` functions, so an application with its own copy had to compile it `static`. That
  produced a page of `-Wunused-function` warnings from stb in every application build.

### Rigged models: GPU skinning
- Rigged meshes are skinned on the GPU by a compute shader (`shaders/rigged_skin.comp`). Only
  the bone matrices are uploaded each frame, not every skinned vertex. All draw paths
  (opaque, translucent, shadow, shadow cutout) are unchanged. CPU skinning remains as the
  fallback (graphics queue without compute, shader missing) and can be forced with
  `LIGHT_VULKAN_GRAPHICS_SKINNING_DEVICE=cpu`. See `docs/rigged_skinning.md`.
- Fixed: every frame with a rigged object submitted a separate upload and waited for it with
  `vkQueueWaitIdle`, serialising the CPU and GPU. Uploads and skinning dispatches are now
  recorded into the frame's own command buffer, on both the GPU and the CPU path.
- `LVG_PRESENT_MODE=uncapped` (benchmarking): IMMEDIATE where available, else MAILBOX, with
  no frame pacing.
- `perf_overlay_demo`: animated characters (`Characters` slider, `--characters N`), plus
  `--instances N` and a scripted `--bench SECONDS` mode. `demoVulkanGraphics`:
  `--workers N`, `--bench`, `--freeze POSE_SECONDS` and `--capture OUT.png`. Numbers are in
  `docs/performance_roadmap.md`.
- ABI: `VkApp` gained private members and its rigged render-data structs grew. This falls
  under the same ABI break already noted under Fonts below. Install the new
  `rigged_skin.comp.spv` with the library.

### Splash screen
- `SplashScreen`: a borderless image window with its own minimal Vulkan instance/device, so it can
  be shown before `VkApp::init()` and kept alive (`pump()`) through a slow start-up, then
  `close()`d (optionally after a minimum display time). Never throws; returns `nullptr` when
  unavailable. See `examples/splash_demo.cpp`.

### GUI
- `AboutBox`: a modal About dialog showing a centred graphic, name, version, word-wrapped
  description and footer, with OK/Escape/X to close. Shown in `gui_demo` under Help > About.
- `Panel::dragMoving()` and `GuiContext::displaySize()`, so a host can implement drop targets such as docking.

### Bricked volumes
#### Added
- **Sparse, bricked volumes**: `createBrickedTexture`, `uploadBricks`, `evictBricks`,
  `evictAllBricks`, `setVolumeBricks`, `brickedAtlas`, residency queries and
  `BrickedTextureDescription` / `BrickUpload` (see `docs/volume_rendering.md`). A volume
  larger than one 3D texture, or mostly empty, renders from an atlas of resident bricks
  through a brick-index texture; every render style is supported and matches the
  single-texture picture exactly.
- `BrickPool` (slot allocation with LRU eviction), `updateTexture3DRegions` (batched partial
  updates), `brickGridSize`, `validateBrickedTextureDescription`.
- `volume_bricked_integration_test` (GPU: bricked vs plain, all styles, eviction) and
  `BrickPool` unit tests.
- The volume descriptor set gained a third binding (the brick index); shaders using it must
  be rebuilt with the library.

### Fonts

> **ABI note.** `ScreenTextDescription` gained fields and `VkApp` gained members, so this
> release is **not** ABI-compatible with 3.x; bump `LVG_ABI_VERSION` before shipping it.
> (`LightVulkanGraphicsUI`'s `Font`, `GuiCreateInfo` and `GuiContext` changed layout too.)

#### Added
- **Kerning.** `Font::kerning()` / `kerningFor()`, applied by `measureText()`,
  `offsetAtIndex()`, `indexAtOffset()` and `DrawList::addText()`. Reads GPOS `kern`
  lookups including Extension subtables (which stb_truetype skips, so Inter previously had no
  kerning at all). `FontOptions::kerning`, `GuiCreateInfo::kerning`, `TextFlags::NoKerning`.
- **Dynamic glyphs.** Codepoints outside the pre-baked ranges are baked on first use
  (`FontOptions::dynamicGlyphs`, `Font::canRender()`, `Font::atlasRevision()`); VkApp
  re-uploads changed atlases automatically.
- **Wider default glyph set**: dashes, curly quotes, bullet, ellipsis, per mille, euro and the
  minus sign.
- **Fallback faces** in the same atlas: `Font::addFallbackFace()`,
  `GuiCreateInfo::fallbackFontPaths`.
- **Font styles**: `FontStyle`, `GuiContext::styledFont()`, `Label::setFontStyle()`,
  `GuiCreateInfo::boldFontPath / monoFontPath / enableMonoFont`. Bundled
  `assets/fonts/DejaVuSansMono.ttf` (licence in `DejaVu-License.txt`).
- **SDF text**: `FontOptions::mode = FontRenderMode::Sdf`, `GuiCreateInfo::headingFontSdf`,
  `shaders/ui_sdf.frag`, `UiRenderer` `TextureKind::Sdf` pipeline.
- **ScreenText from the font atlas** (default when the GUI is up): anti-aliased, kerned,
  UTF-8. `ScreenTextDescription::useFontAtlas / monospace / bold / fontPixelSize`. The
  stb_easy_font path remains for `useFontAtlas = false` and for apps without a GUI.
- `Font::readFile()`, `bakeFromFile()`, `findSystemFont()`, `setOptions()`
  (`FontOptions`: render mode, oversampling, SDF padding).
- `UiRenderer::updateTexture()` and `syncAtlas()`; `DrawList::setPixelScale()`.
- `examples/font_showcase.cpp` (`font_showcase [shot.png]`), tests in
  `tests/ui/test_font_features.cpp`.

#### Changed
- Glyphs are placed at fractional x positions (oversampled bitmaps and SDFs) and snapped to
  *physical* pixels vertically; quads are no longer stretched by snapping each corner.
- Text coverage is adjusted by text luminance to offset gamma-space blending (not on sRGB
  swapchains).
- `Font::hasGlyph()` now means "resident in the atlas"; codepoints no face has are no longer
  substituted with `.notdef` (they draw as the fallback glyph, as before for out-of-range ones).
- Under `TextFlags::Tabular`, kerning is suppressed next to digits.

#### Fixed
- `UiRenderer::rebuildAtlas()` destroyed the sampler shared with registered textures, leaving
  their descriptor sets referencing a destroyed object.

### 3.3.0 (ABI-compatible with 3.0-3.2: same `libLightVulkanGraphics.so.3`)

No class layouts change; the new accessor is inline.

#### Added
- `VkApp::getSwapchainExtent()`: the size in pixels of the rendered and presented
  images (the space screen text, frame captures and the projection aspect use), which
  can differ from the window size on HiDPI displays.

#### Fixed
- **Depth range.** `Camera::proj()` and the directional/spot shadow projections used
  GLM's OpenGL depth range (-1..1), but Vulkan clips depth to 0..1, so the nearer half
  of every depth range was discarded: in orthographic views everything nearer than
  (zNear + zFar) / 2 disappeared, the effective perspective near plane was about
  2 * zNear, and shadow casters/receivers in the nearer half of a light's shadow volume
  got no shadows. Projections now use `perspectiveRH_ZO` / `orthoRH_ZO`, and
  `ViewFrustum::fromViewProj()` extracts the near plane for the 0..1 range. Shadow-map
  depth is now spread over the whole near..far range, so a given `shadowBias` covers
  about twice the world-space distance it did before.
- **Crash with no instanced objects.** A frame with custom meshes, screen text, rigged
  objects or volumes but no flexible-shape objects issued a zero-vertex `vkCmdDraw`
  that could run without a bound vertex buffer (segfault in the Intel Mesa driver).
  The flexible-shape pass is now skipped when it has nothing to draw.
- **Swapchain size on surfaces without a fixed extent (Wayland).** The swapchain used
  the construction-time window size forever, ignoring HiDPI scaling and later resizes.
  It now follows the window's framebuffer size, clamped to the surface limits.

### 3.2.0 (ABI-compatible with 3.0/3.1: same `libLightVulkanGraphics.so.3`)

No class layouts change. Install the shaders with the library (`volume_raymarch.frag.spv`
changed; the push-constant block keeps its 128 bytes, so old binaries keep working with
the new shader and render as before).

#### Added
- **Volume render styles**: `VkApp::setVolumeStyle(handle, VolumeStyleDescription)` /
  `getVolumeStyle` select composite, maximum- or minimum-intensity projection,
  isosurface (first hit, bisection-refined, gradient-lit) or average (radiograph), plus
  optional headlight gradient shading for composite rendering. Styles live in a side
  table, so `VolumeRenderDescription` and `VkApp` are unchanged.
  `volumeRenderStyleName()` gives stable names.
- `RiggedObject::setAnimationTime(seconds)`: poses the current clip at any time, also
  while paused (timeline scrubbing); wraps looping clips, clamps others.
- **Orthographic cameras**: `setCameraProjection(Camera::Projection::Orthographic)` and
  `setCameraOrthoHeight(h)` give a parallel projection (visible height `h`, width
  `h * aspect`) with Vulkan [0, 1] depth; scroll zoom changes the height. Frustum culling
  works with it. `Camera::projection(aspect, mode, height)` builds the matrix.
- **Straight-up/down views**: `setCameraLookAt(eye, target, up)` now honours `up` when
  the view is vertical (it used to produce NaN there); without a usable `up` the yaw
  direction becomes screen-up. `Camera::up()` / `view(verticalViewUp)` expose this.
- **Per-object visibility**: `setObjectVisible` / `isObjectVisible` hide an object without
  removing it (no draw, no shadow, not in culling stats or the automatic shadow centre),
  keeping indices and handles stable -- for pooled objects.
- **Emissive flexible shapes**: `setObjectEmissive(index, 0..1)` blends an object towards its
  flat colour regardless of lights and shadows (16 levels, packed into the instance
  shape slot, so the instance layout is unchanged; `flexible_shape.*.spv` changed).
- **Mouse camera switch**: `setMouseCameraEnabled(false)` turns off right-drag look/orbit
  and wheel zoom for applications with their own mouse handling.
- **Pinned directional shadow centre**: `setLightShadowCenter(index, center)` /
  `getLightShadowCenter` (nullopt = the previous automatic centre). Follows the light
  through index shifts.
- `LVG_BUILD_UI_SHARED` CMake option: builds LVGUI as `libLightVulkanGraphicsUI.so`
  instead of a static archive, so consumers that use the GUI link no LGPL code
  statically (relevant for proprietary applications). Default unchanged (static).

#### Changed
- Shader search order: shaders next to the loaded library are now found before the
  build-tree directory baked in at compile time, so an installed or relocated library
  no longer loads shaders from the tree it was built in.

#### ABI notes
- The new camera, visibility, emissive, mouse-switch and shadow-centre state lives in a
  per-application side table (`include/internal/VkAppExtras.h`, `src/VkAppExtras.cpp`), like the volume styles: `VkApp`,
  `Camera` and `LightSource` keep their 3.0/3.1 layouts (a unit test pins
  `sizeof(Camera)`). Verified by running a program compiled against the pre-3.2 headers
  against this library.
- As before, `LVG_BUILD_UI=ON` and `=OFF` builds are not layout-compatible with each
  other (`VkApp` has `LVG_WITH_UI` members); consumers must match the library's setting,
  which the exported CMake target does automatically.

### 3.1.0 (ABI-compatible with 3.0: same `libLightVulkanGraphics.so.3`)

No class layouts change; 3.0 applications keep working. Install the shaders with the
library (`ui_image.frag.spv` is new).

#### Added
- **Frame capture**: `VkApp::requestFrameCapture(callback)` reads back the next presented
  frame (scene and GUI) as RGBA; `VkApp::writePng(path, frame)` saves it with no extra
  dependency. Swapchains now request `TRANSFER_SRC` usage where the surface allows it.
- `VkApp::updateTransferFunction(handle, points)`: edits a transfer function in place,
  with no device-idle wait and no handle churn.
- `VkApp::getOrbitAzimuth()` / `getOrbitElevation()`.
- LVGUI `Key` codes for the rest of the alphabet, `Num0`-`Num9`, `F1`-`F12`, `Minus`,
  `Equal` and `Insert` (appended; existing values unchanged).

#### Changed
- The swapchain presents with MAILBOX where the surface offers it, and `run()` paces its
  loop to the primary monitor's refresh rate. FIFO blocked the whole loop while the window
  was hidden on Wayland (no frame callbacks), so background work finished unseen until the
  window came back. `LVG_PRESENT_MODE=fifo` keeps FIFO. Applications that drive frames
  themselves instead of calling `run()` are not paced under MAILBOX.

#### Fixed
- LVGUI `Image` now draws textures from `registerUiTexture()` in colour (new
  `ui_image.frag` pipeline); before, only the red channel was used, as coverage.
- Orbit camera: `setOrbitTarget/Radius/Angles`, `addOrbitAngles`, `panOrbitTarget` and
  `dollyOrbitRadius` move the camera at once (they used to wait for the next mouse event),
  and `setOrbitEnabled(true)` snaps the camera onto the orbit.
- Orbit camera: right-drag set yaw to azimuth - 90 degrees, turning the camera away from
  its target; it now faces the target.
- LVGUI `Row`, `CollapsingSection` and `TabBar` no longer reserve space for hidden
  children (matching `Panel`).
- The package smoke tests install with `--component Unspecified`, so they no longer
  overwrite the build directory's `install_manifest.txt` (the record of the real install
  that `make uninstall` uses) or fail when a `sudo` install left it root-owned.

### 3.0.0

**ABI break (3.0.0, `libLightVulkanGraphics.so.3`)**: `VkApp`, `detail::Texture` and
`RiggedMesh` gained members, so applications must be rebuilt against the new headers.

### Added
- `MeshTranslucency` (`RiggedMesh::translucency`): per-submesh override of how the
  rigged renderer treats texture alpha; `Auto` (the default) decides from the texture.
- Cutout shadows (`shadow_cutout.vert/.frag`) for rigged submeshes with see-through
  textures, so hair cards and eye cornea shells no longer cast solid shadows.
- **LVGUI**: a retained-mode GUI layer (immediate-mode rendering underneath) drawn as
  Vulkan geometry inside the same frame/render pass/swapchain image the library already
  renders, for parameter and debug panels beside a 3D scene. `Panel`, `Widget` and
  around twenty widgets (buttons, checkboxes, sliders, drag values, colour edit,
  dropdowns, list boxes, text boxes, tab bars, context menus, modals, log views, plot
  lines, and more), an `stb_truetype`-backed font/text layer, and a menu bar. Ships as
  its own `LightVulkanGraphicsUI` target (`LightVulkanGraphics::UI`), self-contained and
  headless-testable (no Vulkan/GLFW/assimp in its public headers), linked one-way from
  the core library so `-DLVG_BUILD_UI=OFF` reproduces the library exactly as it was
  before LVGUI existed. See `docs/gui/00-overview.md` for the design and
  `docs/gui_usage.md` for usage; `gui_demo` is the bundled example.
- **LVGUI file dialogs**: `OpenFileDialog` and `SaveFileDialog` now share a
  `FileDialogBase` and are built around a new `FileListView` widget: Name / Size /
  Modified columns sorted by clicking a header (natural, case-insensitive name order;
  folders first), folder navigation (double-click/Enter, ↑/Backspace, editable path,
  `setNavigationEnabled()`), a search box, multiple file-type filters
  (`setFileTypeFilters()`), a hidden-files toggle, a resizable dialog whose list fills
  it, and a status line. Save As adds an overwrite confirmation (`setConfirmOverwrite()`),
  filename validation and `open(suggestedFilename)`. Folder, sort and filter are
  remembered between `open()` calls, and confirmed paths are now absolute. New
  `file_dialog_demo` example; `gui_demo`'s File > Open... (and Ctrl+O) now opens an
  `OpenFileDialog` on the repository.
- **LVGUI `PlotView`**: a 2D x/y plot widget -- several named series drawn as lines
  and/or points, axes with 1/2/5 "nice" ticks sized to their labels, grid, legend
  (click to hide/show a series), wheel zoom about the cursor (Shift: X only, Ctrl: Y
  only), drag pan, double-click reset, and a hover readout that snaps to the nearest
  point. Axes auto-fit to the data or are pinned with `setXRange()`/`setYRange()`;
  `appendPoint()` with `setSeriesMaxPoints()` streams into a rolling window;
  `setOnViewChange()` reports user zooms and pans. `function_plotter_demo` now uses it
  (and re-samples the function over the zoomed range), and `gui_demo` has a live
  streaming plot panel.
- **LVGUI `TreeView`**: a scrollable, collapsible hierarchy -- nodes added with
  `addNode(text, parent)` under stable int ids, optional per-node detail text and user
  data, disclosure arrows (Shift+click opens or closes a whole subtree), indent guides,
  double-click/Enter activation, keyboard navigation (Up/Down/PageUp/PageDown/Home/End,
  Right/Left to open/step in and close/step out), type-ahead, `reveal()`, and a
  draggable scrollbar. `fbx_model_inspector` now shows the bone hierarchy as a tree
  instead of a flat list, and `gui_demo` has a scene-graph tree panel.
- `VolumeColorSource::TextureRgba`: volumes can take their colour directly from an
  RGBA8 3D texture, with the texture's alpha mapped to opacity through the transfer
  function, so colour and opacity can show different quantities. The default,
  `VolumeColorSource::TransferFunction`, keeps the existing behaviour.
- Configurable CMake options for examples, compiler warnings, and sanitizers.
- Generated public version header with compile-time version macros and constants.
- `lightGraphics::LightVulkanGraphics` compatibility alias for the main application class.
- Contributor guidance for local build and verification workflows.
- Root-level TODO roadmap for the next library-maturity work.
- Focused non-GPU unit test target for core transform, handle, object, and object-index behavior.
- `VkApp::computeArrowTransform()` helper to place the built-in ARROW mesh so it visually spans a given tail/tip pair.
- `include/RotationGlyph.h` / `src/RotationGlyph.cpp`: procedural rotation-ring glyph (`RotationRingDescription`, `buildRotationRingMesh`, `makeRotationRingTransform`) visualising angular velocity/momentum/torque as an oriented annular arrow in its plane of rotation, built on the existing custom-mesh API. New `rotation_glyph_example` target and `docs/rotation_glyphs.md`.

### Changed
- CI expanded beyond a single Ubuntu/GCC job to cover a Linux compiler matrix, sanitizer validation, and a Windows build path.
- Public docs were aligned with the current FBX API, dependency behavior, and bundled asset licensing.
- Reserved-identifier header guards were replaced with project-scoped names.
- Sanitized installs now export the sanitizer link requirements needed by downstream CMake consumers.
- Windows/MSVC builds now avoid `min`/`max` macro collisions, enable the required GLM experimental quaternion extension, and clean up warning-as-error blockers.
- Invalid object indices in remove/update APIs now throw `std::out_of_range` consistently instead of being ignored.
- Object state method implementations were split out of `src/VkApp.cpp` into `src/VkAppObjectState.cpp`.
- Bundled `stb_image.h` updated from v2.28 to v2.30: faster PNG decoding, stricter
  handling of truncated compressed data, and the fix for a false
  `-Wstringop-overflow` warning GCC 14 reports in optimised builds (an error under
  `LVG_WARNINGS_AS_ERRORS=ON`).

### Fixed
- Rigged meshes with see-through textures (MakeHuman hair cards, eyelashes, eyes) rendered
  wrongly: texels blended but still wrote depth, so a transparent cornea shell hid the
  iris, and hair listed before the body in the file showed the background through it.
  Fully transparent texels are now discarded; see-through submeshes draw after solid
  ones as an opaque alpha >= 0.5 core plus a blended, non-depth-writing fringe, without
  specular highlights (flat hair-card normals caught the light as pale streaks).
- The Vulkan validation-layer debug messenger printed to the console unconditionally, ignoring `debugOutput` / `LightVulkanGraphicsCreateInfo::enableDebugOutput` (both default `false`). It now always routes through `logMessage()`, so that flag is the sole switch for validation-layer chatter.
- `FBXLoader::loadModel()` computed a skinned bone's world bind pose as `mesh.globalBindTransform * inverse(offsetMatrix)` for every source format. Assimp's glTF2 importer reports `mOffsetMatrix` already relative to the skin's common space, unlike its FBX importer (mesh-node-local); for a glTF/glb mesh node with a non-identity transform, premultiplying by `mesh.globalBindTransform` doubled that transform and corrupted every bone's bind position (e.g. a hip bind height collapsing from ~1m to ~0.1m with an axis swap). glTF/glb sources now use `inverse(offsetMatrix)` directly; FBX is unaffected (verified via `worker_skinning_sanity`).
- `FBXLoader` never applied a node's accumulated hierarchy transform to its mesh's vertex data. Harmless for skinned meshes (positioned entirely by bone skinning) but for unskinned static-prop meshes -- a large multi-node scene, for example -- every mesh rendered at its own local-node origin, collapsing the whole scene into an overlapping jumble. Each unskinned mesh's node transform is now baked into its vertex positions/normals at load time.
- Embedded-texture cache keys were built from Assimp's per-file texture reference (`"*0"`, `"*1"`, ...), which is only unique within one source file. `VkApp`'s texture cache is a single process-wide map, so loading a second model whose material also referenced `"*0"` silently reused the first model's texture. The source file path is now folded into the cache key.
- The window was mapped to the screen immediately on creation, before any scene loading ran. A slow enough synchronous load between construction and `run()` (nothing pumping the event queue yet) reads to the OS/window manager as a hung application. The window is now created hidden and `run()` reveals it right as its event loop starts.
- `-DLVG_BUILD_UI=OFF` still installed the `lightVulkanGraphics/ui/` public headers (unused, but present) alongside everything else the option correctly excluded from that install. Now excluded too, so an `LVG_BUILD_UI=OFF` install has no trace of GUI code at all.
- **LVGUI**: a quick click on a `MenuBar` item -- press and release delivered in the
  same frame, as a fast click or touchpad tap on a slow frame does -- counted as a click
  on the bare scene and cleared keyboard focus right after the item's callback ran, so a
  dialog opened from a menu (e.g. `SaveFileDialog`, which focuses its filename field)
  came up with nothing focused. Presses on the menu bar no longer clear focus.
- **LVGUI**: once the mouse had passed over any text box the cursor stayed an I-beam
  for the rest of the session -- `GuiContext::requestCursorShape()` forwarded the I-beam
  straight to the platform and nothing ever asked for the arrow again. Cursor requests
  now last one frame, defaulting back to the arrow, and the platform is only told when
  the shape actually changes.
- **LVGUI**: on X11, GLFW reports a modifier key's own press with the modifier state from
  *before* the press, and its release likewise. Pressing Shift therefore told the GUI
  Shift was up, and releasing it told the GUI Shift was down -- until the next key event.
  Every modifier+mouse gesture was inverted on Linux: Ctrl-click text entry and Shift
  fine-adjustment drags on sliders and drag values, and `PlotView`'s Shift/Ctrl wheel
  zoom. The GLFW layer now applies a modifier key's own transition to the state it
  reports.
- `-DLVG_BUILD_UI=OFF` builds failed to compile: `VkApp::pollKey()` was declared only
  inside the `LVG_WITH_UI` block of `VkApp.h` but defined (and used by the rigged
  animation shortcuts) unconditionally. It is now declared for both configurations.

### Removed
- Maintainer-local editor and agent workflow files from the public repo surface.
