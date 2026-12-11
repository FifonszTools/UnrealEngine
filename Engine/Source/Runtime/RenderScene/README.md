---
name: 'RenderScene'
purpose: 'The render side''s types for scene content: what the game side fills in and the renderer draws.'
status: 'experimental'
status_remark: 'new: holds the view uniform buffers and show flags, grows as scene types move down from Engine and RenderCore'
---

## Purpose

RenderScene is what a scene is to the renderer. The game side creates and updates these types, the renderer reads
them, and shaders are written against them. It is types and the code that implements them; nothing here draws.

Today it holds the `View` and `InstancedView` uniform buffers, so shaders can be compiled without Engine,
`FEngineShowFlags`, the view matrices, and the functions that fill the `View` uniform buffer from them. The view modes that set show flags stay in Engine's `ShowFlags.h`.

`Public/StateStream` declares the entities and components of the scene's state streams (lights, sky atmosphere,
volumetric cloud, local fog volume). The game side writes them and Renderer's scene extensions read them.
Engine registers the streams and keeps the helpers that fill them from components and worlds.

## Where we are going

- From RenderCore: scene data, primitive and light ids, GBuffer info, distance field support.
- From Engine: the core of the scene view (matrices, rects, filling the view buffer), mesh render resources,
  vertex factories, and the uniform buffers Engine fills and Renderer reads.
- The interface the game side uses to hand a frame to a renderer.

## Dependencies

- Core, RHI, RenderCore, RenderAssets and StateStream. Scene types can name the render assets they draw (materials, textures),
  so RenderScene sits above RenderAssets; RenderAssets must not depend on RenderScene.
- It must not depend on Renderer, EngineCore or Engine.
- EngineCore (game side) and Renderer (render side) both depend on it. Renderer may depend on EngineCore; EngineCore must not
  depend on Renderer.

## Adding new code

- Is it a UObject? Then it is a render asset (RenderAssets) or belongs on the game side, in EngineCore or above.
- Is it part of a render asset, used without a scene (texture or material data, material relevance)? Then it
  belongs in RenderAssets.
- Does it draw or own a render pass? Then it belongs in Renderer.
- Is it useful without a scene? Then it belongs in RenderCore.

## See also

- `../RenderCore/README.md` - how to render.
- `../Renderer/README.md` - the scene renderer.
- `../EngineCore` - the game side driving rendering.
