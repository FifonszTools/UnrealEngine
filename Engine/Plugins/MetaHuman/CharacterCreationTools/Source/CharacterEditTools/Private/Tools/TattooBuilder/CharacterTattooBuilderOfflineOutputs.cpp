// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tools/TattooBuilder/CharacterEditTattooBuilderTool.h"

#include "CharacterEditToolsLog.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/TextureRenderTarget2D.h"
#include "HAL/PlatformTime.h"
#include "Misc/ScopeExit.h"
#include "UObject/Package.h"
#include "UObject/StrongObjectPtr.h"

#define LOCTEXT_NAMESPACE "CharacterTattooBuilderOfflineOutputs"

/**
 * Offline generation for Assembly: the maps are a pure function of the recipe. A transient tool is
 * initialized from the request in offline mode (FCharacterTattooBuilderToolInitParams::bOfflineGeneration), so the rules and the compositor
 * are exactly the live tool's, but it has no live targets, runs no realtime composite and has no picker; nothing is bound, ticked
 * or registered, and the tool's revisions never meet a live tool's. Runtime-safe: no editor service is used.
 */
namespace UE::CharacterEditTools::Tattoo::Private::OfflineOutputs
{
	const FName OfflineToolName(TEXT("TattooBuilderOffline"));
	/** Stamp projections get this long to land before the checks. */
	constexpr float ProjectionWaitSeconds = 60.f;

	/**
	 * An offline tool set up from InRequest: initialized with the request's state (never the config's initial tattoos), with the
	 * request's surface meshes, and when bInGenerate on the requested compositor backend (validation needs no compositor). Stamps are
	 * projected by the call that needs them (GenerateOutputs, ValidateForAssembly). Null + OutError on failure. The caller shuts the
	 * tool down.
	 */
	TStrongObjectPtr<UCharacterEditTattooBuilderTool> MakeOfflineTool(const FCharacterTattooBuilderOfflineRequest& InRequest, bool bInGenerate, FText& OutError)
	{
		OutError = FText::GetEmpty();
		if (!InRequest.Config)
		{
			OutError = LOCTEXT("NoConfig", "The tattoo request has no Tattoo Builder config.");
			return nullptr;
		}
		for (const TPair<FName, TObjectPtr<USkeletalMesh>>& Pair : InRequest.SurfaceMeshes)
		{
			if (!InRequest.Config->FindSurface(Pair.Key))
			{
				OutError = FText::Format(LOCTEXT("UnknownSurface", "There is no tattoo surface '{0}'."), FText::FromName(Pair.Key));
				return nullptr;
			}
		}

		TStrongObjectPtr<UCharacterEditTattooBuilderTool> Tool(NewObject<UCharacterEditTattooBuilderTool>(GetTransientPackage(), NAME_None, RF_Transient));
		FCharacterTattooBuilderToolInitParams Params;
		Params.Config = InRequest.Config;
		Params.InitialState = InRequest.State;
		Params.BodyId = InRequest.BodyId;
		Params.ToolName = OfflineToolName;
		Params.bOfflineGeneration = true;
		// The assembly's solved meshes: stamps project on the same live bind-pose geometry as in the editor. A topology
		// mismatch is not a failure; the surface data's reference geometry is used, as in the live tool. One snapshot build.
		Params.SurfaceMeshes = InRequest.SurfaceMeshes;
		Params.SurfaceOutputSettings = InRequest.SurfaceOutputSettings;
		Tool->Initialize(Params);

		if (bInGenerate && !Tool->SetCompositorBackend(InRequest.CompositorBackend, OutError))
		{
			Tool->Shutdown();
			return nullptr;
		}

		if (!Tool->WaitForIdle(ProjectionWaitSeconds))
		{
			OutError = FText::Format(LOCTEXT("WaitTimedOut", "The tattoo stamps did not finish projecting within {0} s."), FText::AsNumber(ProjectionWaitSeconds));
			Tool->Shutdown();
			return nullptr;
		}
		return Tool;
	}
}

bool UCharacterEditTattooBuilderTool::GenerateOutputsForState(const FCharacterTattooBuilderOfflineRequest& InRequest, TArray<FCharacterTattooBuilderSurfaceOutput>& OutOutputs, FText& OutError)
{
	using namespace UE::CharacterEditTools::Tattoo::Private::OfflineOutputs;

	OutOutputs.Reset();
	const double StartSeconds = FPlatformTime::Seconds();
	const TStrongObjectPtr<UCharacterEditTattooBuilderTool> Tool = MakeOfflineTool(InRequest, /*bInGenerate*/ true, OutError);
	const double SetupSeconds = FPlatformTime::Seconds();
	if (!Tool)
	{
		UE_LOGF(LogCharacterEditTools, Display, "Tattoo builder: offline outputs refused: %ls", *OutError.ToString());
		return false;
	}
	ON_SCOPE_EXIT
	{
		// Flushes the compositor's own completions only; the outputs below are outered elsewhere and survive.
		Tool->Shutdown();
	};

	// The maps are made at the requested size, so the UV guard samples at that size too.
	if (!Tool->ValidateForAssemblyAt(InRequest.Resolution, OutError))
	{
		UE_LOGF(LogCharacterEditTools, Display, "Tattoo builder: offline outputs refused: %ls", *OutError.ToString());
		return false;
	}

	UObject* const Outer = InRequest.Outer ? InRequest.Outer.Get() : GetTransientPackage();
	if (!Tool->GenerateOutputs(InRequest.Resolution, Outer, OutOutputs, OutError))
	{
		OutOutputs.Reset();
		UE_LOGF(LogCharacterEditTools, Warning, "Tattoo builder: offline outputs failed: %ls", *OutError.ToString());
		return false;
	}


	// Surfaces can differ in size (the mapping's output settings).
	TArray<FString> Sizes;
	for (const FCharacterTattooBuilderSurfaceOutput& Output : OutOutputs)
	{
		Sizes.Add(FString::Printf(TEXT("%s %d"), *Output.Surface.ToString(), Output.Color ? static_cast<int32>(Output.Color->SizeX) : 0));
	}
	UE_LOGF(LogCharacterEditTools, Display, "Tattoo builder: offline outputs for body '%ls' (%d layers, %ls, %ls) in %.3f s (tool setup %.1f ms)",
		*InRequest.BodyId.ToString(), InRequest.State.Layers.Num(), *FString::Join(Sizes, TEXT(", ")),
		*UEnum::GetValueAsString(InRequest.CompositorBackend), FPlatformTime::Seconds() - StartSeconds,
		(SetupSeconds - StartSeconds) * 1000.0);
	OutError = FText::GetEmpty();
	return true;
}

bool UCharacterEditTattooBuilderTool::ValidateStateForAssembly(const FCharacterTattooBuilderOfflineRequest& InRequest, FText& OutReason)
{
	using namespace UE::CharacterEditTools::Tattoo::Private::OfflineOutputs;

	const TStrongObjectPtr<UCharacterEditTattooBuilderTool> Tool = MakeOfflineTool(InRequest, /*bInGenerate*/ false, OutReason);
	if (!Tool)
	{
		return false;
	}
	const bool bValid = Tool->ValidateForAssemblyAt(InRequest.Resolution, OutReason);
	Tool->Shutdown();
	return bValid;
}

#undef LOCTEXT_NAMESPACE
