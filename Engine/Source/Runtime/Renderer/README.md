---
name: 'Renderer'
purpose: 'The scene renderer: turns scene content and views into frames.'
status: 'production'
status_remark: 'under active modularization: losing its dependency on Engine'
---

## Purpose

Renderer draws. It owns the scene representation on the render thread, the render passes, and the shader types those
passes use. It is one renderer built on RenderCore; other code that draws (UI, media) does not need it.

## Where we are going

- Renderer depends on RenderScene and StateStream instead of Engine: the game side hands over scene content as
  RenderScene types through state streams, and Renderer never sees a UObject.
- Types that Engine and other modules need in order to feed the renderer move down to RenderScene.
- With no Engine dependency, a cook host can link Renderer to compile its shaders without Engine.

## Dependencies

- Today: Engine, publicly. This is what the direction above removes.
- EngineCore, for definitions the game side and the renderer share that are not about scene content, such as the world size.
- It must not be depended on by RenderCore, RenderScene or EngineCore.

## Adding new code

- Is it a type the game side fills in or that other modules write shaders against? Then it belongs in RenderScene.
- Is it useful to a renderer without a scene? Then it belongs in RenderCore.

## See also

- `../RHI/README.md` - the GPU.
- `../RenderCore/README.md` - how to render.
- `../RenderScene/README.md` - what a scene is to the renderer.
