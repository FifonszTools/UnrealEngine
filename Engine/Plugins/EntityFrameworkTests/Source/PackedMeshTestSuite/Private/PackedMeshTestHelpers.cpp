// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PackedMeshTestHelpers.h"

#if WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "Assets/AssetTypes.h"
#include "CollisionQueryParams.h"
#include "CollisionShape.h"
#include "Components/ComponentInterfaces.h"
#include "CoreGlobals.h"
#include "Engine/EngineTypes.h"
#include "Engine/HitResult.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityTestUtils.h"
#include "ExecutionManager.h"
#include "HAL/IConsoleManager.h"
#include "Materials/IMaterial.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "PackedMesh.h"
#include "PackedMeshBuilder.h"
#include "MeshEntityComponent.h"
#include "MeshEntityComponentImpl.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/CString.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/Parse.h"
#include "Misc/StringOutputDevice.h"
#include "NaniteSceneProxy.h"
#include "PrimitiveSceneProxy.h"
#include "StaticMeshResources.h"
#include "StaticMeshSceneProxy.h"
#include "StaticMeshCompiler.h"
#include "TransformEntityComponent.h"
#include "UObject/Package.h"
#include "UObject/UObjectHash.h"
#include "UObject/WeakObjectPtr.h"
#include "VersePackedMesh.h"

namespace UE::PackedMeshTests
{
	/** Three sections and three material slots, so slot order and per-slot resolution are both observable. */
	static const TCHAR* SlottedMeshSourcePath = TEXT("/Engine/EditorMeshes/EditorShaderBall.EditorShaderBall");

	UStaticMesh* LoadCube()
	{
		return LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	}

	UStaticMesh* LoadSphere()
	{
		return LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Sphere.Sphere"));
	}

	UPackedMesh* BuildPackedMesh(UObject* Outer, UStaticMesh* Mesh, TConstArrayView<FTransform> Transforms, TConstArrayView<TObjectPtr<UMaterialInterface>> MaterialOverrides)
	{
		FPackedMeshBuildInput Input;
		for (const FTransform& Transform : Transforms)
		{
			FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
			Instance.Mesh = Mesh;
			Instance.Transform = Transform;
			Instance.MaterialOverrides.Append(MaterialOverrides.GetData(), MaterialOverrides.Num());
		}
		UObject* PackageOuter = (Outer != nullptr && Outer->IsA<UPackage>()) ? Outer : GetTransientPackage();
		return FPackedMeshBuilder::Build(Input, PackageOuter);
	}

	FPackedMeshEntity MakePackedMeshEntity(UWorld& World, UPackedMesh* PackedMesh)
	{
		FPackedMeshEntity Result;
		if (PackedMesh == nullptr)
		{
			FAutomationTestFramework::Get().GetCurrentTest()->AddError(TEXT("MakePackedMeshEntity was given a null packed mesh, so the build or load that produced it failed"));
			return Result;
		}

		Result.Entity = Cast<verse::entity>(PackedMesh->GetOuter());
		if (Result.Entity == nullptr)
		{
			Result.Entity = NewObject<verse::entity>(&World, NAME_None, RF_Transient);
		}
		Result.PackedMesh = PackedMesh;

		verse::transform_component* TransformComponent = NewObject<verse::transform_component>(Result.Entity, NAME_None, RF_Transient);
		Result.MeshComponent = NewObject<verse::mesh_component>(Result.Entity, NAME_None, RF_Transient);
		verse::packed_mesh* Wrapper = NewObject<verse::packed_mesh>(Result.MeshComponent, NAME_None, RF_Transient);
		Wrapper->SetAssetPath(PackedMesh->GetPathName());
		Result.MeshComponent->Mesh.Init(Wrapper, Result.MeshComponent);

		TArray<TNotNull<verse::component*>, TInlineAllocator<2>> Components;
		Components.Add(TransformComponent);
		Components.Add(Result.MeshComponent);
		Result.Entity->AddComponentsNative(Components);
		return Result;
	}

	void AddToScene(const FPackedMeshEntity& PackedMeshEntity, UWorld& World)
	{
		FEntityAutomationAccess::NotifyInitialize(PackedMeshEntity.Entity, &World);
		FEntityAutomationAccess::NotifyAddedToScene(PackedMeshEntity.Entity, &World);
	}

	void Shutdown(FPackedMeshEntity& PackedMeshEntity, UWorld& World)
	{
		if (PackedMeshEntity.Entity != nullptr)
		{
			FEntityTestHelpers::RemoveTedsEntityData(PackedMeshEntity.Entity);
			FEntityAutomationAccess::Shutdown(PackedMeshEntity.Entity, &World);
		}
		PackedMeshEntity = FPackedMeshEntity();
	}

	const FPrimitiveSceneProxy* GetBatchSceneProxy(verse::mesh_component& MeshComponent, int32 BatchIndex)
	{
		const FPrimitiveSceneProxy* Proxy = nullptr;
		int32 CurrentBatchIndex = 0;
		ForEachPrimitive(MeshComponent, [&Proxy, &CurrentBatchIndex, BatchIndex](IPrimitiveComponent& Primitive)
		{
			if (CurrentBatchIndex == BatchIndex)
			{
				Proxy = Primitive.GetSceneProxy();
			}
			++CurrentBatchIndex;
		});
		return Proxy;
	}

	int32 CountPrimitives(verse::mesh_component& MeshComponent)
	{
		int32 Count = 0;
		ForEachPrimitive(MeshComponent, [&Count](IPrimitiveComponent&)
		{
			++Count;
		});
		return Count;
	}

	void ForEachPrimitive(verse::mesh_component& MeshComponent, TFunctionRef<void(IPrimitiveComponent&)> Func)
	{
		TArray<IPrimitiveComponent*> Primitives;
		TComponentInterfaceProvider<IPrimitiveComponent>::Provides(&MeshComponent, Primitives);
		for (IPrimitiveComponent* Primitive : Primitives)
		{
			Func(*Primitive);
		}
	}

	void ForEachStaticMeshInterface(verse::mesh_component& MeshComponent, TFunctionRef<void(IStaticMeshComponent&)> Func)
	{
		TArray<IStaticMeshComponent*> Interfaces;
		TComponentInterfaceProvider<IStaticMeshComponent>::Provides(&MeshComponent, Interfaces);
		for (IStaticMeshComponent* Interface : Interfaces)
		{
			Func(*Interface);
		}
	}

	void TickWorld(UWorld& World, int32 NumFrames)
	{
		for (int32 Frame = 0; Frame < NumFrames; ++Frame)
		{
			// Each iteration stands in for an engine frame. Tick functions run at most once per GFrameCounter, and the
			// world execution phases (where mesh_component pushes the entity transform to its bodies) are tick functions.
			++GFrameCounter;
			World.Tick(LEVELTICK_All, 0.016f);
			// The ExecutionManager hangs off EngineLoop::Tick, which a test world never reaches.
			FExecutionManager::Get().Execute();
			// The end-frame phase, where the render proxy update runs, hangs off this and not off the tick.
			World.SendAllEndOfFrameUpdates();
		}
	}

	bool SweepDownAt(UWorld& World, const FVector2D& XY, FHitResult& OutHit)
	{
		const FVector Start(XY.X, XY.Y, 500.0);
		const FVector End(XY.X, XY.Y, -500.0);
		FCollisionQueryParams Params(SCENE_QUERY_STAT(PackedMeshTests), /*bInTraceComplex=*/false);
		return World.SweepSingleByChannel(OutHit, Start, End, FQuat::Identity, ECC_WorldStatic, FCollisionShape::MakeSphere(10.f), Params);
	}

	void FinishBuild(UStaticMesh* Mesh)
	{
		Mesh->PostEditChange();
		FStaticMeshCompilingManager::Get().FinishCompilation({ Mesh });
	}

	void DestroyScratchPackage(const TWeakObjectPtr<UPackage>& Package)
	{
		UPackage* LivePackage = Package.Get();
		if (LivePackage == nullptr)
		{
			return;
		}
		ForEachObjectWithOuter(LivePackage, [](UObject* Object)
		{
			Object->ClearFlags(RF_Public | RF_Standalone);
			Object->MarkAsGarbage();
		}, EGetObjectsFlags::IncludeNestedObjects);
		LivePackage->ClearFlags(RF_Public | RF_Standalone);
		LivePackage->MarkAsGarbage();
	}

	UStaticMesh* MakeSlottedMesh(UWorld& World, const TCHAR* Name, UMaterialInterface* BarkMaterial, UMaterialInterface* LeavesMaterial, UMaterialInterface* MossMaterial)
	{
		UStaticMesh* Source = LoadObject<UStaticMesh>(nullptr, SlottedMeshSourcePath);
		if (Source == nullptr)
		{
			return nullptr;
		}

		UStaticMesh* Mesh = DuplicateObject<UStaticMesh>(Source, &World, Name);
		Mesh->SetFlags(RF_Transient);

		TArray<FStaticMaterial> StaticMaterials;
		StaticMaterials.Add(FStaticMaterial(BarkMaterial, TEXT("Bark"), TEXT("Bark")));
		StaticMaterials.Add(FStaticMaterial(LeavesMaterial, TEXT("Leaves"), TEXT("Leaves")));
		StaticMaterials.Add(FStaticMaterial(MossMaterial, TEXT("Moss"), TEXT("Moss")));
		Mesh->SetStaticMaterials(StaticMaterials);
		FinishBuild(Mesh);
		return Mesh;
	}

	UPackedMesh* BuildPackedMeshWithOverride(UWorld& World, UStaticMesh* Mesh, int32 SlotIndex, UMaterialInterface* Material)
	{
		FPackedMeshBuildInput Input;
		FPackedMeshBuildInput::FInstance& Instance = Input.Instances.AddDefaulted_GetRef();
		Instance.Mesh = Mesh;
		Instance.Transform = FTransform::Identity;
		Instance.MaterialOverrides.SetNum(Mesh->GetStaticMaterials().Num());
		Instance.MaterialOverrides[SlotIndex] = Material;
		return FPackedMeshBuilder::Build(Input, GetTransientPackage());
	}

	void ReassignSlotMaterial(UStaticMesh* Mesh, int32 SlotIndex, UMaterialInterface* Material)
	{
		TArray<FStaticMaterial> StaticMaterials = Mesh->GetStaticMaterials();
		StaticMaterials[SlotIndex].MaterialInterface = Material;
		Mesh->SetStaticMaterials(StaticMaterials);
		FinishBuild(Mesh);
	}

	verse::material* MakeVerseMaterial(verse::mesh_component& Owner, UMaterialInterface* Material)
	{
		verse::material* VerseMaterial = NewObject<verse::material>(&Owner, NAME_None, RF_Transient);
		VerseMaterial->SetAssetPath(Material->GetPathName());
		return VerseMaterial;
	}

	UMaterialInterface* GetRenderedSlotMaterial(verse::mesh_component& MeshComponent, int32 BatchIndex, int32 SlotIndex)
	{
		UMaterialInterface* Material = nullptr;
		int32 CurrentBatchIndex = 0;
		ForEachStaticMeshInterface(MeshComponent, [&Material, &CurrentBatchIndex, BatchIndex, SlotIndex](IStaticMeshComponent& State)
		{
			if (CurrentBatchIndex == BatchIndex)
			{
				if (IPrimitiveComponent* Primitive = State.GetPrimitiveComponentInterface())
				{
					if (IMaterial* RenderedMaterial = static_cast<const FMeshEntityComponentImpl*>(Primitive)->GetMaterial(SlotIndex))
					{
						Material = Cast<UMaterialInterface>(RenderedMaterial->GetUObject());
					}
				}
			}
			++CurrentBatchIndex;
		});
		return Material;
	}

	bool HasSceneProxies()
	{
		return FApp::CanEverRender();
	}

	bool CanInspectSceneProxies(FAutomationTestBase& Test)
	{
		if (HasSceneProxies())
		{
			return true;
		}
		Test.AddInfo(TEXT("Skipped without a renderer: the null scene creates no scene proxies for this spec to inspect"));
		return false;
	}

	/** Reaches the protected render data and per-LOD sections of the instanced proxy a batch draws a non-Nanite part with. */
	struct FStaticMeshSceneProxyAccess : public FStaticMeshSceneProxy
	{
		static const FStaticMeshRenderData* GetRenderData(const FStaticMeshSceneProxy& InProxy)
		{
			return InProxy.*(&FStaticMeshSceneProxyAccess::RenderData);
		}

		static bool DrawsMaterial(const FStaticMeshSceneProxy& InProxy, int32 MaterialIndex, const UMaterialInterface* Material)
		{
			for (const FLODInfo& LOD : InProxy.*(&FStaticMeshSceneProxyAccess::LODs))
			{
				for (const FLODInfo::FSectionInfo& Section : LOD.Sections)
				{
					if ((MaterialIndex == INDEX_NONE || Section.MaterialIndex == MaterialIndex) && Section.Material != nullptr && Section.Material->GetUObject() == Material)
					{
						return true;
					}
				}
			}
			return false;
		}
	};

	/** Whether the proxy draws Material in the sections that render slot MaterialIndex, or in any section for INDEX_NONE. */
	static bool DrawsMaterialImpl(const FPrimitiveSceneProxy& Proxy, int32 MaterialIndex, const UMaterialInterface* Material)
	{
		if (Proxy.IsNaniteMesh())
		{
			for (const Nanite::FSceneProxyBase::FMaterialSection& Section : static_cast<const Nanite::FSceneProxy&>(Proxy).GetMaterialSections())
			{
				if ((MaterialIndex == INDEX_NONE || Section.MaterialIndex == MaterialIndex) && Section.ShadingMaterialProxy != nullptr && Section.ShadingMaterialProxy->GetMaterialInterface() == Material)
				{
					return true;
				}
			}
			return false;
		}
		return FStaticMeshSceneProxyAccess::DrawsMaterial(static_cast<const FStaticMeshSceneProxy&>(Proxy), MaterialIndex, Material);
	}

	bool DrawsMaterial(const FPrimitiveSceneProxy& Proxy, const UMaterialInterface* Material)
	{
		return DrawsMaterialImpl(Proxy, INDEX_NONE, Material);
	}

	bool DrawsMaterialInSlot(const FPrimitiveSceneProxy& Proxy, int32 MaterialIndex, const UMaterialInterface* Material)
	{
		return DrawsMaterialImpl(Proxy, MaterialIndex, Material);
	}

	bool DrawsPartMesh(const FPrimitiveSceneProxy& Proxy, const UStaticMesh* PartMesh)
	{
		if (PartMesh == nullptr)
		{
			return false;
		}
		if (Proxy.IsNaniteMesh())
		{
			return static_cast<const Nanite::FSceneProxy&>(Proxy).GetStaticMesh() == PartMesh;
		}
		return FStaticMeshSceneProxyAccess::GetRenderData(static_cast<const FStaticMeshSceneProxy&>(Proxy)) == PartMesh->GetRenderData();
	}

	/** Runs the navigation repository's dump command on World into OutDump and reads its element total; reports on Test and returns INDEX_NONE when the command or the repository is missing. */
	static int32 DumpNavigationRepository(FAutomationTestBase& Test, UWorld& World, FString& OutDump)
	{
		IConsoleObject* DumpCommandObject = IConsoleManager::Get().FindConsoleObject(TEXT("ai.debug.nav.DumpRepositoryElements"));
		IConsoleCommand* DumpCommand = DumpCommandObject != nullptr ? DumpCommandObject->AsCommand() : nullptr;
		if (DumpCommand == nullptr)
		{
			Test.AddError(TEXT("ai.debug.nav.DumpRepositoryElements should be a registered command"));
			return INDEX_NONE;
		}

		FStringOutputDevice Output;
		DumpCommand->Execute(TArray<FString>(), &World, Output);
		OutDump = Output;

		int32 NumElements = INDEX_NONE;
		if (!FParse::Value(*OutDump, TEXT("Total: "), NumElements))
		{
			Test.AddError(FString::Printf(TEXT("The navigation repository dump of %s reports no total: %s"), *World.GetName(), *OutDump));
			return INDEX_NONE;
		}
		return NumElements;
	}

	FBox FindNavigationElementBounds(FAutomationTestBase& Test, UWorld& World, const FString& OwnerPathName, int32 SubElementId)
	{
		FString Output;
		if (DumpNavigationRepository(Test, World, Output) == INDEX_NONE)
		{
			return FBox(ForceInit);
		}

		// Each element is listed as "<owner path name> - <sub-element id> bounds: [IsValid=..., Min=(X=.. Y=.. Z=..), Max=(...)]".
		const FString Prefix = FString::Printf(TEXT("%s - %d bounds: ["), *OwnerPathName, SubElementId);
		const int32 ElementStart = Output.Find(Prefix, ESearchCase::CaseSensitive);
		const int32 MinStart = ElementStart != INDEX_NONE ? Output.Find(TEXT("Min=("), ESearchCase::CaseSensitive, ESearchDir::FromStart, ElementStart) : INDEX_NONE;
		const int32 MinEnd = MinStart != INDEX_NONE ? Output.Find(TEXT(")"), ESearchCase::CaseSensitive, ESearchDir::FromStart, MinStart) : INDEX_NONE;
		const int32 MaxStart = MinEnd != INDEX_NONE ? Output.Find(TEXT("Max=("), ESearchCase::CaseSensitive, ESearchDir::FromStart, MinEnd) : INDEX_NONE;
		const int32 MaxEnd = MaxStart != INDEX_NONE ? Output.Find(TEXT(")"), ESearchCase::CaseSensitive, ESearchDir::FromStart, MaxStart) : INDEX_NONE;
		FVector Min;
		FVector Max;
		if (MaxEnd == INDEX_NONE || !Min.InitFromString(Output.Mid(MinStart + 5, MinEnd - MinStart - 5)) || !Max.InitFromString(Output.Mid(MaxStart + 5, MaxEnd - MaxStart - 5)))
		{
			Test.AddError(FString::Printf(TEXT("The navigation repository holds no element %s - %d"), *OwnerPathName, SubElementId));
			return FBox(ForceInit);
		}
		return FBox(Min, Max);
	}

	int32 CountNavigationElements(FAutomationTestBase& Test, UWorld& World, const FString& OwnerPathName)
	{
		FString Output;
		const int32 NumElements = DumpNavigationRepository(Test, World, Output);
		if (NumElements == INDEX_NONE)
		{
			return INDEX_NONE;
		}

		if (OwnerPathName.IsEmpty())
		{
			return NumElements;
		}

		// Each element is listed as its owner's path name followed by " - " and its sub-element id (the batch index).
		const FString Prefix = OwnerPathName + TEXT(" - ");
		int32 NumOwnedElements = 0;
		int32 SearchFrom = Output.Find(Prefix, ESearchCase::CaseSensitive);
		while (SearchFrom != INDEX_NONE)
		{
			++NumOwnedElements;
			SearchFrom = Output.Find(Prefix, ESearchCase::CaseSensitive, ESearchDir::FromStart, SearchFrom + Prefix.Len());
		}
		return NumOwnedElements;
	}

	FScopedLogFragmentCounter::FScopedLogFragmentCounter(const FString& InFragment)
		: Fragment(InFragment)
	{
		GLog->AddOutputDevice(this);
	}

	FScopedLogFragmentCounter::~FScopedLogFragmentCounter()
	{
		GLog->RemoveOutputDevice(this);
	}

	void FScopedLogFragmentCounter::Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category)
	{
		if (FCString::Strifind(Message, *Fragment) != nullptr)
		{
			++Count;
		}
	}
}

#endif // WITH_AUTOMATION_WORKER && WITH_EDITOR
