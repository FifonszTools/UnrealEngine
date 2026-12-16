// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RendererModuleExtensions.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

FRendererModuleExtensions* FRendererModuleExtensions::Instance = nullptr;

FRendererModuleExtensionRegistry& FRendererModuleExtensionRegistry::Get()
{
	// Function-local so registration at static init does not depend on initialization order across translation units.
	static FRendererModuleExtensionRegistry Registry;
	return Registry;
}

void FRendererModuleExtensionRegistry::Register(IRendererModuleExtensionFactory& Factory)
{
	// Dropped once closed: creation may be iterating the factories on the render thread.
	if (!ensureMsgf(!bRegistrationClosed, TEXT("A renderer module extension registered after the renderer module extensions were created will not be instanced; register it from a module loaded by the PostDefault phase.")))
	{
		return;
	}
	TExtensionRegistry::Register(Factory);
}

FRendererModuleExtensions::FRendererModuleExtensions()
	: LifetimeDomain(MakeUnique<SceneData::FLifetimeDomain>(SceneData::FDependencyManager::GetGlobal()))
{
}

FRendererModuleExtensions::~FRendererModuleExtensions()
{
	// Reverse ID order, so an extension may use ones registered before it until it is gone; all before the domain,
	// so their data arrays return their resource IDs first.
	for (int32 Index = Extensions.GetMaxIndex() - 1; Index >= 0; --Index)
	{
		if (Extensions.IsValidIndex(Index))
		{
			delete Extensions[Index];
		}
	}
	Extensions.Reset();
	LifetimeDomain.Reset();
}

void FRendererModuleExtensions::Create()
{
	check(IsInRenderingThread());
	check(Instance == nullptr);

	FRendererModuleExtensions* NewInstance = new FRendererModuleExtensions();
	NewInstance->Extensions = FRendererModuleExtensionRegistry::Get().CreateExtensions(*NewInstance->LifetimeDomain);

	Instance = NewInstance;
	for (IRendererModuleExtension* Extension : NewInstance->Extensions)
	{
		Extension->InitExtension(*NewInstance);
	}

	// After InitExtension, which may still register SceneData resources in the domain.
	NewInstance->LifetimeDomain->FinalizeRegistration();
}

void FRendererModuleExtensions::Destroy()
{
	check(IsInRenderingThread());
	check(!SceneData::FDependencyManager::GetGlobal().IsInSyncScope());

	if (Instance == nullptr)
	{
		return;
	}

	// Passes recorded from the extension hooks may still run in RDG's async execute and delete tasks, which outlive Execute.
	FRDGBuilder::WaitForAsyncExecuteTask();
	FRDGBuilder::WaitForAsyncDeleteTask();

	// Reverse ID order, matching destruction.
	for (int32 Index = Instance->Extensions.GetMaxIndex() - 1; Index >= 0; --Index)
	{
		if (Instance->Extensions.IsValidIndex(Index))
		{
			Instance->Extensions[Index]->Shutdown();
		}
	}

	// Cleared first, so lookups from destructors and late scene teardown see no extensions rather than dying ones.
	FRendererModuleExtensions* DyingInstance = Instance;
	Instance = nullptr;
	delete DyingInstance;
}

void FRendererModuleExtensions::RunResourcePhase(FRDGBuilder& GraphBuilder, EShaderPlatform ShaderPlatform)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRendererModuleExtensions::RunResourcePhase);

	FRendererModulePhaseContext Context{ GraphBuilder, ShaderPlatform };
	for (IRendererModuleExtension* Extension : Extensions)
	{
		Extension->RunPhase(Context);
	}
}

void FRendererModuleExtensions::RunEndPhase(FRDGBuilder& GraphBuilder, EShaderPlatform ShaderPlatform)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRendererModuleExtensions::RunEndPhase);

	FRendererModulePhaseContext Context{ GraphBuilder, ShaderPlatform };
	for (IRendererModuleExtension* Extension : Extensions)
	{
		Extension->EndPhase(Context);
	}
}

void FRendererModuleExtensions::PreSceneUpdate(FScene& Scene, FRDGBuilder& GraphBuilder)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRendererModuleExtensions::PreSceneUpdate);

	for (IRendererModuleExtension* Extension : Extensions)
	{
		Extension->PreSceneUpdate(Scene, GraphBuilder);
	}
}

void FRendererModuleExtensions::PostSceneLightsUpdate(FScene& Scene, FRDGBuilder& GraphBuilder)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRendererModuleExtensions::PostSceneLightsUpdate);

	for (IRendererModuleExtension* Extension : Extensions)
	{
		Extension->PostSceneLightsUpdate(Scene, GraphBuilder);
	}
}

void FRendererModuleExtensions::PostSceneUpdate(FScene& Scene, FRDGBuilder& GraphBuilder)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRendererModuleExtensions::PostSceneUpdate);

	for (IRendererModuleExtension* Extension : Extensions)
	{
		Extension->PostSceneUpdate(Scene, GraphBuilder);
	}
}

void FRendererModuleExtensions::PostStaticMeshUpdate(FScene& Scene, FRDGBuilder& GraphBuilder)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRendererModuleExtensions::PostStaticMeshUpdate);

	for (IRendererModuleExtension* Extension : Extensions)
	{
		Extension->PostStaticMeshUpdate(Scene, GraphBuilder);
	}
}

void FRendererModuleExtensions::PostGPUSceneUpdate(FScene& Scene, FRDGBuilder& GraphBuilder)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRendererModuleExtensions::PostGPUSceneUpdate);

	for (IRendererModuleExtension* Extension : Extensions)
	{
		Extension->PostGPUSceneUpdate(Scene, GraphBuilder);
	}
}

void FRendererModuleExtensions::OnRenderBegin(FScene& Scene, FRDGBuilder& GraphBuilder)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRendererModuleExtensions::OnRenderBegin);

	for (IRendererModuleExtension* Extension : Extensions)
	{
		Extension->OnRenderBegin(Scene, GraphBuilder);
	}
}

FRendererSceneDataScope::FRendererSceneDataScope(FRDGBuilder& InGraphBuilder, EShaderPlatform InShaderPlatform)
	: GraphBuilder(InGraphBuilder)
	, ShaderPlatform(InShaderPlatform)
	, bOutermost(!SceneData::FDependencyManager::GetGlobal().IsInSyncScope())
	, SyncScope(SceneData::FDependencyManager::GetGlobal())
{
	if (bOutermost)
	{
		if (FRendererModuleExtensions* Extensions = FRendererModuleExtensions::GetPtr())
		{
			Extensions->RunResourcePhase(GraphBuilder, ShaderPlatform);
		}
	}
}

FRendererSceneDataScope::~FRendererSceneDataScope()
{
	checkf(!bOutermost || bEnded, TEXT("An outermost FRendererSceneDataScope closed without End(); call End() before its graph builder executes."));
}

void FRendererSceneDataScope::End()
{
	if (!bOutermost || bEnded)
	{
		return;
	}
	bEnded = true;
	if (FRendererModuleExtensions* Extensions = FRendererModuleExtensions::GetPtr())
	{
		Extensions->RunEndPhase(GraphBuilder, ShaderPlatform);
	}
}
