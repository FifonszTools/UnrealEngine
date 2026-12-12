# ShaderLibraryBuild

## Purpose
Produces shader library files during a cook and staging: the shader code archive (`.ushaderbytecode`), stable shader key files (`.shk`), pipeline cache files and shader map metadata.

The runtime readers live elsewhere: RenderCore keeps `FShaderCodeLibrary` and pipeline cache loading, and ShaderRuntime keeps DXIL rematerialization.

## What it owns
Everything that writes or post-processes shader library files for cooked output. Never runtime code.

## Why it is a separate module
Cooked games must not carry build code. The module supports only Editor and Program targets, so a game cannot link it.

## Who links it
- RenderCooker: the cook.
- UnrealEd: editor tools and commandlets.
- IoStoreUtilities: staging, which UnrealPak uses.

## Dependencies
Only downward: Core, CoreUObject, RenderCore and RHI (public), and Json and TargetPlatform (private). Never cooker or editor modules.

## What is in it
- `FEditorShaderCodeArchive` (`ShaderLibrary/EditorShaderCodeArchive.h`): collects shader code and shader maps during a cook and writes the shader code archive.
- `FEditorShaderStableInfo` (`ShaderLibrary/EditorShaderStableInfo.h`): collects stable shader keys during a cook and writes the stable shader key files.
- Shader map metadata (`ShaderLibrary/EditorShaderCodeArchive.h`): initializes and updates asset references in an archive's metadata, and merges the shader map metadata of a previous cook.
- `PipelineCacheBuildUtilities` (`PipelineCacheBuildUtilities.h`): loads and merges stable key files, saves and loads stable pipeline cache files, and saves and finds per-chunk shader library info.
- `ShaderLibraryBuildModule.cpp`: the module.

## What does not belong here
- Shader compilation: ShaderCompiling and ShaderBuild.
- Cook orchestration: RenderCooker.
- IoStore container writing: IoStoreUtilities.
