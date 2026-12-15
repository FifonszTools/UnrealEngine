// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "FuelHostToolset.h"

#include "../ForeignContentMount.h"
#include "../Fuel.h"
#include "../FuelMinimalEngine.h"
#include "../FuelRendering.h"
#include "AssetCompilingManager.h"
#include "Commandlets/Commandlet.h"
#include "Components/DecalComponent.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneCaptureComponent2D.h"
#include "ContentStreaming.h"
#include "CoreGlobals.h"
#include "Editor.h"
#include "Engine/Engine.h"
#include "Engine/TextureRenderTarget2D.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "ImageCore.h"
#include "Misc/ScopeExit.h"
#include "RenderingThread.h"
#include "ShaderCompiler.h"
#include "TextureResource.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/CoreMisc.h"
#include "Misc/DateTime.h"
#include "Misc/EngineVersion.h"
#include "Misc/Paths.h"
#include "Misc/StringOutputDevice.h"
#include "UObject/Class.h"
#include "UObject/GarbageCollection.h"
#include "UObject/UObjectArray.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"

FUCMountPluginResult UFuelHostToolset::MountPlugin(const FString& PluginName)
{
	FUCMountPluginResult Result;
	Result.PluginName = PluginName;

	const FString Trimmed = PluginName.TrimStartAndEnd();
	if (Trimmed.IsEmpty())
	{
		Result.Error = TEXT("Plugin name was empty.");
		return Result;
	}

	TArray<FString> Mounted;
	const bool bOk = UE::ForeignContent::TryMountPluginByName(Trimmed, Result.Error, &Mounted);
	Result.bMounted = bOk;
	Result.MountedPaths = MoveTemp(Mounted);
	return Result;
}

void UFuelHostToolset::EnableGarbageCollectionForLongLivedSession()
{
	// CloseDisregardForGC check()s on a second call; the flag it flips (GIsInitialLoad) is what
	// CollectGarbage silently early-outs on.
	if (!GUObjectArray.IsOpenForDisregardForGC())
	{
		return;
	}
	const double StartTime = FPlatformTime::Seconds();
	// End "initial load": assemble every class's reference-token stream, root the boot set, and
	// clear GIsInitialLoad. The curated boot runs in lazy-CDO mode
	// (SetPreCreateCompiledInClassDefaultObjects(false)), and — with the matching engine change —
	// stream assembly honors that: it builds each schema purely from property reflection WITHOUT
	// force-creating the class's CDO. That is what makes this safe in a monolithic build, where
	// force-creating CDOs would run constructors of classes whose modules the curated boot never
	// loaded (they reach for absent content or unloaded modules and crash). CDOs stay lazy and are
	// created on first GetDefault<T>(), after the boot set was rooted, so nothing roots them
	// directly. They stay reachable from their UClass, which is a GC root by construction
	// (RF_MarkAsRootSet, see ConstructUClassNoInitHelper) and reports its CDO from
	// AddReferencedObjects. No Slate/DDC pre-init or out-of-lock pre-assembly is needed here
	// anymore precisely because no constructors run.
	GUObjectArray.CloseDisregardForGC();
	UE_LOGF(LogFuel, Display,
		"Garbage collection enabled for this long-lived session: token streams assembled, boot set rooted, CDOs left lazy (%.1fms).",
		(FPlatformTime::Seconds() - StartTime) * 1000.0);
}

FUCCollectGarbageResult UFuelHostToolset::CollectGarbage()
{
	FUCCollectGarbageResult Result;
	if (GUObjectArray.IsOpenForDisregardForGC())
	{
		// Single-shot session: the collector was deliberately never brought up (see
		// EnableGarbageCollectionForLongLivedSession) and ::CollectGarbage would silently skip.
		// Report honestly instead of pretending a collection happened.
		return Result;
	}
	Result.NumObjectsBefore = GUObjectArray.GetObjectArrayNumMinusAvailable();
	const double StartTime = FPlatformTime::Seconds();
	// Global-scope collector, not this method (same name). Keep-standalone, like every editor
	// collect: an RF_NoFlags collect in an editor-context process also reclaims the UCLASS
	// OBJECTS of loaded-but-idle modules (only RF_Standalone protects them), after which the
	// module manager's post-GC cleanup unloads the "empty" DLL and the deferred class registry
	// dangles — re-touching such a module then re-registers its classes and fatals. Deleted
	// assets still purge: deletion clears their Standalone flag.
	::CollectGarbage(RF_Standalone, /*bPerformFullPurge*/ true);
	Result.DurationMs = float((FPlatformTime::Seconds() - StartTime) * 1000.0);
	Result.NumObjectsAfter = GUObjectArray.GetObjectArrayNumMinusAvailable();
	Result.bCollected = true;
	return Result;
}

TArray<FString> UFuelHostToolset::ListCommandlets()
{
	TArray<FString> Names;
	UClass* CommandletBase = UCommandlet::StaticClass();
	for (TObjectIterator<UClass> It; It; ++It)
	{
		UClass* Class = *It;
		if (Class == CommandletBase)
		{
			continue;
		}
		if (Class->HasAnyClassFlags(CLASS_Abstract))
		{
			continue;
		}
		if (!Class->IsChildOf(CommandletBase))
		{
			continue;
		}
		FString Name = Class->GetName();
		if (Name.EndsWith(TEXT("Commandlet")))
		{
			Name.LeftChopInline(10, EAllowShrinking::No);
		}
		Names.Add(MoveTemp(Name));
	}
	Names.Sort();
	return Names;
}

FUCProcessInfo UFuelHostToolset::GetProcessInfo()
{
	FUCProcessInfo Info;
	Info.Pid = (int32)FPlatformProcess::GetCurrentProcessId();
	Info.ExecutablePath = FPaths::ConvertRelativePathToFull(
		FString(FPlatformProcess::ExecutablePath()));
	Info.EngineVersion = FEngineVersion::Current().ToString();
	Info.NowUtc = FDateTime::UtcNow().ToIso8601();
	return Info;
}

FUCRunCommandletResult UFuelHostToolset::RunCommandlet(const FString& CommandLine)
{
	// CommandLine is intentionally NOT sanitized: this is the general-purpose escape hatch that runs any
	// UCommandlet (the MCP equivalent of the -daemon's commandlet dispatch), so arbitrary engine switches
	// are the whole point. It is strictly more powerful than RunPython — RunPython's input guard is hygiene
	// for that typed convenience wrapper, not a security boundary. The MCP server binds 127.0.0.1 and the
	// entire toolset surface assumes a trusted local client; anyone who can reach it can already run any
	// commandlet (including PythonScript) and thus execute arbitrary code.
	FUCRunCommandletResult Result;

	const FString Trimmed = CommandLine.TrimStartAndEnd();
	if (Trimmed.IsEmpty())
	{
		Result.Error = TEXT("Command line was empty.");
		return Result;
	}

	// Mirror the -daemon dispatch normalization: a bare "Foo [args]" becomes
	// "-run=Foo [args]"; anything already starting with '-' is passed through
	// unchanged so callers can hand over a full -run= line.
	FString CommandletInput = Trimmed;
	if (Trimmed[0] != TEXT('-'))
	{
		int32 SpaceIdx = INDEX_NONE;
		if (Trimmed.FindChar(TEXT(' '), SpaceIdx))
		{
			CommandletInput = FString::Printf(TEXT("-run=%s %s"),
				*Trimmed.Left(SpaceIdx), *Trimmed.Mid(SpaceIdx + 1));
		}
		else
		{
			CommandletInput = FString::Printf(TEXT("-run=%s"), *Trimmed);
		}
	}

	const double Start = FPlatformTime::Seconds();
	Result.ExitCode = FFuel::RunCommandletFromCmdLine(CommandletInput, &Result.Diagnostics);
	Result.DurationMs = (FPlatformTime::Seconds() - Start) * 1000.0;
	Result.bOk = (Result.ExitCode == 0);

	// Match the daemon's per-run hygiene: reclaim whatever the commandlet churned so this
	// long-lived process doesn't bloat across repeated runs. Global-scope collector (this class's
	// CollectGarbage tool shadows the name); keep-standalone — see that tool for why anything
	// looser unloads live modules out from under the class registry. Real only in long-lived
	// sessions (single-shot runs never brought the collector up and this silently skips — fine,
	// that process is about to exit).
	::CollectGarbage(RF_Standalone);

	return Result;
}

FUCRunCommandletResult UFuelHostToolset::RunPython(const FString& ScriptPath)
{
	FUCRunCommandletResult Result;

	FString NormalizedPath = ScriptPath.TrimStartAndEnd();
	if (NormalizedPath.IsEmpty())
	{
		Result.Error = TEXT("Script path was empty.");
		return Result;
	}

	// Forward slashes dodge FParse::QuotedString's backslash-escape handling, so a
	// Windows "C:\..." path survives intact. Windows accepts '/' in file paths.
	NormalizedPath.ReplaceInline(TEXT("\\"), TEXT("/"), ESearchCase::CaseSensitive);

	// ScriptPath is an externally-supplied MCP argument embedded into a quoted -Script="..." value.
	// A double-quote would close that value early and let extra command-line args inject into the
	// commandlet dispatch. A legitimate file path never contains one, so reject it outright.
	if (NormalizedPath.Contains(TEXT("\""), ESearchCase::CaseSensitive))
	{
		Result.Error = TEXT("Script path contains an invalid character (double-quote).");
		return Result;
	}

	const FString CmdLine = FString::Printf(
		TEXT("-run=PythonScript -Script=\"%s\""), *NormalizedPath);

	const double Start = FPlatformTime::Seconds();
	Result.ExitCode = FFuel::RunCommandletFromCmdLine(CmdLine, &Result.Diagnostics);
	Result.DurationMs = (FPlatformTime::Seconds() - Start) * 1000.0;
	Result.bOk = (Result.ExitCode == 0);

	// See RunCommandlet's collect above.
	::CollectGarbage(RF_Standalone);

	return Result;
}

FFuelEnsureRenderingResult UFuelHostToolset::EnsureRendering()
{
	FFuelEnsureRenderingResult Result;
	const double StartTime = FPlatformTime::Seconds();
	Result.bRenderingAvailable = UE::Fuel::EnsureRendering(&Result.Error);
	Result.DurationMs = float((FPlatformTime::Seconds() - StartTime) * 1000.0);
	return Result;
}

FString UFuelHostToolset::PrepareWorldForRendering(UWorld* World)
{
	FString Error;
	if (!World)
	{
		Error = TEXT("No world given.");
	}
	else if (UE::Fuel::EnsureRendering(&Error))
	{
		UE::Fuel::PrepareWorldForRendering(World, &Error);
	}
	return Error;
}

FString UFuelHostToolset::RenderSceneCapture(USceneCaptureComponent2D* Capture, int32 NumFrames)
{
	if (!Capture || !Capture->TextureTarget)
	{
		return Capture ? TEXT("The capture has no texture target.") : TEXT("No capture given.");
	}
	const FString Error = PrepareWorldForRendering(Capture->GetWorld());
	if (!Error.IsEmpty())
	{
		return Error;
	}

	auto RenderFrame = [Capture]()
	{
		++GFrameCounter;
		++GFrameNumber;
		FCoreDelegates::OnBeginFrame.Broadcast();
		ENQUEUE_RENDER_COMMAND(FuelRenderSceneCaptureBeginFrame)([](FRHICommandListImmediate& RHICmdList)
		{
			++GFrameNumberRenderThread;
			FCoreDelegates::OnBeginFrameRT.Broadcast();
		});
		Capture->CaptureScene();
		GShaderCompilingManager->ProcessAsyncResults(/*bLimitExecutionTime*/ true, /*bBlockOnGlobalShaderCompletion*/ false);
		ENQUEUE_RENDER_COMMAND(FuelRenderSceneCaptureEndFrame)([](FRHICommandListImmediate& RHICmdList)
		{
			FCoreDelegates::OnEndFrameRT.Broadcast();
			RHICmdList.EndFrame();
		});
		FCoreDelegates::OnEndFrame.Broadcast();
	};

	// A frame drawn while its materials compile uses the default material, so draw until nothing new is queued
	for (int32 Pass = 0; Pass < 20; ++Pass)
	{
		for (int32 Frame = 0; Frame < 3; ++Frame)
		{
			RenderFrame();
		}
		FlushRenderingCommands();
		if (!GShaderCompilingManager->IsCompiling())
		{
			break;
		}
		GShaderCompilingManager->FinishAllCompilation();
	}
	FAssetCompilingManager::Get().FinishAllCompilation();
	for (int32 Frame = 0; Frame < NumFrames; ++Frame)
	{
		RenderFrame();
	}
	FlushRenderingCommands();
	return FString();
}

namespace UE::FuelHostToolset::Private
{
	// Sky domes and backdrops would frame the level from kilometres away
	constexpr double MaxFramedComponentRadius = 100000.0;

	bool MatchesActor(const AActor& Actor, const FString& Name)
	{
		return Actor.GetActorLabel().Equals(Name, ESearchCase::IgnoreCase) || Actor.GetName().Equals(Name, ESearchCase::IgnoreCase);
	}

	// Only what a game camera draws: editor sprites and arrows can sit far from anything visible
	FBox GetRenderedBounds(const AActor& Actor, bool bSkipHuge)
	{
		FBox Bounds(ForceInit);
		Actor.ForEachComponent<USceneComponent>(/*bIncludeFromChildActors*/ true, [&Bounds, bSkipHuge](const USceneComponent* Component)
		{
			const UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Component);
			if (!Primitive && !Component->IsA<UDecalComponent>())
			{
				return;
			}
			if (!Component->IsRegistered() || !Component->IsVisible() || Component->bHiddenInGame || Component->IsEditorOnly())
			{
				return;
			}
			if (bSkipHuge && Component->Bounds.SphereRadius >= MaxFramedComponentRadius)
			{
				return;
			}
			Bounds += Component->Bounds.GetBox();
		});
		return Bounds;
	}

	// Bounds of the named actors, or of every visible actor when Names is empty. Names that match no actor go to OutUnknownNames.
	FBox GetFramedBounds(UWorld& World, const TArray<FString>& Names, TArray<FString>& OutUnknownNames)
	{
		FBox Bounds(ForceInit);
		TSet<FString> FoundNames;
		for (TActorIterator<AActor> It(&World); It; ++It)
		{
			AActor* Actor = *It;
			if (Actor->IsHidden() || Actor->IsEditorOnly())
			{
				continue;
			}
			bool bFramed = Names.IsEmpty();
			for (const FString& Name : Names)
			{
				if (MatchesActor(*Actor, Name))
				{
					FoundNames.Add(Name);
					bFramed = true;
				}
			}
			if (!bFramed)
			{
				continue;
			}
			const FBox ActorBounds = GetRenderedBounds(*Actor, /*bSkipHuge*/ Names.IsEmpty());
			if (ActorBounds.IsValid)
			{
				Bounds += ActorBounds;
			}
		}
		for (const FString& Name : Names)
		{
			if (!FoundNames.Contains(Name))
			{
				OutUnknownNames.Add(Name);
			}
		}
		return Bounds;
	}

	// From above and in front, far enough back that the bounds' sphere fits the narrower field of view
	FTransform FrameBounds(const FBox& Bounds, float HorizontalFOV, int32 Width, int32 Height)
	{
		const double HalfHorizontal = FMath::DegreesToRadians(HorizontalFOV * 0.5);
		const double HalfVertical = FMath::Atan(FMath::Tan(HalfHorizontal) * Height / Width);
		const double Radius = FMath::Max(Bounds.GetExtent().Size(), 1.0);
		// Small bounds would otherwise sit inside the near clipping plane
		const double Distance = FMath::Max(Radius * 1.05 / FMath::Sin(FMath::Min(HalfHorizontal, HalfVertical)), Radius + 2.0 * GNearClippingPlane);
		const FRotator Rotation(-25.0, 180.0 + 35.0, 0.0);
		return FTransform(Rotation, Bounds.GetCenter() - Rotation.Vector() * Distance);
	}

	void CaptureLevel(
		FFuelCaptureLevelResult& Result,
		const TOptional<FTransform>& CameraTransform,
		const TArray<FString>& FrameActors,
		float FieldOfView,
		int32 Width,
		int32 Height)
	{
		if (!FMath::IsFinite(FieldOfView) || FieldOfView < 5.0f || FieldOfView > 170.0f)
		{
			Result.Error = TEXT("FieldOfView must be between 5 and 170 degrees.");
			return;
		}
		if (Width < 16 || Width > 3840 || Height < 16 || Height > 2160)
		{
			Result.Error = TEXT("Width must be between 16 and 3840 and Height between 16 and 2160.");
			return;
		}
		if (CameraTransform.IsSet() && (CameraTransform->ContainsNaN() || !CameraTransform->GetRotation().IsNormalized()))
		{
			Result.Error = TEXT("CameraTransform must be finite with a normalized rotation.");
			return;
		}

		UWorld* World = GEditor ? GEditor->GetEditorWorldContext().World() : nullptr;
		if (!World)
		{
			Result.Error = TEXT("There is no editor level to capture.");
			return;
		}
		// The world this process starts with is a placeholder that never renders
		if (!World->IsInitialized())
		{
			Result.Error = TEXT("No level is loaded. Load or create a level first, for example with EditorLoadingAndSavingUtils.load_map.");
			return;
		}

		// Checked before rendering comes up, which can take minutes
		if (!CameraTransform.IsSet() && !FrameActors.IsEmpty())
		{
			TArray<FString> UnknownNames;
			GetFramedBounds(*World, FrameActors, UnknownNames);
			if (!UnknownNames.IsEmpty())
			{
				Result.Error = FString::Printf(TEXT("No actor has the label or name: %s."), *FString::Join(UnknownNames, TEXT(", ")));
				return;
			}
		}

		if (!UE::Fuel::EnsureRendering(&Result.Error) || !UE::Fuel::PrepareWorldForRendering(World, &Result.Error))
		{
			return;
		}

		if (CameraTransform.IsSet())
		{
			Result.CameraTransform = CameraTransform.GetValue();
		}
		else
		{
			// Pending mesh builds change bounds
			FAssetCompilingManager::Get().FinishAllCompilation();
			TArray<FString> UnknownNames;
			const FBox Bounds = GetFramedBounds(*World, FrameActors, UnknownNames);
			if (!Bounds.IsValid)
			{
				Result.Error = FrameActors.IsEmpty() ? TEXT("The level has nothing visible to frame.") : TEXT("The actors have no visible components to frame.");
				return;
			}
			Result.CameraTransform = FrameBounds(Bounds, FieldOfView, Width, Height);
		}

		UTextureRenderTarget2D* RenderTarget = NewObject<UTextureRenderTarget2D>(GetTransientPackage(), NAME_None, RF_Transient);
		// The tonemapper encodes for TargetGamma, and a linear target keeps the hardware from encoding again
		RenderTarget->TargetGamma = GEngine->GetDisplayGamma();
		RenderTarget->InitCustomFormat(Width, Height, PF_B8G8R8A8, /*bForceLinearGamma*/ true);
		RenderTarget->UpdateResourceImmediate(/*bClearRenderTarget*/ true);

		// Not owned by an actor, so the level is not changed and has nothing to save
		USceneCaptureComponent2D* Capture = NewObject<USceneCaptureComponent2D>(GetTransientPackage(), NAME_None, RF_Transient);
		Capture->bCaptureEveryFrame = true;
		Capture->bCaptureOnMovement = false;
		Capture->CaptureSource = SCS_FinalColorLDR;
		Capture->FOVAngle = FieldOfView;
		Capture->TextureTarget = RenderTarget;
		Capture->SetWorldTransform(Result.CameraTransform);
		Capture->RegisterComponentWithWorld(World);
		ON_SCOPE_EXIT
		{
			Capture->DestroyComponent();
			RenderTarget->ReleaseResource();
		};

		// Only viewports tell texture streaming where they look, so the capture's view is added for the length of the capture
		const float FOVScreenSize = float(Width / FMath::Tan(FMath::DegreesToRadians(FieldOfView * 0.5)));
		IStreamingManager::Get().AddViewInformation(Result.CameraTransform.GetLocation(), float(Width), FOVScreenSize,
			/*BoostFactor*/ 1.0f, /*bOverrideLocation*/ false, /*Duration*/ 30.0f, /*InActorToBoost*/ nullptr, World);

		// Frames drawn while materials compile use the default material, so draw until nothing new is queued
		constexpr float FrameSeconds = 1.0f / 30.0f;
		for (int32 Pass = 0; Pass < 20; ++Pass)
		{
			for (int32 Frame = 0; Frame < 3; ++Frame)
			{
				UE::Fuel::TickRendering(FrameSeconds);
				++Result.NumFramesRendered;
			}
			FlushRenderingCommands();
			if (!GShaderCompilingManager->IsCompiling() && FAssetCompilingManager::Get().GetNumRemainingAssets() == 0)
			{
				break;
			}
			GShaderCompilingManager->FinishAllCompilation();
			FAssetCompilingManager::Get().FinishAllCompilation();
		}
		IStreamingManager::Get().StreamAllResources(/*TimeLimit*/ 5.0f);
		// Auto exposure and temporal effects settle over time
		for (int32 Frame = 0; Frame < 30; ++Frame)
		{
			UE::Fuel::TickRendering(FrameSeconds);
			++Result.NumFramesRendered;
		}
		FlushRenderingCommands();

		FTextureRenderTargetResource* Resource = RenderTarget->GameThread_GetRenderTargetResource();
		TArray<FColor> Pixels;
		if (!Resource || !Resource->ReadPixels(Pixels) || Pixels.Num() != Width * Height)
		{
			Result.Error = TEXT("Reading the rendered image back failed.");
			return;
		}
		FToolsetImage Image;
		if (!Image.SetFromImageView(FImageView(Pixels.GetData(), Width, Height), /*bForceOpaque*/ true))
		{
			Result.Error = TEXT("Encoding the rendered image as PNG failed.");
			return;
		}
		Image.CameraPosition = Result.CameraTransform.GetLocation();
		Image.CameraRotation = Result.CameraTransform.Rotator();
		Image.FOVDegrees = FieldOfView;
		Result.Image = MoveTemp(Image);
		Result.Width = Width;
		Result.Height = Height;
	}
}

FFuelCaptureLevelResult UFuelHostToolset::CaptureLevel(
	TOptional<FTransform> CameraTransform,
	TOptional<TArray<FString>> FrameActors,
	float FieldOfView,
	int32 Width,
	int32 Height)
{
	FFuelCaptureLevelResult Result;
	const double StartTime = FPlatformTime::Seconds();
	UE::FuelHostToolset::Private::CaptureLevel(Result, CameraTransform, FrameActors.Get(TArray<FString>()), FieldOfView, Width, Height);
	Result.DurationMs = float((FPlatformTime::Seconds() - StartTime) * 1000.0);
	return Result;
}

FFuelCreatePlayWorldResult UFuelHostToolset::CreatePlayWorld()
{
	FFuelCreatePlayWorldResult Result;
	if (UFuelMinimalEngine* MinimalEngine = Cast<UFuelMinimalEngine>(GEngine))
	{
		Result.PlayWorld = MinimalEngine->GetPlayWorlds().CreatePlayWorld(&Result.Error);
	}
	else
	{
		Result.Error = TEXT("CreatePlayWorld requires the Fuel minimal engine (-minimalengine).");
	}
	return Result;
}

FString UFuelHostToolset::TickWorld(UWorld* World, float DeltaSeconds, int32 NumFrames)
{
	FString Error;
	if (UFuelMinimalEngine* MinimalEngine = Cast<UFuelMinimalEngine>(GEngine))
	{
		MinimalEngine->GetPlayWorlds().TickWorld(World, DeltaSeconds, NumFrames, &Error);
	}
	else
	{
		Error = TEXT("TickWorld requires the Fuel minimal engine (-minimalengine).");
	}
	return Error;
}

FString UFuelHostToolset::DestroyPlayWorld(UWorld* World)
{
	FString Error;
	if (UFuelMinimalEngine* MinimalEngine = Cast<UFuelMinimalEngine>(GEngine))
	{
		MinimalEngine->GetPlayWorlds().DestroyPlayWorld(World, &Error);
	}
	else
	{
		Error = TEXT("DestroyPlayWorld requires the Fuel minimal engine (-minimalengine).");
	}
	return Error;
}

FUCExecConsoleCommandResult UFuelHostToolset::ExecConsoleCommand(const FString& Command)
{
	FUCExecConsoleCommandResult Result;

	const FString Trimmed = Command.TrimStartAndEnd();
	if (Trimmed.IsEmpty())
	{
		Result.Error = TEXT("Console command was empty.");
		return Result;
	}
	Result.Command = Trimmed;

	// Capture whatever the command prints (CVar value reports, command output) so it comes back in the
	// reply instead of only landing in the log.
	FStringOutputDevice Capture;
	Capture.SetAutoEmitLineTerminator(true);

	// Headless dispatch, mirroring MultiUserServer's console executor: the console manager handles CVars
	// and FAutoConsoleCommand-style commands; self-registered execs catch the rest. There is no World and
	// no live GEngine to route through during the -mcp idle loop, so this is the full path that's reachable.
	UWorld* World = nullptr;
	bool bHandled = IConsoleManager::Get().ProcessUserConsoleInput(*Trimmed, Capture, World);
	if (!bHandled)
	{
		bHandled |= FSelfRegisteringExec::StaticExec(World, *Trimmed, Capture);
	}

	Result.bHandled = bHandled;
	Result.Output = MoveTemp(Capture);
	Result.bOk = true;
	return Result;
}

FUCShutdownResult UFuelHostToolset::Shutdown()
{
	FUCShutdownResult Result;
	UE_LOGF(LogFuel, Display, "Shutdown requested via MCP; exiting after this reply.");
	// The -mcp idle loop (RunMcpIdle) polls IsEngineExitRequested() each tick and returns,
	// which runs normal teardown and drops the sentinel marker.
	RequestEngineExit(TEXT("Fuel MCP Shutdown tool"));
	Result.bOk = true;
	Result.Message = TEXT("Engine exit requested; process will terminate momentarily.");
	return Result;
}

bool UFuelHostToolset::IsToolsetHidden_Implementation(const TScriptInterface<IToolsetPermissionProvider>& Provider) const
{
	return Provider->IsRestricted();
}
