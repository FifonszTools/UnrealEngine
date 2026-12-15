// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	FXSystemInterface.cpp: Engine-side FFXSystemInterface static dispatch and
	cross-module FX console variables. Cascade-specific FFXSystem lives in
	the CascadeRuntime plugin and registers itself via RegisterDefaultFXSystem.
=============================================================================*/

#include "FXSystem.h"
#include "Particles/FXSystemSet.h"
#include "GPUSortManager.h"
#include "Misc/App.h"
#include "SceneInterface.h"
#include "RenderingThread.h"
#include "RHIGlobals.h"

namespace FXConsoleVariables
{
	int32 bAllowGPUSorting = true;
	FAutoConsoleVariableRef CVarAllowGPUSorting(
		TEXT("FX.AllowGPUSorting"),
		bAllowGPUSorting,
		TEXT("Allow particles to be sorted on the GPU."),
		ECVF_ReadOnly | ECVF_Preview
		);
}

namespace UE::FX::SceneExtension::Private
{
	static bool GEnable = false;
	static FAutoConsoleVariableRef CVarEnable(
		TEXT("fx.SceneExtension.Enable"),
		GEnable,
		TEXT("When on, scenes created from now on run Cascade and Niagara GPU simulation from renderer scene extensions instead of the FX system interface. ")
		TEXT("Read at scene creation: existing scenes keep their path until they are recreated."),
		ECVF_Default
	);

	static bool GInNewScene = false;
}

bool UE::FX::SceneExtension::IsEnabled()
{
	return Private::GEnable;
}

bool UE::FX::SceneExtension::ShouldCreateForNewScene()
{
	// Matches the conditions FRendererModule::AllocateScene creates scene extensions under.
	return Private::GInNewScene && IsEnabled() && GIsRHIInitialized && GIsClient && FApp::CanEverRender() && !GUsingNullRHI && !IsRunningDedicatedServer() && !IsRunningCommandlet();
}

UE::FX::SceneExtension::FNewSceneScope::FNewSceneScope()
	: bPreviousInNewScene(Private::GInNewScene)
{
	check(IsInGameThread());
	Private::GInNewScene = true;
}

UE::FX::SceneExtension::FNewSceneScope::~FNewSceneScope()
{
	Private::GInNewScene = bPreviousInNewScene;
}

TMap<FName, FCreateCustomFXSystemDelegate> FFXSystemInterface::CreateCustomFXDelegates;
FCreateDefaultFXSystemDelegate FFXSystemInterface::DefaultFXSystemDelegate;

void FFXSystemInterface::FFXInterfaceDeletor::operator()(FFXSystemInterface* ObjectToDelete) const
{
	ENQUEUE_RENDER_COMMAND(FFXInterfaceDeletor)
	(
		[ObjectToDelete](FRHICommandListImmediate&)
		{
			delete ObjectToDelete;
		}
	);
}

TSharedRef<FFXSystemInterface> FFXSystemInterface::Create(ERHIFeatureLevel::Type InFeatureLevel, FSceneInterface* Scene)
{
	check(Scene);
	EShaderPlatform InShaderPlatform = Scene->GetShaderPlatform();
	// The FGPUSortManager is currently only being used by FFXSystemInterface implementations.
	// Because of this, the lifetime management of the GPUSortManager only consists of a ref counter incremented initially
	// in the gamethread (in this function) and decremented on the renderthread (when the system interfaces are deleted).
	TRefCountPtr<FGPUSortManager> GPUSortManager = new FGPUSortManager(InShaderPlatform);

	TSharedRef<FFXSystemSet> Set = MakeShareable(new FFXSystemSet(GPUSortManager), FFXInterfaceDeletor());
	Scene->SetFXSystem(&Set.Get());
	Set->SetSceneInterface(Scene);
	Set->SetScene((FScene*)Scene);

	// FX systems are built against the RHI's capabilities (Niagara's GPU dispatch asks whether ray tracing is allowed,
	// which checks the RHI is initialized), so a host without one gets the set alone. UWorld::RecreateScene creates a
	// set again when the world has one, so the members are built if an RHI is initialized later.
	if (!GIsRHIInitialized)
	{
		return Set;
	}

	if (DefaultFXSystemDelegate.IsBound())
	{
		if (FFXSystemInterface* DefaultFX = DefaultFXSystemDelegate.Execute(InFeatureLevel, InShaderPlatform, GPUSortManager))
		{
			DefaultFX->SetSceneInterface(Scene);
			DefaultFX->SetScene((FScene*)Scene);
			Set->FXSystems.Emplace(MakeShareable(DefaultFX, FFXInterfaceDeletor()));
		}
	}

	for (TMap<FName, FCreateCustomFXSystemDelegate>::TConstIterator It(CreateCustomFXDelegates); It; ++It)
	{
		if (FFXSystemInterface* CustomFX = It.Value().Execute(InFeatureLevel, InShaderPlatform, GPUSortManager))
		{
			CustomFX->SetSceneInterface(Scene);
			CustomFX->SetScene((FScene*)Scene);
			Set->FXSystems.Emplace(MakeShareable(CustomFX, FFXInterfaceDeletor()));
		}
	}

	return Set;
}

void FFXSystemInterface::QueueDestroyGPUSimulation(FFXSystemInterface* FXSystem)
{
	check(FXSystem);
	ENQUEUE_RENDER_COMMAND(FDestroyGPUSimulationCommand)(
		[FXSystem](FRHICommandList& RHICmdList)
	{
		FXSystem->DestroyGPUSimulation();
	});
}

void FFXSystemInterface::MarkPendingKill(FFXSystemInterface* FXSystem)
{
	check(FXSystem);
	FXSystem->OnMarkPendingKill();
}

void FFXSystemInterface::Destroy(FFXSystemInterface* FXSystem)
{
	MarkPendingKill(FXSystem);
}

void FFXSystemInterface::RegisterCustomFXSystem(const FName& InterfaceName, const FCreateCustomFXSystemDelegate& InCreateDelegate)
{
	CreateCustomFXDelegates.Add(InterfaceName, InCreateDelegate);
}

void FFXSystemInterface::UnregisterCustomFXSystem(const FName& InterfaceName)
{
	CreateCustomFXDelegates.Remove(InterfaceName);
}

void FFXSystemInterface::RegisterDefaultFXSystem(const FCreateDefaultFXSystemDelegate& InCreateDelegate)
{
	DefaultFXSystemDelegate = InCreateDelegate;
}

void FFXSystemInterface::UnregisterDefaultFXSystem()
{
	DefaultFXSystemDelegate.Unbind();
}
