# EngineRuntime

The runtime that updates game, render, IO and the other systems each frame. It puts the lower
modules (EngineCore, RHI, RenderCore) together into a running engine, and hands them what only the
running engine knows, such as the RHI's shader platform. Code that a lower module would need a
dependency for, just to glue things together, goes here and is passed down.

MainLoop (Core only) is the scheduler with no engine knowledge: steps, step ids, the planner, the
ticker, the frame and context. EngineRuntime holds the engine's own steps and glue that plug into
it.

## What belongs here
- Glue between the RHI or the renderer and the lower modules: `FEngineRuntimeModule::OnRHIInitialized`
  hands the RHI's shader platform to EngineCore's scalability, after the RHI starts. EngineRuntime's
  own step calls it.
- The cooked global shader cache file loader (`GlobalShaderCache.h`). `LoadGlobalShaderMap` reads
  the cooked file and hands it to ShaderCompiling, or has ShaderCompiling compile the map: code that
  runs in a cooked game calls it instead of `CompileGlobalShaderMap`. ShaderCompiling never reads
  the file and does not depend on EngineRuntime.
- The steps EngineRuntime adds to the loop itself (`Private/EngineRuntimeSteps.cpp`): the hand-off
  after the RHI starts and the global shader map load, as `Steps::GlobalShaders`. They are registered
  `FAutoStep`s that require the RHI and shader steps under their shared ids, so they join every loop
  that adds those, with or without Engine, and wait out of the plan in a loop that does not, such as
  a cook. No host includes an EngineRuntime header or calls EngineRuntime for them. MainLoop's own
  step tables stay free of them, so a cook host can use those tables without EngineRuntime.
- The synthetic benchmark run (`EngineRuntimeScalability.h`): `Scalability::BenchmarkQualityLevels`
  runs SynthBenchmark and hands the perf indices to EngineCore's `ComputeQualityLevelsFromPerfIndex`,
  and `UE::EngineRuntime::ProcessScalabilityCommand` is the `scalability` console command, with
  `auto` here and every other token in EngineCore.
- Loop and update wiring for game, render and IO.

## What does not belong here
- Reusable low-level features: they go in EngineCore.
- Asset types: they go in RenderAssets.
- The generic scheduler: MainLoop.
- Actors, worlds, physics, UI: Engine.
- Shader compiling and cooking: ShaderCompiling and RenderCooker. They never depend on
  EngineRuntime: EngineRuntime calls into ShaderCompiling, never the other way.

Dependencies: Core, CoreUObject, EngineCore, InputCore, MainLoop, RenderCore and RHI (public),
ShaderCompiling and ApplicationCore (private), SynthBenchmark (include path, loaded by name).
EngineRuntime never depends on Engine, Renderer or RenderCooker.

## Where does my code go?
| Code | Module |
|---|---|
| A low-level feature that rendering and other code both use | EngineCore |
| Runtime data of an asset that a cooked game needs | RenderAssets |
| A render pass or a shader | RenderCore or Renderer |
| Loop and update wiring for game, render and IO | EngineRuntime |
| A loop scheduler with no engine knowledge | MainLoop |
| Cook, build or DDC code | RenderCooker or MaterialBuild |
| Actors, worlds, physics, UI | Engine |

## Code rules
- Export with UE_API (`#define UE_API ENGINERUNTIME_API` after the includes, `#undef` at the end
  of the header), on member functions, statics and free functions. Never export a whole class or
  struct, and export only what another module calls.
- Code here needs tests in Tests/, which build into EngineRuntimeTests
  (`RunUBT EngineRuntime Win64 Development -Mode=Test`) and run without Engine or an RHI device:
  Tests/EngineRuntimeTestSetup.cpp starts Core and CoreUObject through MainLoop and reads the shader
  platform data.
