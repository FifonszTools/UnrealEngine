// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "FuelWorlds.h"

#include "AssetCompilingManager.h"
#include "Components/SceneCaptureComponent.h"
#include "Components/SkyLightComponent.h"
#include "Containers/Array.h"
#include "CoreGlobals.h"
#include "Engine/Engine.h"
#include "Engine/GameInstance.h"
#include "Engine/World.h"
#include "Fuel.h"
#include "FuelMinimalEngine.h"
#include "FuelRendering.h"
#include "GameMapsSettings.h"
#include "HAL/PlatformTime.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "OnDemandModules.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "RHI.h"
#include "RenderingThread.h"
#include "SceneInterface.h"
#include "Settings/LevelEditorPlaySettings.h"
#include "ShaderCompiler.h"
#include "ShowFlags/PostProcessShowFlags.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectIterator.h"

namespace UE::Fuel
{
	namespace WorldsPrivate
	{
		bool Fail(FString* OutError, const TCHAR* Operation, const FString& Reason)
		{
			UE_LOGF(LogFuel, Error, "%ls failed: %ls", Operation, *Reason);
			if (OutError)
			{
				*OutError = Reason;
			}
			return false;
		}

		bool IsLiveInitializedWorld(const UWorld* World)
		{
			return IsValid(World) && !World->IsTemplate() && World->IsInitialized() && !World->bIsTearingDown;
		}

		class FScopedWorldContextGlobals
		{
		public:
			FScopedWorldContextGlobals(UWorld* InWorld, bool bInIsPlayInEditorWorld)
				: SavedWorld(GWorld)
				, bSavedIsPlayInEditorWorld(GIsPlayInEditorWorld)
			{
				GWorld = InWorld;
				GIsPlayInEditorWorld = bInIsPlayInEditorWorld;
			}

			~FScopedWorldContextGlobals()
			{
				GWorld = SavedWorld;
				GIsPlayInEditorWorld = bSavedIsPlayInEditorWorld;
			}

			UE_NONCOPYABLE(FScopedWorldContextGlobals);

		private:
			UWorld* SavedWorld;
			bool bSavedIsPlayInEditorWorld;
		};

		// Native game-instance classes may live in game modules Fuel did not start at boot; attempt to start
		// their owning module on demand before falling back to UGameInstance.
		UClass* ResolveGameInstanceClass()
		{
			const FSoftClassPath& ClassPath = GetDefault<UGameMapsSettings>()->GameInstanceClass;
			UClass* GameInstanceClass = nullptr;
			if (ClassPath.IsValid())
			{
				const FString LongPackageName = ClassPath.GetLongPackageName();
				if (FPackageName::IsScriptPackage(LongPackageName))
				{
					GameInstanceClass = ClassPath.ResolveClass();
					if (!GameInstanceClass && OnDemandModules::StartModule(FPackageName::GetShortFName(LongPackageName), TEXT("game instance class")))
					{
						GameInstanceClass = ClassPath.ResolveClass();
					}
				}
				else
				{
					GameInstanceClass = ClassPath.TryLoadClass<UGameInstance>();
				}
			}
			if (!GameInstanceClass || !GameInstanceClass->IsChildOf<UGameInstance>())
			{
				if (ClassPath.IsValid())
				{
					UE_LOGF(LogFuel, Warning, "Game instance class %ls is not available; using UGameInstance", *ClassPath.ToString());
				}
				GameInstanceClass = UGameInstance::StaticClass();
			}
			return GameInstanceClass;
		}

		// A world initialized while a commandlet runs (including -run=PythonScript) skips FFXSystemInterface
		// creation in UWorld::CreateFXSystem, which would stall Niagara components indefinitely.
		void EnsureFXSystemForWorld(UWorld& World)
		{
			if (!World.FXSystem && World.Scene && World.Scene->GetRenderScene())
			{
				TGuardValue<bool> NotRunningCommandlet(PRIVATE_GIsRunningCommandlet, false);
				World.CreateFXSystem();
			}
		}

		// USceneCaptureComponent::USceneCaptureComponent disables MotionBlur and SeparateTranslucency for
		// one-shot captures that lack consecutive-frame history; re-enable them here so stepped captures
		// match an ESFIM_Game viewport (including Niagara translucent particles).
		void ApplyPlayWorldCaptureDefaults(USceneCaptureComponent& Capture)
		{
			ApplyGameViewCaptureDefaults(Capture);
			FPostProcessShowFlags& PostProcessShowFlags = Capture.ShowFlags.AsMutable<FPostProcessShowFlags>();
			PostProcessShowFlags.SetSeparateTranslucency(true);
			PostProcessShowFlags.SetMotionBlur(true);
		}

		void FlushPendingCompilation()
		{
			const bool bShadersCompiling = GShaderCompilingManager && GShaderCompilingManager->IsCompiling();
			if (FAssetCompilingManager::Get().GetNumRemainingAssets() > 0 || bShadersCompiling)
			{
				const double StartSeconds = FPlatformTime::Seconds();
				FAssetCompilingManager::Get().FinishAllCompilation();
				if (GShaderCompilingManager)
				{
					GShaderCompilingManager->FinishAllCompilation();
				}
				UE_LOGF(LogFuel, Log, "Fuel worlds: waited %.1f ms for pending shader and asset compilation",
					(FPlatformTime::Seconds() - StartSeconds) * 1000.0);
			}
		}
	}

	FPlayWorlds::FPlayWorlds(UFuelMinimalEngine& InEngine)
		: Engine(&InEngine)
	{
	}

	int32 FPlayWorlds::AllocatePIEInstanceId() const
	{
		check(Engine);
		// Start from 0 so UUnrealEditorSubsystem::GetGameWorld() (which queries PIEInstance 0) finds
		// the play world across repeated create/destroy cycles while concurrent play worlds get distinct IDs.
		int32 CandidateId = 0;
		while (Engine->GetWorldContextFromPIEInstance(CandidateId) != nullptr)
		{
			++CandidateId;
		}
		return CandidateId;
	}

	void FPlayWorlds::PruneStaleCaptureDefaults()
	{
		for (auto It = CapturesWithDefaults.CreateIterator(); It; ++It)
		{
			if (!It->ResolveObjectPtr())
			{
				It.RemoveCurrent();
			}
		}
	}

	// Headless teardown of a single PIE session (used both by DestroyPlayWorld and by CreatePlayWorld on partial failure).
	void FPlayWorlds::TeardownPlayWorld(UWorld* World, UGameInstance* OwningGameInstance, int32 PIEInstanceId, const EPlayWorldTeardownFlags TeardownFlags)
	{
		using namespace WorldsPrivate;
		check(IsInGameThread());
		check(Engine);

		if (IsRenderingAvailable())
		{
			FlushRenderingCommands();
		}
		FlushAsyncLoading();

		{
			FScopedWorldContextGlobals ScopedGlobals(World, true);
			FTemporaryPlayInEditorIDOverride PlayInEditorID(PIEInstanceId);

			if (OwningGameInstance)
			{
				FWorldDelegates::OnPIEEnded.Broadcast(OwningGameInstance);
			}

			if (World)
			{
				World->BeginTearingDown();
				World->bIsLevelStreamingFrozen = false;
				World->SetShouldForceUnloadStreamingLevels(true);
				World->FlushLevelStreaming();
				World->EndPlay(EEndPlayReason::EndPlayInEditor);
			}

			if (OwningGameInstance)
			{
				const FWorldContext* Context = OwningGameInstance->GetWorldContext();
				const FName ContextHandle = Context ? Context->ContextHandle : NAME_None;
				OwningGameInstance->Shutdown();
				if (!World && ContextHandle != NAME_None)
				{
					Engine->DestroyWorldContextByHandle(ContextHandle);
				}
			}

			if (World)
			{
				if (FPhysScene* PhysScene = World->GetPhysicsScene())
				{
					PhysScene->WaitPhysScenes();
				}
				World->CleanupWorld();
				Engine->ShutdownWorldNetDriver(World);
				Engine->DestroyWorldContext(World);
				World->RemoveFromRoot();
			}
		}

		if (OwningGameInstance)
		{
			OwningGameInstance->RemoveFromRoot();
		}

		if (Engine->PlayWorld == World)
		{
			Engine->PlayWorld = nullptr;
		}
		const bool bClearPIEPackageNames = EnumHasAnyFlags(TeardownFlags, EPlayWorldTeardownFlags::ClearPIEPackageNames);
		if (bClearPIEPackageNames)
		{
			Engine->bIsSimulatingInEditor = false;
		}
		GWorld = Engine->GetEditorWorldContext(false).World();
		GIsPlayInEditorWorld = false;

		if (bClearPIEPackageNames)
		{
			FSoftObjectPath::ClearPIEPackageNames();
		}

		PruneStaleCaptureDefaults();

		if (EnumHasAnyFlags(TeardownFlags, EPlayWorldTeardownFlags::CollectGarbage))
		{
			// Keep-standalone, matching UFuelHostToolset::CollectGarbage.
			CollectGarbage(RF_Standalone, /*bPerformFullPurge*/ true);
		}
	}

	UWorld* FPlayWorlds::CreatePlayWorld(FString* OutError)
	{
		using namespace WorldsPrivate;
		check(IsInGameThread());
		check(Engine);
		const TCHAR* const Operation = TEXT("CreatePlayWorld");

		UWorld* EditorWorld = Engine->GetEditorWorldContext(false).World();
		if (!IsLiveInitializedWorld(EditorWorld))
		{
			Fail(OutError, Operation, TEXT("editor world is not live and initialized; load a level first"));
			return nullptr;
		}

		const double StartSeconds = FPlatformTime::Seconds();
		const int32 PIEInstanceId = AllocatePIEInstanceId();

		FGameInstancePIEParameters Parameters;
		Parameters.bSimulateInEditor = true;
		Parameters.bAnyBlueprintErrors = false;
		Parameters.bStartInSpectatorMode = false;
		Parameters.bRunAsDedicated = false;
		Parameters.bIsPrimaryPIEClient = ManagedPlayWorlds.IsEmpty();
		Parameters.PIEStartTime = StartSeconds;
		Parameters.WorldFeatureLevel = IsRenderingAvailable() ? GMaxRHIFeatureLevel : EditorWorld->GetFeatureLevel();
		Parameters.EditorPlaySettings = GetMutableDefault<ULevelEditorPlaySettings>();
		Parameters.NetMode = PIE_Standalone;

		// Root across InitializeForPlayInEditor because duplication triggers CollectGarbage before the world context holds it.
		UGameInstance* NewGameInstance = NewObject<UGameInstance>(Engine, ResolveGameInstanceClass());
		NewGameInstance->AddToRoot();

		const EPlayWorldTeardownFlags FailureTeardownFlags = ManagedPlayWorlds.IsEmpty()
			? (EPlayWorldTeardownFlags::ClearPIEPackageNames | EPlayWorldTeardownFlags::CollectGarbage)
			: EPlayWorldTeardownFlags::CollectGarbage;

		UWorld* NewPlayWorld = nullptr;
		{
			FScopedWorldContextGlobals ScopedGlobals(nullptr, true);
			FTemporaryPlayInEditorIDOverride PlayInEditorID(PIEInstanceId);

			const FGameInstancePIEResult InitializeResult = NewGameInstance->InitializeForPlayInEditor(PIEInstanceId, Parameters);
			NewPlayWorld = NewGameInstance->GetWorld();
			if (!InitializeResult.IsSuccess() || !NewPlayWorld)
			{
				TeardownPlayWorld(NewPlayWorld, NewGameInstance, PIEInstanceId, FailureTeardownFlags);
				Fail(OutError, Operation, InitializeResult.FailureReason.IsEmpty()
					? TEXT("InitializeForPlayInEditor did not create a play world")
					: InitializeResult.FailureReason.ToString());
				return nullptr;
			}

			GWorld = NewPlayWorld;
			Engine->bIsSimulatingInEditor = true;

			if (IsRenderingAvailable())
			{
				FString RenderingError;
				if (!PrepareWorldForRendering(NewPlayWorld, &RenderingError))
				{
					TeardownPlayWorld(NewPlayWorld, NewGameInstance, PIEInstanceId, FailureTeardownFlags);
					Fail(OutError, Operation, RenderingError);
					return nullptr;
				}
				EnsureFXSystemForWorld(*NewPlayWorld);
			}

			const FGameInstancePIEResult StartResult = NewGameInstance->StartPlayInEditorGameInstance(/*LocalPlayer*/ nullptr, Parameters);
			if (!StartResult.IsSuccess())
			{
				TeardownPlayWorld(NewPlayWorld, NewGameInstance, PIEInstanceId, FailureTeardownFlags);
				Fail(OutError, Operation, StartResult.FailureReason.ToString());
				return nullptr;
			}
		}

		// The world context now keeps NewGameInstance alive via UEngine::AddReferencedObjects.
		NewGameInstance->RemoveFromRoot();

		ManagedPlayWorlds.Add(TObjectKey<UWorld>(NewPlayWorld));

		UE_LOGF(LogFuel, Display, "Created play world %ls (PIEInstance=%d) in %.1f ms",
			*NewPlayWorld->GetPathName(), PIEInstanceId, (FPlatformTime::Seconds() - StartSeconds) * 1000.0);
		return NewPlayWorld;
	}

	bool FPlayWorlds::TickWorld(UWorld* World, const float DeltaSeconds, const int32 NumFrames, FString* OutError)
	{
		using namespace WorldsPrivate;
		check(IsInGameThread());
		check(Engine);
		const TCHAR* const Operation = TEXT("TickWorld");

		if (bIsTickingWorld)
		{
			return Fail(OutError, Operation, TEXT("TickWorld cannot be called reentrantly while a play-world tick is already in progress"));
		}
		if (!IsManagedPlayWorld(World))
		{
			return Fail(OutError, Operation, FString::Printf(
				TEXT("%s is not a Fuel-created play world"),
				*GetPathNameSafe(World)));
		}
		if (!IsLiveInitializedWorld(World))
		{
			return Fail(OutError, Operation, TEXT("world is not initialized or is tearing down"));
		}
		if (!(DeltaSeconds > 0.0f) || !FMath::IsFinite(DeltaSeconds))
		{
			return Fail(OutError, Operation, FString::Printf(TEXT("DeltaSeconds (%f) must be finite and greater than 0"), DeltaSeconds));
		}
		if (NumFrames < 1)
		{
			return Fail(OutError, Operation, FString::Printf(TEXT("NumFrames (%d) must be at least 1"), NumFrames));
		}

		const FWorldContext* WorldContext = Engine->GetWorldContextFromWorld(World);
		const int32 PIEInstanceId = (WorldContext && WorldContext->PIEInstance != INDEX_NONE)
			? WorldContext->PIEInstance
			: UE::GetPlayInEditorID();

		TGuardValue<bool> TickingGuard(bIsTickingWorld, true);
		FScopedWorldContextGlobals ScopedGlobals(World, World->IsPlayInEditor());
		FTemporaryPlayInEditorIDOverride PlayInEditorID(PIEInstanceId);
		const double SavedAppDeltaTime = FApp::GetDeltaTime();
		FApp::SetDeltaTime(DeltaSeconds);
		ON_SCOPE_EXIT
		{
			FApp::SetDeltaTime(SavedAppDeltaTime);
		};

		if (IsRenderingAvailable() && World->Scene && !World->Scene->GetRenderScene())
		{
			FString RenderingError;
			if (!PrepareWorldForRendering(World, &RenderingError))
			{
				return Fail(OutError, Operation, RenderingError);
			}
		}

		FSceneInterface* Scene = World->Scene;
		const bool bHasRenderScene = IsRenderingAvailable() && Scene && Scene->GetRenderScene() != nullptr;
		if (bHasRenderScene)
		{
			EnsureFXSystemForWorld(*World);
		}

		bool bAnyCaptureRendered = false;
		const bool bApplyCaptureDefaults = ShouldApplyGameViewCaptureDefaults();

		for (int32 Frame = 0; Frame < NumFrames; ++Frame)
		{
			PumpAsyncRenderingWork(DeltaSeconds);

			bool bHasCaptures = false;
			for (TObjectIterator<USceneCaptureComponent> It(RF_ClassDefaultObject | RF_BeginDestroyed, EInternalObjectFlags::Garbage); It; ++It)
			{
				USceneCaptureComponent* Capture = *It;
				if (Capture->IsTemplate() || !Capture->IsRegistered() || Capture->GetWorld() != World)
				{
					continue;
				}
				bHasCaptures = true;

				if (bApplyCaptureDefaults)
				{
					const TObjectKey<USceneCaptureComponent> CaptureKey(Capture);
					if (!CapturesWithDefaults.Contains(CaptureKey))
					{
						ApplyPlayWorldCaptureDefaults(*Capture);
						CapturesWithDefaults.Add(CaptureKey);
					}
				}
			}

			const bool bRenderThisFrame = bHasRenderScene && bHasCaptures;
			if (bRenderThisFrame)
			{
				FlushPendingCompilation();
				ExecuteRenderFrame(MakeConstArrayView(&Scene, 1), [World, Scene, DeltaSeconds]()
				{
					// World->Tick runs USceneCaptureComponent::TickComponent, which queues bCaptureEveryFrame
					// captures and advances tiled orthographic TileID once per stepped frame.
					World->Tick(LEVELTICK_All, DeltaSeconds);
					if (World->HasStreamingLevelsToConsider())
					{
						World->UpdateLevelStreaming();
					}
					Scene->IncrementFrameNumber();
					World->SendAllEndOfFrameUpdates();
					USkyLightComponent::UpdateSkyCaptureContents(World);
					Scene->UpdateReflectionCaptures(/*bInsideTick*/ true, nullptr, false, false);
					USceneCaptureComponent::UpdateDeferredCaptures(Scene);
				});
				bAnyCaptureRendered = true;
			}
			else
			{
				++GFrameCounter;
				++GFrameNumber;
				FCoreDelegates::OnBeginFrame.Broadcast();
				World->Tick(LEVELTICK_All, DeltaSeconds);
				if (World->HasStreamingLevelsToConsider())
				{
					World->UpdateLevelStreaming();
				}
				World->SendAllEndOfFrameUpdates();
				FCoreDelegates::OnEndFrame.Broadcast();
			}
		}

		if (bAnyCaptureRendered)
		{
			FlushRenderingCommands();
		}

		return true;
	}

	bool FPlayWorlds::DestroyPlayWorld(UWorld* World, FString* OutError)
	{
		return DestroyPlayWorldInternal(World, EPlayWorldTeardownFlags::CollectGarbage, OutError);
	}

	bool FPlayWorlds::DestroyPlayWorldInternal(UWorld* World, EPlayWorldTeardownFlags TeardownFlags, FString* OutError)
	{
		using namespace WorldsPrivate;
		check(IsInGameThread());
		check(Engine);
		const TCHAR* const Operation = TEXT("DestroyPlayWorld");

		if (!World)
		{
			return Fail(OutError, Operation, TEXT("world is null"));
		}

		if (ManagedPlayWorlds.Remove(TObjectKey<UWorld>(World)) == 0)
		{
			return Fail(OutError, Operation, FString::Printf(
				TEXT("%s is not a Fuel-created play world"),
				*GetPathNameSafe(World)));
		}

		const FWorldContext* WorldContext = Engine->GetWorldContextFromWorld(World);
		const int32 PIEInstanceId = (WorldContext && WorldContext->PIEInstance != INDEX_NONE)
			? WorldContext->PIEInstance
			: UE::GetPlayInEditorID();
		UGameInstance* OwningGameInstance = WorldContext
			? WorldContext->OwningGameInstance.Get()
			: World->GetGameInstance();

		const double StartSeconds = FPlatformTime::Seconds();
		const FString WorldPath = GetPathNameSafe(World);
		if (ManagedPlayWorlds.IsEmpty())
		{
			TeardownFlags |= EPlayWorldTeardownFlags::ClearPIEPackageNames;
		}

		TeardownPlayWorld(World, OwningGameInstance, PIEInstanceId, TeardownFlags);

		UE_LOGF(LogFuel, Display, "Destroyed play world %ls in %.1f ms",
			*WorldPath, (FPlatformTime::Seconds() - StartSeconds) * 1000.0);
		return true;
	}

	bool FPlayWorlds::IsManagedPlayWorld(const UWorld* World) const
	{
		return World && ManagedPlayWorlds.Contains(TObjectKey<UWorld>(World));
	}

	void FPlayWorlds::Shutdown()
	{
		check(IsInGameThread());

		if (ManagedPlayWorlds.IsEmpty())
		{
			return;
		}

		TArray<UWorld*> WorldsToDestroy;
		WorldsToDestroy.Reserve(ManagedPlayWorlds.Num());
		for (const TObjectKey<UWorld>& WorldKey : ManagedPlayWorlds)
		{
			if (UWorld* World = WorldKey.ResolveObjectPtr())
			{
				WorldsToDestroy.Add(World);
			}
		}

		// Skip per-world GC purges during PreExit; the engine exit purge reclaims all remaining objects immediately after.
		for (UWorld* World : WorldsToDestroy)
		{
			DestroyPlayWorldInternal(World, EPlayWorldTeardownFlags::None, nullptr);
		}

		// Clean up any stale keys whose UWorld was already collected.
		ManagedPlayWorlds.Empty();
		CapturesWithDefaults.Empty();
	}
}
