// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/Build.h"

#if !UE_BUILD_SHIPPING

#include "Containers/Ticker.h"
#include "Decal/MassDecalRenderStateFragment.h"
#include "Decal/MassDecalRenderStateHelper.h"
#include "Decal/MassEngineDecalFragments.h"
#include "Decals/DecalDesc.h"
#include "Engine/HitResult.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "HAL/IConsoleManager.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "MassEngineTypes.h"
#include "MassEntitySubsystem.h"
#include "MassSignalSubsystem.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Materials/MaterialBuildData.h"
#include "Materials/MaterialInterface.h"
#include "Misc/OutputDevice.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "UObject/ObjectKey.h"
#include "UObject/Package.h"
#include "UObject/WeakObjectPtrTemplates.h"

#if WITH_EDITOR
#include "Materials/MaterialEditorOnlyData.h"
#include "Materials/MaterialExpression.h"
#endif

/**
 * Console commands for exercising the pure-Mass decal path, which no content authors yet.
 * DumpState is the primary tool: an existing entity says little about whether anything draws.
 */
namespace UE::MassEngine::Decal::Debug
{
	static constexpr float SpawnDistanceAhead = 500.0f;
	static constexpr double SurfaceTraceDepth = 100000.0;
	/** Lift above the hit surface, so the projection box straddles it. */
	static constexpr double SurfaceClearance = 100.0;
	static constexpr int32 DefaultGridCount = 16;
	static constexpr int32 MaxGridCount = 100000;
	static constexpr double GridDecalExtent = 128.0;
	/** Saturation and value of the per-decal hue, high enough to tell neighbors apart. */
	static constexpr uint8 GridColorSaturation = 200;
	static constexpr uint8 GridColorValue = 255;
	/** The hue range of MakeFromHSV8, spread over the grid. */
	static constexpr int32 HueRange = 255;
	/** Pitch that turns a decal's +X projection axis to face the ground, as ADecalActor does. */
	static constexpr double GroundFacingPitch = -90.0;
	/** How many decals DumpState prints in full before it only counts. */
	static constexpr int32 MaxDumpedDecals = 4;
	/** Yaw rate of a stressed decal, about the world up axis so its projection stays on the surface it was dropped on. */
	static constexpr double StressYawDegreesPerSecond = 90.0;
	static constexpr int32 MaxStressPercent = 100;

	/**
	 * The decals SpawnTestGrid created, per world.
	 * Handles are only meaningful to the manager that issued them, and indices are recycled across PIE sessions.
	 */
	static TMap<FObjectKey, TArray<FMassEntityHandle>> SpawnedDecalsByWorld;

	/** One world's running Stress command. */
	struct FStressState
	{
		/** Share of the tracked decals moved and recolored each frame. */
		int32 Percent = 0;

		/** Where the next frame's window starts in the tracked list, so successive frames walk every decal. */
		int32 Cursor = 0;

		int32 NumFrames = 0;

		int64 NumUpdates = 0;
	};

	static TMap<FObjectKey, FStressState> StressByWorld;

	/** Valid while TickStress is registered, which is as long as any world is stressed. */
	static FTSTicker::FDelegateHandle StressTickerHandle;

	static FMassEntityManager* GetEntityManager(UWorld* World)
	{
		UMassEntitySubsystem* EntitySubsystem = World ? World->GetSubsystem<UMassEntitySubsystem>() : nullptr;
		return EntitySubsystem ? &EntitySubsystem->GetMutableEntityManager() : nullptr;
	}

	/** The handles tracked for World, after forgetting the worlds that are gone. */
	static TArray<FMassEntityHandle>& GetSpawnedDecals(UWorld* World)
	{
		for (TMap<FObjectKey, TArray<FMassEntityHandle>>::TIterator It(SpawnedDecalsByWorld); It; ++It)
		{
			if (!It.Key().ResolveObjectPtr())
			{
				It.RemoveCurrent();
			}
		}
		return SpawnedDecalsByWorld.FindOrAdd(FObjectKey(World));
	}

#if WITH_EDITOR
	/**
	 * A decal material whose color is the per-decal DecalColor, so a color update shows on screen.
	 * Built in code, which needs WITH_EDITOR, because the engine ships no decal material that reads DecalColor.
	 */
	static UMaterialInterface* FindOrBuildDecalColorMaterial()
	{
		static TWeakObjectPtr<UMaterial> WeakMaterial;
		if (UMaterial* ExistingMaterial = WeakMaterial.Get())
		{
			return ExistingMaterial;
		}

		// Found by path: the expression class is not exported from the Engine module.
		UClass* DecalColorClass = FindObject<UClass>(nullptr, TEXT("/Script/Engine.MaterialExpressionDecalColor"));
		if (!DecalColorClass)
		{
			return nullptr;
		}

		UMaterial* Material = NewObject<UMaterial>(GetTransientPackage(), NAME_None, RF_Transient);
		Material->MaterialDomain = MD_DeferredDecal;
		Material->BlendMode = BLEND_Translucent;

		UMaterialExpression* DecalColor = NewObject<UMaterialExpression>(Material, DecalColorClass);
		DecalColor->Material = Material;
		Material->GetPartial<FMaterialBuildData>().GetExpressionCollection().AddExpression(DecalColor);
		Material->GetEditorOnlyData()->BaseColor.Connect(0, DecalColor);
		Material->GetEditorOnlyData()->EmissiveColor.Connect(0, DecalColor);
		Material->PostEditChange();

		WeakMaterial = Material;
		return Material;
	}
#endif // WITH_EDITOR

	/**
	 * Spawn origin: in front of the local view, dropped onto whatever surface is below.
	 * A decal only exists where it projects onto geometry, so anchoring to a surface is not cosmetic.
	 */
	static FTransform GetSpawnOrigin(UWorld* World)
	{
		FVector ViewLocation = FVector::ZeroVector;
		FRotator ViewRotation = FRotator::ZeroRotator;
		if (const APlayerController* PlayerController = World->GetFirstPlayerController())
		{
			PlayerController->GetPlayerViewPoint(ViewLocation, ViewRotation);
		}

		const FVector Ahead = ViewLocation + ViewRotation.Vector() * SpawnDistanceAhead;

		// The drop starts no lower than the view: looking down at the ground, the point ahead is already below it.
		const FVector DropStart(Ahead.X, Ahead.Y, FMath::Max(Ahead.Z, ViewLocation.Z));

		const FVector DropEnd = DropStart - FVector(0.0, 0.0, SurfaceTraceDepth);

		// By object type, so the drop passes through the viewing pawn.
		FHitResult Hit;
		const bool bHitSurface = World->LineTraceSingleByObjectType(Hit, DropStart, DropEnd, FCollisionObjectQueryParams(ECC_WorldStatic));
		const FVector SpawnLocation = bHitSurface ? Hit.ImpactPoint + FVector(0.0, 0.0, SurfaceClearance) : Ahead;
		return FTransform(FRotator(GroundFacingPitch, ViewRotation.Yaw, 0.0), SpawnLocation);
	}

	static void SpawnTestGrid(const TArray<FString>& Args, UWorld* World, FOutputDevice& Output)
	{
		FMassEntityManager* EntityManager = GetEntityManager(World);
		if (!EntityManager)
		{
			Output.Logf(ELogVerbosity::Error, TEXT("mass.debug.Decal.SpawnTestGrid: no Mass entity manager in this world."));
			return;
		}
		TArray<FMassEntityHandle>& SpawnedDecals = GetSpawnedDecals(World);

		const int32 Count = Args.IsValidIndex(0) ? FMath::Clamp(FCString::Atoi(*Args[0]), 1, MaxGridCount) : DefaultGridCount;

		// No project content is needed: a null material falls back to the engine default decal material, which ignores DecalColor.
		FMassDecalFragment DecalFragment;
		DecalFragment.DecalSize = FVector(GridDecalExtent);
#if WITH_EDITOR
		DecalFragment.DecalMaterial = FindOrBuildDecalColorMaterial();
#endif // WITH_EDITOR

		const FTransform Origin = GetSpawnOrigin(World);
		const int32 SideLength = FMath::Max(FMath::CeilToInt(FMath::Sqrt(static_cast<float>(Count))), 1);
		constexpr double Spacing = 300.0;

		const FRotator GridRotation(0.0, Origin.GetRotation().Rotator().Yaw, 0.0);
		const FVector GridRight = GridRotation.RotateVector(FVector::RightVector);
		const FVector GridForward = GridRotation.RotateVector(FVector::ForwardVector);
		const FVector GridCenterOffset = -GridRight * (Spacing * (SideLength - 1) * 0.5);

		const float SpawnTime = static_cast<float>(World->GetTimeSeconds());

		// The composition declares the const shared fragment, so CreateEntity does not derive a second archetype from the shared values.
		FMassElementBitSet Composition;
		Composition.Add<FTransformFragment>();
		Composition.Add<FMassDecalInstanceFragment>();
		Composition.Add<FMassDecalFragment>();
		const FMassArchetypeHandle Archetype = EntityManager->CreateArchetype(Composition, FMassArchetypeCreationParams{TEXT("MassDecalDebug")});

		// One shared value for the whole grid, so every decal lands in the same archetype and chunk run.
		FMassArchetypeSharedFragmentValues SharedFragmentValues;
		SharedFragmentValues.Add(EntityManager->GetOrCreateConstSharedFragment(DecalFragment));

		SpawnedDecals.Reserve(SpawnedDecals.Num() + Count);
		for (int32 Index = 0; Index < Count; ++Index)
		{
			const double AcrossOffset = static_cast<double>(Index % SideLength) * Spacing;
			const double AwayOffset = static_cast<double>(Index / SideLength) * Spacing;

			const FMassEntityHandle Entity = EntityManager->CreateEntity(Archetype, SharedFragmentValues);

			const FVector Location = Origin.GetLocation() + GridCenterOffset + GridRight * AcrossOffset + GridForward * AwayOffset;
			EntityManager->GetFragmentDataChecked<FTransformFragment>(Entity).SetTransform(FTransform(Origin.GetRotation(), Location));

			FMassDecalInstanceFragment& InstanceFragment = EntityManager->GetFragmentDataChecked<FMassDecalInstanceFragment>(Entity);
			// Varied hue so a grid of identical decals is still separable, and it exercises the per-instance color.
			InstanceFragment.DecalColor = FLinearColor::MakeFromHSV8(static_cast<uint8>((Index * HueRange) / Count), GridColorSaturation, GridColorValue);
			InstanceFragment.SpawnTimeSeconds = SpawnTime;

			SpawnedDecals.Add(Entity);
		}

		Output.Logf(TEXT("mass.debug.Decal.SpawnTestGrid: spawned %d Mass decal entities (%d tracked total)."), Count, SpawnedDecals.Num());
	}

	/**
	 * Counts the decals with a live proxy, and prints the values that decide whether it can be seen for the first MaxDumpedDecals.
	 * The proxy pointer is included so a rebuild shows up as a changed pointer.
	 * An unchanged pointer cannot rule a rebuild out.
	 */
	static void DumpState(const TArray<FString>& /*Args*/, UWorld* World, FOutputDevice& Output)
	{
		FMassEntityManager* EntityManager = GetEntityManager(World);
		if (!EntityManager)
		{
			Output.Logf(ELogVerbosity::Error, TEXT("mass.debug.Decal.DumpState: no Mass entity manager in this world."));
			return;
		}
		TArray<FMassEntityHandle>& SpawnedDecals = GetSpawnedDecals(World);

		// Full path and world flags: UWorld::GetName() is identical for an editor world and its PIE duplicate.
		Output.Logf(TEXT("mass.debug.Decal.DumpState: world '%s' (IsGameWorld=%s IsPIE=%s), %d tracked entities.")
			, *World->GetPathName()
			, World->IsGameWorld() ? TEXT("yes") : TEXT("no")
			, World->IsPlayInEditor() ? TEXT("yes") : TEXT("no")
			, SpawnedDecals.Num());

		int32 NumValid = 0;
		int32 NumWithoutHelper = 0;
		int32 NumWithProxy = 0;
		int32 NumReported = 0;
		for (const FMassEntityHandle Entity : SpawnedDecals)
		{
			if (!EntityManager->IsEntityValid(Entity))
			{
				continue;
			}
			++NumValid;
			const FMassDecalRenderStateFragment* RenderStateFragment = EntityManager->GetFragmentDataPtr<FMassDecalRenderStateFragment>(Entity);
			if (!RenderStateFragment || !RenderStateFragment->HasRenderStateHelper())
			{
				++NumWithoutHelper;
				continue;
			}

			const FMassDecalRenderStateHelper& Helper = RenderStateFragment->GetRenderStateHelper<FMassDecalRenderStateHelper>();
			const FDecalDesc& Desc = Helper.GetDecalDesc();
			const bool bCreated = Helper.IsRenderStateCreated();
			NumWithProxy += bCreated ? 1 : 0;

			if (NumReported++ < MaxDumpedDecals)
			{
				Output.Logf(TEXT("  %s: proxy=%s(%p) ShouldCreate=%s DrawInGame=%d DrawInEditor=%d Sort=%d Color=(%.2f,%.2f,%.2f) Mat=%s Pos=%s")
					, *Entity.DebugGetDescription()
					, bCreated ? TEXT("YES") : TEXT("no")
					, Helper.GetDecalPrimitive()
					, Helper.ShouldCreateRenderState() ? TEXT("yes") : TEXT("NO")
					, Desc.bDrawInGame ? 1 : 0
					, Desc.bDrawInEditor ? 1 : 0
					, Desc.SortOrder
					, Desc.DecalColor.R, Desc.DecalColor.G, Desc.DecalColor.B
					, Desc.DecalMaterial ? *Desc.DecalMaterial->GetName() : TEXT("null")
					, *Desc.TransformWithDecalScale.GetLocation().ToCompactString());
			}
		}

		if (NumWithoutHelper > 0)
		{
			Output.Logf(TEXT("mass.debug.Decal.DumpState: %d have no render state helper yet (the setup pass has not run)."), NumWithoutHelper);
		}
		Output.Logf(TEXT("mass.debug.Decal.DumpState: %d of %d live entities have a scene proxy, the first %d listed above.")
			, NumWithProxy, NumValid, FMath::Min(NumReported, MaxDumpedDecals));
	}

	static void TouchColor(const TArray<FString>& /*Args*/, UWorld* World, FOutputDevice& Output)
	{
		FMassEntityManager* EntityManager = GetEntityManager(World);
		UMassSignalSubsystem* SignalSubsystem = World ? World->GetSubsystem<UMassSignalSubsystem>() : nullptr;
		if (!EntityManager || !SignalSubsystem)
		{
			Output.Logf(ELogVerbosity::Error, TEXT("mass.debug.Decal.TouchColor: no Mass entity manager or signal subsystem in this world."));
			return;
		}
		TArray<FMassEntityHandle>& SpawnedDecals = GetSpawnedDecals(World);

		TArray<FMassEntityHandle> Touched;
		Touched.Reserve(SpawnedDecals.Num());
		for (const FMassEntityHandle Entity : SpawnedDecals)
		{
			if (!EntityManager->IsEntityValid(Entity))
			{
				continue;
			}
			if (FMassDecalInstanceFragment* InstanceFragment = EntityManager->GetFragmentDataPtr<FMassDecalInstanceFragment>(Entity))
			{
				InstanceFragment->DecalColor = FLinearColor::MakeRandomColor();
				Touched.Add(Entity);
			}
		}

		// SignalEntities asserts on an empty list.
		if (Touched.IsEmpty())
		{
			Output.Log(TEXT("mass.debug.Decal.TouchColor: no Mass decal entities to touch. Run mass.debug.Decal.SpawnTestGrid first."));
			return;
		}

		SignalSubsystem->SignalEntities(UE::Mass::Signals::DecalVisualPropertyChanged, Touched);
		Output.Logf(TEXT("mass.debug.Decal.TouchColor: re-signaled %d Mass decal entities. A changed proxy pointer in DumpState means the update rebuilt the proxy.")
			, Touched.Num());
	}

	/**
	 * Turns and recolors each stressed world's share of tracked decals, then raises both signals for them.
	 * Runs from the core ticker, outside the Mass phases, so the next end-of-frame pass consumes the signals.
	 */
	static bool TickStress(float DeltaTime)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(MassDecalDebug_Stress);

		TArray<FMassEntityHandle> Touched;
		for (TMap<FObjectKey, FStressState>::TIterator It(StressByWorld); It; ++It)
		{
			UWorld* World = Cast<UWorld>(It.Key().ResolveObjectPtr());
			FMassEntityManager* EntityManager = GetEntityManager(World);
			UMassSignalSubsystem* SignalSubsystem = World ? World->GetSubsystem<UMassSignalSubsystem>() : nullptr;
			if (!EntityManager || !SignalSubsystem)
			{
				It.RemoveCurrent();
				continue;
			}

			const TArray<FMassEntityHandle>& SpawnedDecals = GetSpawnedDecals(World);
			const int32 NumTracked = SpawnedDecals.Num();
			if (NumTracked == 0)
			{
				continue;
			}

			FStressState& State = It.Value();

			const int32 NumThisFrame = FMath::Max(static_cast<int32>((static_cast<int64>(NumTracked) * State.Percent) / MaxStressPercent), 1);

			// Scaled by the share visited, so a decal visited every few frames still turns at the full rate.
			const double YawStepDegrees = StressYawDegreesPerSecond * DeltaTime * NumTracked / NumThisFrame;
			const FQuat YawStep(FVector::UpVector, FMath::DegreesToRadians(YawStepDegrees));

			Touched.Reset(NumThisFrame);
			for (int32 Offset = 0; Offset < NumThisFrame; ++Offset)
			{
				const FMassEntityHandle Entity = SpawnedDecals[(State.Cursor + Offset) % NumTracked];
				if (!EntityManager->IsEntityValid(Entity))
				{
					continue;
				}

				FTransformFragment* TransformFragment = EntityManager->GetFragmentDataPtr<FTransformFragment>(Entity);
				FMassDecalInstanceFragment* InstanceFragment = EntityManager->GetFragmentDataPtr<FMassDecalInstanceFragment>(Entity);
				if (!TransformFragment || !InstanceFragment)
				{
					continue;
				}

				FTransform& Transform = TransformFragment->GetMutableTransform();
				Transform.SetRotation(YawStep * Transform.GetRotation());
				InstanceFragment->DecalColor = FLinearColor::MakeRandomColor();
				Touched.Add(Entity);
			}
			State.Cursor = (State.Cursor + NumThisFrame) % NumTracked;

			// SignalEntities asserts on an empty list.
			if (!Touched.IsEmpty())
			{
				SignalSubsystem->SignalEntities(UE::Mass::Signals::TransformChanged, Touched);
				SignalSubsystem->SignalEntities(UE::Mass::Signals::DecalVisualPropertyChanged, Touched);
				++State.NumFrames;
				State.NumUpdates += Touched.Num();
			}
		}

		if (StressByWorld.IsEmpty())
		{
			StressTickerHandle.Reset();
			return false;
		}
		return true;
	}

	static void Stress(const TArray<FString>& Args, UWorld* World, FOutputDevice& Output)
	{
		if (!GetEntityManager(World) || !World->GetSubsystem<UMassSignalSubsystem>())
		{
			Output.Logf(ELogVerbosity::Error, TEXT("mass.debug.Decal.Stress: no Mass entity manager or signal subsystem in this world."));
			return;
		}

		const int32 Percent = Args.IsValidIndex(0) ? FMath::Clamp(FCString::Atoi(*Args[0]), 0, MaxStressPercent) : 0;
		const FObjectKey WorldKey(World);

		FStressState Stopped;
		const bool bWasRunning = StressByWorld.RemoveAndCopyValue(WorldKey, Stopped);
		if (bWasRunning)
		{
			Output.Logf(TEXT("mass.debug.Decal.Stress: stopped after %d frames and %lld decal updates."), Stopped.NumFrames, Stopped.NumUpdates);
		}

		if (Percent == 0)
		{
			if (!bWasRunning)
			{
				Output.Log(TEXT("mass.debug.Decal.Stress: not running. Usage: mass.debug.Decal.Stress <Percent>, with Percent from 1 to 100."));
			}
			return;
		}

		StressByWorld.Add(WorldKey).Percent = Percent;
		if (!StressTickerHandle.IsValid())
		{
			StressTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateStatic(&TickStress));
		}
		Output.Logf(TEXT("mass.debug.Decal.Stress: moving and recoloring %d%% of the tracked Mass decals each frame. Run it with 0 or no argument to stop.")
			, Percent);
	}

	static void DestroyAll(const TArray<FString>& /*Args*/, UWorld* World, FOutputDevice& Output)
	{
		FMassEntityManager* EntityManager = GetEntityManager(World);
		if (!EntityManager)
		{
			Output.Logf(ELogVerbosity::Error, TEXT("mass.debug.Decal.DestroyAll: no Mass entity manager in this world."));
			return;
		}
		TArray<FMassEntityHandle>& SpawnedDecals = GetSpawnedDecals(World);

		TArray<FMassEntityHandle> ToDestroy = MoveTemp(SpawnedDecals);
		ToDestroy.RemoveAll([EntityManager](const FMassEntityHandle Entity)
			{
				return !EntityManager->IsEntityValid(Entity);
			});

		EntityManager->BatchDestroyEntities(ToDestroy);
		Output.Logf(TEXT("mass.debug.Decal.DestroyAll: destroyed %d Mass decal entities."), ToDestroy.Num());
	}
}

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GMassDecalSpawnTestGridCmd(
	TEXT("mass.debug.Decal.SpawnTestGrid"),
	TEXT("Spawns a grid of pure-Mass decal entities on the surface ahead. Usage: mass.debug.Decal.SpawnTestGrid [Count]"),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&UE::MassEngine::Decal::Debug::SpawnTestGrid));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GMassDecalDumpStateCmd(
	TEXT("mass.debug.Decal.DumpState"),
	TEXT("Counts the spawned Mass decals with a live scene proxy, and lists the draw flags, color, material and position of the first few."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&UE::MassEngine::Decal::Debug::DumpState));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GMassDecalTouchColorCmd(
	TEXT("mass.debug.Decal.TouchColor"),
	TEXT("Randomizes every spawned Mass decal's color, exercising the in-place update path."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&UE::MassEngine::Decal::Debug::TouchColor));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GMassDecalStressCmd(
	TEXT("mass.debug.Decal.Stress"),
	TEXT("Each frame, turns and recolors a share of the spawned Mass decals and signals both changes. Usage: mass.debug.Decal.Stress <Percent>, 0 or no argument stops."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&UE::MassEngine::Decal::Debug::Stress));

static FAutoConsoleCommandWithWorldArgsAndOutputDevice GMassDecalDestroyAllCmd(
	TEXT("mass.debug.Decal.DestroyAll"),
	TEXT("Destroys every Mass decal entity spawned by mass.debug.Decal.SpawnTestGrid."),
	FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&UE::MassEngine::Decal::Debug::DestroyAll));

#endif // !UE_BUILD_SHIPPING
