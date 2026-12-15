# MeshBuild

The mesh build without Engine, for the editor and for cookers that don't link Engine. It covers static meshes now and
skinned meshes later: the skeletal mesh builder moves here the same way as the static one.

## What it holds
- `IEditorMeshBuilderProvider` (Public/Editor): the interface Engine calls to build mesh render data. MeshBuilder
  implements it and registers it when it starts; `GetEditorMeshBuilderProvider` loads MeshBuilder by name if no
  provider is set.
- `UE::MeshBuild::SerializeReductionSettingsForDDC` (StaticMeshBuildDDCKey.h): the reduction settings' part of
  the static mesh derived data key. Tests/StaticMeshBuildDDCKeyTests.cpp pins its bytes.

## Not here yet
The derived data key and the render data cache still take UStaticMesh and FStaticMeshRenderData, which are in Engine.
They move here after those types move to RenderAssets. The static and skeletal mesh builders are still in MeshBuilder.

## Dependencies
Core (public); CoreUObject and RenderAssets (private). It doesn't depend on Engine or MeshBuilder. Engine depends on it
where editor-only data is built; MeshBuilder depends on it publicly, so game targets that reach MeshBuilder's include
path see its headers too.
