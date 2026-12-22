# Post-processing (3.8)

By default `VkApp` draws the scene straight into the swapchain image. `setPostProcess(chain)` changes that: the scene goes into a
floating-point colour target (`RGBA16F`, linear, values above 1 are kept) with its depth buffer kept readable, and a chain of full-screen
passes turns it into the swapchain image. Tone mapping, bloom, ambient occlusion from depth, colour grading, depth of field or an outline are
all fragment shaders of the application; the engine only provides the targets, the ordering and the synchronisation.

```cpp
lightGraphics::PostProcessChain chain;
lightGraphics::PostProcessPass bright;                       // pass 0: half-size
bright.fragmentShader = "bright.frag.spv";
bright.scale = 0.5f;
bright.inputs = {{lightGraphics::PostInputKind::SceneColor, 0, {}}};
lightGraphics::PostProcessPass last;                         // the last pass writes the swapchain
last.fragmentShader = "composite.frag.spv";
last.inputs = {{lightGraphics::PostInputKind::SceneColor, 0, {}},
               {lightGraphics::PostInputKind::PassOutput, 0, {}},   // pass 0's output
               {lightGraphics::PostInputKind::SceneDepth, 0, {}}};
chain.passes = {bright, last};
app.setPostProcess(chain);      // rebuilds the swapchain-sized resources, like a resize
...
app.clearPostProcess();         // back to drawing straight into the swapchain
```

## Shaders

* The vertex shader is built in (`shaders/fullscreen.vert`, a full-screen triangle); the fragment shader gets `layout(location = 0) in vec2 uv`
  with (0, 0) at the top left, and has one colour output.
* Input `i` of a pass is `layout(set = 0, binding = i) uniform sampler2D`. At most 8 inputs, at most 16 passes.
* `SceneColor`: linear RGBA16F, linear filtering. `SceneDepth`: the Vulkan depth in `.r` (0 at the near plane, 1 at the far plane, not linear;
  `z = near * far / (far - d * (far - near))`), nearest filtering. `PassOutput`: an earlier pass's RGBA16F output at its `scale`, linear filtering.
  `Texture`: a `createTexture2D` texture with its own sampler (`RGBA32_SFLOAT` and `Nearest` for a table read with `texelFetch`); it must stay
  alive while the chain is installed.
* Scene shaders then write linear light. If the swapchain format is sRGB the last pass must write linear values, otherwise it must encode them
  (`swapchainIsSrgb()`). The GUI is drawn after the last pass, so it is not tone mapped.

## Behaviour

* Without a chain nothing changes: same render pass, same pipelines. With one, every scene pipeline is rebuilt against an `RGBA16F` render pass, so
  install or clear a chain between frames, not every frame. Changing the chain's contents also rebuilds.
* `setPostProcess` throws `std::invalid_argument` for a chain `validatePostProcessChain()` rejects (no device needed) and `std::runtime_error` if
  the device cannot sample its depth format or render `RGBA16F`.
* Frame capture (`requestFrameCapture`) reads the swapchain image after the last pass, so it shows the final picture.
* The window is resized like before: the targets follow the swapchain.

## History (3.10)

A pass with `keepHistory = true` is drawn into one of two targets that swap every frame. `PostInputKind::PassHistory` (with `pass` naming it) reads
what that pass drew the frame before, with linear filtering; any pass may read it, including the pass itself (the usual temporal anti-aliasing
resolve: scene colour, scene depth and its own history in, the resolved image out). The history is transparent black (all zero, so alpha 0 means
"no history") before the first frame and after the swapchain or the chain is recreated, and the first frame's history input is valid memory in
the right layout. The last pass cannot keep history. `VkApp::postProcessFrame()` is the number of frames the chain has drawn: an application
that stores the previous camera for reprojection advances it when this number has changed since it last looked.

## Scene velocity (3.12)

`VkApp::setSceneVelocity(true)` (before or after `setPostProcess`; it rebuilds like it) gives the scene pass a second colour target, RG16F, cleared to 0 each
frame, that the chain reads as `PostInputKind::SceneVelocity` (nearest filtering). It holds the motion of a surface *beyond the camera's*: how far it
moved since the previous frame in the pass's uv units, `previous - current`, so `uv + velocity` is where it was (add the camera's own reprojection from
the depth as before). Custom materials take part:

* the **fragment shader** declares `layout(location = 1) out vec2 outVelocity;` and writes it. The engine finds the declaration in the SPIR-V and turns
  the write on for that pipeline (with `independentBlend`, required: `setSceneVelocity` throws without it); every other material (built-in shaders,
  volumes, shaders without the output) writes nothing and leaves 0;
* the **vertex shader** may declare `layout(location = 8) in vec3 inPreviousPosition;`, the vertex's position in the previous frame in the mesh's own
  space. A static mesh gives its current position; a dynamic mesh (`createDynamicMesh`) gives what the last frame drew, kept by the engine in a second
  host-visible buffer: an `updateDynamicMesh` call keeps the vertices of the frame before it, several calls between two frames count from the last
  drawn state, and a mesh that stops changing has no velocity from the second frame on. The model matrix is not tracked (move a mesh by its
  vertices, or compute the velocity from your own previous matrix).

Compute the velocity from the clip positions: `(previousClip.xy / previousClip.w - currentClip.xy / currentClip.w) * 0.5` (both with the same camera and
jitter, which then cancel). `tests/scene_velocity_integration.cpp` and its shaders are a complete example. Cost: one RG16F target, a second blend
attachment (no blending, write mask 0) in every scene pipeline, a host copy of a dynamic mesh's vertices per change.

## Not provided

MSAA of the scene target, a depth pre-pass, a previous-model-matrix track per draw (see scene velocity), compute passes and passes that write to an application texture. Passes are
one-to-one fragment shaders with a single colour output.
