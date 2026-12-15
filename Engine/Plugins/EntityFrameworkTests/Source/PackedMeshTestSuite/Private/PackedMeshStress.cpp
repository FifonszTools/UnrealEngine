// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreGlobals.h"

#if !UE_BUILD_SHIPPING

#include "Assets/AssetTypes.h"
#include "Components/ComponentInterfaces.h"
#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Containers/UnrealString.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Logging/LogVerbosity.h"
#include "Math/Quat.h"
#include "Math/Transform.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "MeshEntityComponent.h"
#include "Misc/CString.h"
#include "Misc/NotNull.h"
#include "Misc/OutputDevice.h"
#include "Misc/Parse.h"
#include "PackedMesh.h"
#include "SimulationEntity.h"
#include "Templates/UniquePtr.h"
#include "TransformEntityComponent.h"
#include "UObject/UObjectArray.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VersePackedMesh.h"

#if WITH_EDITOR
#include "AssetRegistry/AssetRegistryModule.h"
#include "PackedMeshBuilder.h"
#include "Misc/PackageName.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#endif

/**
 * Debug harness comparing N placed cubes as N entities versus one entity with a packed mesh.
 *
 * SceneGraph.PackedMesh.Stress.Start [Count=1000] [Mode=PackedMesh|Entities]
 *   spawns the configuration under the world's root simulation entity and logs entity count, UObject delta,
 *   primitive count and wall time. Mode=PackedMesh needs the editor builder (PIE or -game with editor binaries);
 *   cooked clients measure packed meshes authored by the PCG node with stat commands and Unreal Insights instead.
 * SceneGraph.PackedMesh.Stress.Stop
 *   despawns the configuration.
 * SceneGraph.PackedMesh.CreateStandalone <PackagePath> [Count=100]
 *   editor only: builds a standalone packed mesh of Count cubes into a package and saves it, for drag-drop and
 *   Verse reflection checks.
 * Every Key=Value argument also accepts its bare value, given in the order shown (Stress.Start 500 Entities).
 */
namespace UE::SceneGraph::PackedMeshStress
{
	static constexpr int32 DefaultCount = 1000;
	static constexpr int32 MaxCount = 200000;
	static const TCHAR* CubeAssetPath = TEXT("/Engine/BasicShapes/Cube.Cube");

	struct FState
	{
		TWeakObjectPtr<UWorld> World;
		TArray<TWeakObjectPtr<verse::entity>> Entities;
	};

	static TUniquePtr<FState> GState;

	/** The BareIndex-th argument that is not a Key=Value pair, or an empty string. */
	static FString GetBareArgument(const TArray<FString>& Args, int32 BareIndex)
	{
		int32 NumBareArguments = 0;
		for (const FString& Arg : Args)
		{
			if (Arg.Contains(TEXT("=")))
			{
				continue;
			}
			if (NumBareArguments == BareIndex)
			{
				return Arg;
			}
			++NumBareArguments;
		}
		return FString();
	}

	/** The value of the Key=Value argument, else the bare argument at BareIndex, or an empty string. */
	static FString GetArgument(const TArray<FString>& Args, const TCHAR* Key, int32 BareIndex)
	{
		const FString Match = FString::Printf(TEXT("%s="), Key);
		for (const FString& Arg : Args)
		{
			FString Value;
			if (Arg.StartsWith(Match, ESearchCase::IgnoreCase) && FParse::Value(*Arg, *Match, Value))
			{
				return Value;
			}
		}
		return GetBareArgument(Args, BareIndex);
	}

	static TArray<FTransform> GridTransforms(int32 Count)
	{
		TArray<FTransform> Transforms;
		Transforms.Reserve(Count);
		const int32 Side = FMath::CeilToInt(FMath::Sqrt(static_cast<float>(Count)));
		for (int32 Index = 0; Index < Count; ++Index)
		{
			Transforms.Add(FTransform(FQuat::Identity, FVector(200.0 * (Index % Side), 200.0 * (Index / Side), 0.0)));
		}
		return Transforms;
	}

	static void StopStress(FOutputDevice& OutputDevice)
	{
		if (!GState.IsValid())
		{
			OutputDevice.Log(TEXT("SceneGraph packed mesh stress: nothing to stop."));
			return;
		}
		for (const TWeakObjectPtr<verse::entity>& WeakEntity : GState->Entities)
		{
			if (verse::entity* Entity = WeakEntity.Get())
			{
				if (verse::entity* Parent = Entity->GetParentNative())
				{
					Parent->RemoveEntitiesNative({ Entity });
				}
			}
		}
		OutputDevice.Logf(TEXT("SceneGraph packed mesh stress: removed %d entities."), GState->Entities.Num());
		GState.Reset();
	}

	static void StartStress(const TArray<FString>& Args, UWorld* World, FOutputDevice& OutputDevice)
	{
		if (World == nullptr)
		{
			OutputDevice.Log(ELogVerbosity::Error, TEXT("SceneGraph packed mesh stress requires a world."));
			return;
		}
		verse::simulation_entity* Root = ASimulationEntity::GetRootSimulationEntity(World);
		if (Root == nullptr)
		{
			OutputDevice.Log(ELogVerbosity::Error, TEXT("SceneGraph packed mesh stress: no root simulation entity in this world."));
			return;
		}

		const FString CountArgument = GetArgument(Args, TEXT("Count"), 0);
		const int32 Count = CountArgument.IsEmpty() ? DefaultCount : FMath::Clamp(FCString::Atoi(*CountArgument), 1, MaxCount);
		const FString ModeArgument = GetArgument(Args, TEXT("Mode"), 1);
		const bool bPackedMesh = ModeArgument.IsEmpty() || ModeArgument.Equals(TEXT("PackedMesh"), ESearchCase::IgnoreCase);
		if (!bPackedMesh && !ModeArgument.Equals(TEXT("Entities"), ESearchCase::IgnoreCase))
		{
			OutputDevice.Logf(ELogVerbosity::Error, TEXT("SceneGraph packed mesh stress: unknown mode '%s', expected PackedMesh or Entities."), *ModeArgument);
			return;
		}

		if (GState.IsValid())
		{
			StopStress(OutputDevice);
		}

		GState = MakeUnique<FState>();
		GState->World = World;

		const int32 ObjectsBefore = GUObjectArray.GetObjectArrayNumMinusAvailable();
		const double Start = FPlatformTime::Seconds();
		int32 NumPrimitives = 0;
		int32 NumEntities = 0;

		if (bPackedMesh)
		{
#if WITH_EDITOR
			UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, CubeAssetPath);
			if (Cube == nullptr)
			{
				OutputDevice.Log(ELogVerbosity::Error, TEXT("SceneGraph packed mesh stress: failed to load the cube static mesh."));
				GState.Reset();
				return;
			}

			verse::entity* Entity = Root->CreateEntityNative();
			FPackedMeshBuildInput Input;
			for (const FTransform& Transform : GridTransforms(Count))
			{
				FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
				Instance.Mesh = Cube;
				Instance.Transform = Transform;
			}
			UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, GetTransientPackage());
			if (PackedMesh == nullptr)
			{
				OutputDevice.Log(ELogVerbosity::Error, TEXT("SceneGraph packed mesh stress: failed to build the packed mesh."));
				Root->RemoveEntitiesNative({ Entity });
				GState.Reset();
				return;
			}

			verse::transform_component* TransformComponent = NewObject<verse::transform_component>(Entity, NAME_None, RF_Transient);
			verse::mesh_component* MeshComponent = NewObject<verse::mesh_component>(Entity, NAME_None, RF_Transient);
			verse::packed_mesh* Wrapper = NewObject<verse::packed_mesh>(MeshComponent, NAME_None, RF_Transient);
			Wrapper->SetAssetPath(PackedMesh->GetPathName());
			MeshComponent->Mesh.Init(Wrapper, MeshComponent);
			TArray<TNotNull<verse::component*>, TInlineAllocator<2>> Components;
			Components.Add(TransformComponent);
			Components.Add(MeshComponent);
			Entity->AddComponentsNative(Components);

			GState->Entities.Add(Entity);
			NumEntities = 1;
			TArray<IPrimitiveComponent*> Primitives;
			TComponentInterfaceProvider<IPrimitiveComponent>::Provides(MeshComponent, Primitives);
			NumPrimitives += Primitives.Num();
#else
			OutputDevice.Log(ELogVerbosity::Error, TEXT("Mode=PackedMesh needs editor binaries; measure cooked packed meshes through a PCG-authored map."));
			GState.Reset();
			return;
#endif
		}
		else
		{
			for (const FTransform& Transform : GridTransforms(Count))
			{
				verse::entity* Entity = Root->CreateEntityNative();
				verse::transform_component* TransformComponent = NewObject<verse::transform_component>(Entity, NAME_None, RF_Transient);
				verse::mesh_component* MeshComponent = NewObject<verse::mesh_component>(Entity, NAME_None, RF_Transient);
				verse::mesh* MeshAsset = NewObject<verse::mesh>(MeshComponent, NAME_None, RF_Transient);
				MeshAsset->SetAssetPath(CubeAssetPath);
				MeshComponent->Mesh.Init(MeshAsset, MeshComponent);
				TArray<TNotNull<verse::component*>, TInlineAllocator<2>> Components;
				Components.Add(TransformComponent);
				Components.Add(MeshComponent);
				Entity->AddComponentsNative(Components);
				TransformComponent->SetGlobalFTransform(Transform);
				GState->Entities.Add(Entity);
				TArray<IPrimitiveComponent*> Primitives;
				TComponentInterfaceProvider<IPrimitiveComponent>::Provides(MeshComponent, Primitives);
				NumPrimitives += Primitives.Num();
			}
			NumEntities = Count;
		}

		const double Seconds = FPlatformTime::Seconds() - Start;
		const int32 ObjectsDelta = GUObjectArray.GetObjectArrayNumMinusAvailable() - ObjectsBefore;
		OutputDevice.Logf(TEXT("SceneGraph packed mesh stress: mode=%s N=%d entities=%d uobjects=%d primitives=%d seconds=%.3f"), bPackedMesh ? TEXT("PackedMesh") : TEXT("Entities"), Count, NumEntities, ObjectsDelta, NumPrimitives, Seconds);
	}

	static FAutoConsoleCommandWithWorldArgsAndOutputDevice CmdStressStart(TEXT("SceneGraph.PackedMesh.Stress.Start"), TEXT("Spawns N cubes as N entities or as one packed mesh and logs counts and timings.\nUsage: SceneGraph.PackedMesh.Stress.Start [Count=1000] [Mode=PackedMesh|Entities]"), FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&StartStress));

	static FAutoConsoleCommandWithWorldArgsAndOutputDevice CmdStressStop(
		TEXT("SceneGraph.PackedMesh.Stress.Stop"),
		TEXT("Removes the entities spawned by SceneGraph.PackedMesh.Stress.Start."),
		FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateLambda([](const TArray<FString>&, UWorld*, FOutputDevice& OutputDevice)
		{
			StopStress(OutputDevice);
		}));

#if WITH_EDITOR
	static void CreateStandalone(const TArray<FString>& Args, UWorld* World, FOutputDevice& OutputDevice)
	{
		const FString PackageName = GetBareArgument(Args, 0);
		if (!FPackageName::IsValidLongPackageName(PackageName))
		{
			OutputDevice.Log(ELogVerbosity::Error, TEXT("Usage: SceneGraph.PackedMesh.CreateStandalone /Game/Path/AssetName [Count=100]"));
			return;
		}
		const FString CountArgument = GetArgument(Args, TEXT("Count"), 1);
		const int32 Count = CountArgument.IsEmpty() ? 100 : FMath::Clamp(FCString::Atoi(*CountArgument), 1, MaxCount);
		const FString AssetName = FPackageName::GetLongPackageAssetName(PackageName);

		UPackage* Package = CreatePackage(*PackageName);
		FPackedMeshBuildInput Input;
		UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, CubeAssetPath);
		for (const FTransform& Transform : GridTransforms(Count))
		{
			FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
			Instance.Mesh = Cube;
			Instance.Transform = Transform;
		}
		UPackedMesh* PackedMesh = FPackedMeshBuilder::Build(Input, Package, FName(*AssetName));
		if (PackedMesh == nullptr)
		{
			OutputDevice.Log(ELogVerbosity::Error, TEXT("Failed to build the packed mesh."));
			return;
		}
		FAssetRegistryModule::AssetCreated(PackedMesh);
		Package->MarkPackageDirty();

		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		const FString FileName = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
		const bool bSaved = UPackage::SavePackage(Package, PackedMesh, *FileName, SaveArgs);
		OutputDevice.Logf(bSaved ? ELogVerbosity::Display : ELogVerbosity::Error, TEXT("SceneGraph packed mesh: %s %s (%d instances)"), bSaved ? TEXT("saved") : TEXT("failed to save"), *PackageName, Count);
	}

	static FAutoConsoleCommandWithWorldArgsAndOutputDevice CmdCreateStandalone(TEXT("SceneGraph.PackedMesh.CreateStandalone"), TEXT("Builds and saves a standalone packed mesh of cubes.\nUsage: SceneGraph.PackedMesh.CreateStandalone /Game/Path/AssetName [Count=100]"), FConsoleCommandWithWorldArgsAndOutputDeviceDelegate::CreateStatic(&CreateStandalone));
#endif // WITH_EDITOR

} // namespace UE::SceneGraph::PackedMeshStress

#endif // !UE_BUILD_SHIPPING
