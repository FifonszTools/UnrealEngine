// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "SmartObjectTypes.h"
#include "SmartObjectZoneAnnotations.h"
#include "ZoneGraphTypes.h"
#if WITH_EDITOR && UE_ENABLE_DEBUG_DRAWING
#include "Components/PrimitiveComponent.h"
#include "DebugRenderSceneProxy.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "MassSmartObjectBehaviorDefinition.h"
#include "MassSmartObjectSettings.h"
#include "Misc/NotNull.h"
#include "Misc/ScopeExit.h"
#include "Serialization/ObjectWriter.h"
#include "SmartObjectComponent.h"
#include "SmartObjectDefinition.h"
#include "SmartObjectPersistentCollection.h"
#include "SmartObjectSubsystem.h"
#include "UObject/Package.h"
#include "UObject/PropertyPortFlags.h"
#include "UObject/UnrealType.h"
#include "ZoneGraphAnnotationComponent.h"
#include "ZoneGraphAnnotationSubsystem.h"
#include "ZoneGraphData.h"
#endif // WITH_EDITOR && UE_ENABLE_DEBUG_DRAWING

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::SmartObjects::Tests
{

/** Tests USmartObjectZoneAnnotations::GetSmartObjectLaneLocation on annotation data that holds two smart objects. */
struct FZoneAnnotationsTestBase : FAITestBase
{
	static constexpr int32 LaneIndex = 3;
	static constexpr float DistanceAlongLane = 250.f;

	USmartObjectZoneAnnotations* Annotations = nullptr;
	FZoneGraphDataHandle DataHandle = FZoneGraphDataHandle(/*InIndex=*/0, /*InGeneration=*/1);
	FSmartObjectHandle KnownObject;

	virtual bool SetUp() override
	{
		if (!FAITestBase::SetUp())
		{
			return false;
		}

		KnownObject = FSmartObjectHandleFactory::CreateHandleForDynamicObject();

		FSmartObjectZoneAnnotationsInstanceData InstanceData;
		FSmartObjectAnnotationData& Data = InstanceData.SmartObjectAnnotations.AddDefaulted_GetRef();
		Data.DataHandle = DataHandle;
		const FSmartObjectHandle OtherObject = FSmartObjectHandleFactory::CreateHandleForDynamicObject();
		Data.SmartObjectLaneLocations.Emplace(OtherObject, /*InLaneIndex=*/1, /*InDistanceAlongLane=*/50.f);
		Data.SmartObjectToLaneLocationIndexLookup.Add(OtherObject, 0);
		Data.SmartObjectLaneLocations.Emplace(KnownObject, LaneIndex, DistanceAlongLane);
		Data.SmartObjectToLaneLocationIndexLookup.Add(KnownObject, 1);

		Annotations = NewAutoDestroyObject<USmartObjectZoneAnnotations>();
		Annotations->ApplyComponentInstanceData(&InstanceData);
		return true;
	}
};

struct FZoneAnnotations_KnownObject : FZoneAnnotationsTestBase
{
	virtual bool InstantTest() override
	{
		const TOptional<FSmartObjectLaneLocation> Location = Annotations->GetSmartObjectLaneLocation(DataHandle, KnownObject);

		AITEST_TRUE("An object in the annotation data is expected to have a lane location", Location.IsSet());
		AITEST_EQUAL("The lane location is expected to be the one stored for the object", Location->ObjectHandle, KnownObject);
		AITEST_EQUAL("The lane index is expected to be the stored one", Location->LaneIndex, LaneIndex);
		AITEST_EQUAL("The distance along the lane is expected to be the stored one", Location->DistanceAlongLane, DistanceAlongLane);
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FZoneAnnotations_KnownObject, "System.Mass.SmartObjects.ZoneAnnotations.LaneLocation.KnownObject");

struct FZoneAnnotations_UnknownObject : FZoneAnnotationsTestBase
{
	virtual bool InstantTest() override
	{
		const FSmartObjectHandle UnknownObject = FSmartObjectHandleFactory::CreateHandleForDynamicObject();
		AITEST_NOT_NULL("The annotation data of the zone graph data", Annotations->GetAnnotationData(DataHandle));

		const TOptional<FSmartObjectLaneLocation> Location = Annotations->GetSmartObjectLaneLocation(DataHandle, UnknownObject);

		AITEST_FALSE("An object missing from the annotation data is not expected to have a lane location", Location.IsSet());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FZoneAnnotations_UnknownObject, "System.Mass.SmartObjects.ZoneAnnotations.LaneLocation.UnknownObject");

struct FZoneAnnotations_UnknownZoneGraphData : FZoneAnnotationsTestBase
{
	virtual bool InstantTest() override
	{
		const FZoneGraphDataHandle UnknownDataHandle(/*InIndex=*/1, /*InGeneration=*/1);

		const TOptional<FSmartObjectLaneLocation> Location = Annotations->GetSmartObjectLaneLocation(UnknownDataHandle, KnownObject);

		AITEST_FALSE("Zone graph data without annotation data is not expected to give a lane location", Location.IsSet());
		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST(FZoneAnnotations_UnknownZoneGraphData, "System.Mass.SmartObjects.ZoneAnnotations.LaneLocation.UnknownZoneGraphData");

#if WITH_EDITOR && UE_ENABLE_DEBUG_DRAWING

/** Editor-world fixture with a single straight ZoneGraph lane along X in [0, 1000]. */
struct FZoneAnnotationsEditorTestBase : FAITestBase
{
	UPackage* WorldPackage = nullptr;
	UWorld* EditorWorld = nullptr;
	AZoneGraphData* ZoneGraphData = nullptr;
	USmartObjectDefinition* Definition = nullptr;
	FZoneGraphTag SavedSmartObjectTag;
	float SavedSearchExtents = 500.f;
	bool bInitializeWorldComponentsInSetUp = true;

	virtual bool SetUp() override
	{
		if (!FAITestBase::SetUp())
		{
			return false;
		}

		UMassSmartObjectSettings* Settings = GetMutableDefault<UMassSmartObjectSettings>();
		SavedSmartObjectTag = Settings->SmartObjectTag;
		SavedSearchExtents = Settings->SearchExtents;
		Settings->SmartObjectTag = FZoneGraphTag(1);
		Settings->SearchExtents = 500.f;

		const FString PackageName = FString::Printf(TEXT("/Temp/MassSmartObjectZoneAnnotationsTest_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
		WorldPackage = CreatePackage(*PackageName);
		if (WorldPackage == nullptr)
		{
			return false;
		}

		UWorld::InitializationValues IVS;
		IVS.InitializeScenes(true);
		IVS.AllowAudioPlayback(false);
		IVS.RequiresHitProxies(false);
		IVS.CreatePhysicsScene(false);
		IVS.CreateNavigation(false);
		IVS.CreateAISystem(false);
		IVS.ShouldSimulatePhysics(false);
		IVS.EnableTraceCollision(false);
		IVS.SetTransactional(false);
		IVS.CreateFXSystem(false);

		EditorWorld = UWorld::CreateWorld(EWorldType::Editor, /*bInformEngineOfWorld=*/false, NAME_None, WorldPackage, /*bAddToRoot=*/true, SP_NumPlatforms, &IVS, /*bInSkipInitWorld=*/true);
		if (EditorWorld == nullptr)
		{
			return false;
		}

		FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Editor);
		WorldContext.SetCurrentWorld(EditorWorld);
		EditorWorld->InitWorld(IVS);

		Definition = NewObject<USmartObjectDefinition>(WorldPackage);
		FSmartObjectSlotDefinition& Slot = Definition->DebugAddSlot();
		Slot.BehaviorDefinitions.Add(NewObject<USmartObjectMassBehaviorDefinition>(Definition));
		Definition->Validate();

		ZoneGraphData = EditorWorld->SpawnActor<AZoneGraphData>();
		if (ZoneGraphData == nullptr)
		{
			return false;
		}
		PopulateStraightLane(ZoneGraphData->GetStorageMutable());

		if (bInitializeWorldComponentsInSetUp)
		{
			EditorWorld->UpdateWorldComponents(/*bRerunConstructionScripts=*/false, /*bCurrentLevelOnly=*/false);
		}

		return true;
	}

	virtual void TearDown() override
	{
		UMassSmartObjectSettings* Settings = GetMutableDefault<UMassSmartObjectSettings>();
		Settings->SmartObjectTag = SavedSmartObjectTag;
		Settings->SearchExtents = SavedSearchExtents;

		if (EditorWorld != nullptr)
		{
			EditorWorld->DestroyWorld(/*bInformEngineOfWorld=*/false);
			GEngine->DestroyWorldContext(EditorWorld);
			EditorWorld = nullptr;
		}

		if (WorldPackage != nullptr)
		{
			WorldPackage->SetDirtyFlag(false);
			WorldPackage->SetFlags(RF_Transient);
			WorldPackage->MarkAsGarbage();
			WorldPackage = nullptr;
		}

		FAITestBase::TearDown();
	}

	static void PopulateStraightLane(FZoneGraphStorage& Storage)
	{
		const FZoneGraphDataHandle PreservedHandle = Storage.DataHandle;
		Storage.Reset();
		Storage.DataHandle = PreservedHandle;

		const FBox LaneBounds(FVector(-50.0, -50.0, -50.0), FVector(1050.0, 50.0, 50.0));
		Storage.Bounds = LaneBounds;

		FZoneData& Zone = Storage.Zones.AddDefaulted_GetRef();
		Zone.BoundaryPointsBegin = 0;
		Zone.BoundaryPointsEnd = 0;
		Zone.LanesBegin = 0;
		Zone.LanesEnd = 1;
		Zone.Bounds = LaneBounds;
		Zone.Tags = FZoneGraphTagMask::All;

		FZoneLaneData& Lane = Storage.Lanes.AddDefaulted_GetRef();
		Lane.Width = 100.f;
		Lane.Tags = FZoneGraphTagMask::All;
		Lane.PointsBegin = 0;
		Lane.PointsEnd = 2;
		Lane.LinksBegin = 0;
		Lane.LinksEnd = 0;
		Lane.ZoneIndex = 0;
		Lane.StartEntryId = 0;
		Lane.EndEntryId = 1;

		Storage.LanePoints.Add(FVector(0.0, 0.0, 0.0));
		Storage.LanePoints.Add(FVector(1000.0, 0.0, 0.0));
		Storage.LanePointProgressions.Add(0.f);
		Storage.LanePointProgressions.Add(1000.f);
		Storage.LaneTangentVectors.Add(FVector(1.0, 0.0, 0.0));
		Storage.LaneTangentVectors.Add(FVector(1.0, 0.0, 0.0));
		Storage.LaneUpVectors.Add(FVector(0.0, 0.0, 1.0));
		Storage.LaneUpVectors.Add(FVector(0.0, 0.0, 1.0));

		struct FTestZoneGraphBVTree : FZoneGraphBVTree
		{
			void InitSingleZone(const FVector& InOrigin)
			{
				Origin = InOrigin;
				QuantizationScale = 1.f;
				Nodes.Reset();
				FZoneGraphBVNode& Leaf = Nodes.Emplace_GetRef(uint16(0), uint16(0), uint16(0), MAX_uint16, MAX_uint16, MAX_uint16);
				Leaf.Index = 0;
			}
		};
		static_cast<FTestZoneGraphBVTree&>(Storage.ZoneBVTree).InitSingleZone(LaneBounds.Min);
	}

	USmartObjectComponent* SpawnSmartObjectComponent(const FVector& Location) const
	{
		AActor* Actor = EditorWorld->SpawnActor<AActor>();
		USmartObjectComponent* Component = NewObject<USmartObjectComponent>(Actor);
		Component->SetDefinition(Definition);
		Component->SetWorldLocation(Location);
		Actor->SetRootComponent(Component);
		Component->RegisterComponent();
		return Component;
	}

	USmartObjectZoneAnnotations* SpawnAnnotationsComponent(const bool bEnableDebugDrawing) const
	{
		AActor* Actor = EditorWorld->SpawnActor<AActor>();
		USmartObjectZoneAnnotations* Annotations = NewObject<USmartObjectZoneAnnotations>(Actor);
		SetEnableDebugDrawing(Annotations, bEnableDebugDrawing);
		Actor->SetRootComponent(Annotations);
		Annotations->RegisterComponent();
		return Annotations;
	}

	static void SetEnableDebugDrawing(const TNotNull<USmartObjectZoneAnnotations*> Annotations, const bool bEnable)
	{
		static const FName DebugDrawPropName("bEnableDebugDrawing", FNAME_Find);
		FBoolProperty* DebugDrawProp = FindFProperty<FBoolProperty>(UZoneGraphAnnotationComponent::StaticClass(), DebugDrawPropName);
		check(DebugDrawProp != nullptr);
		DebugDrawProp->SetPropertyValue_InContainer(Annotations, bEnable);
	}

	static void CollectDebugDraw(const TNotNull<UZoneGraphAnnotationComponent*> Annotations, TArray<FDebugRenderSceneProxy::FSphere>& OutSpheres, TArray<FDebugRenderSceneProxy::FDashedLine>& OutDashedLines)
	{
		FZoneGraphAnnotationSceneProxy DebugProxy(*Annotations);
		Annotations->DebugDraw(&DebugProxy);
		OutSpheres = MoveTemp(DebugProxy.Spheres);
		OutDashedLines = MoveTemp(DebugProxy.DashedLines);
	}

	static void SerializeForPieDuplication(const TNotNull<UObject*> Object)
	{
		TArray<uint8> SerializedBytes;
		FObjectWriter PieWriter(Object, SerializedBytes, /*bIgnoreClassRef=*/false, /*bIgnoreArchetypeRef=*/false, /*bDoDelta=*/true, /*AdditionalPortFlags=*/PPF_DuplicateForPIE);
	}

	static void NotifyPropertyChanged(const TNotNull<UObject*> Object, const TNotNull<FProperty*> Property)
	{
		FEditPropertyChain PropertyChain;
		PropertyChain.AddHead(Property);
		PropertyChain.SetActivePropertyNode(Property);
		PropertyChain.SetActiveMemberPropertyNode(Property);
		FPropertyChangedEvent PropertyEvent(Property);
		FPropertyChangedChainEvent ChainEvent(PropertyChain, PropertyEvent);
		Object->PostEditChangeChainProperty(ChainEvent);
	}

	static UPrimitiveComponent* FindSmartObjectRenderingComponent(const TNotNull<const UWorld*> World)
	{
		static const FName RenderingActorClassName("SmartObjectSubsystemRenderingActor");
		for (TActorIterator<AActor> It(World); It; ++It)
		{
			if (AActor* Actor = *It; Actor != nullptr && Actor->GetClass()->GetFName() == RenderingActorClassName)
			{
				return Actor->FindComponentByClass<UPrimitiveComponent>();
			}
		}
		return nullptr;
	}
};

struct FZoneAnnotationsEditor_AddMoveDeleteUpdatesDebugDraw : FZoneAnnotationsEditorTestBase
{
	virtual bool InstantTest() override
	{
		USmartObjectZoneAnnotations* Annotations = SpawnAnnotationsComponent(/*bEnableDebugDrawing=*/true);
		const FZoneGraphDataHandle DataHandle = ZoneGraphData->GetStorage().DataHandle;
		AITEST_TRUE("ZoneGraphData handle is valid", DataHandle.IsValid());

		const USmartObjectComponent* CompA = SpawnSmartObjectComponent(FVector(200.0, 100.0, 0.0));
		AActor* ActorA = CompA->GetOwner();
		EditorWorld->Tick(LEVELTICK_All, 0.016f);

		TArray<FDebugRenderSceneProxy::FSphere> Spheres;
		TArray<FDebugRenderSceneProxy::FDashedLine> DashedLines;
		CollectDebugDraw(Annotations, Spheres, DashedLines);
		AITEST_EQUAL("DebugDraw has 2 spheres after adding SmartObject A", Spheres.Num(), 2);
		AITEST_EQUAL("DebugDraw has 1 dashed line after adding SmartObject A", DashedLines.Num(), 1);

		const TOptional<FSmartObjectLaneLocation> LocA = Annotations->GetSmartObjectLaneLocation(DataHandle, CompA->GetRegisteredHandle());
		AITEST_TRUE("SmartObject A has a lane location", LocA.IsSet());
		AITEST_TRUE("SmartObject A projects near X=200", FMath::IsNearlyEqual(LocA->DistanceAlongLane, 200.f, 1.f));

		// Move C++ actor directly without Blueprint RerunConstructionScripts.
		ActorA->SetActorLocation(FVector(600.0, 100.0, 0.0));
		EditorWorld->Tick(LEVELTICK_All, 0.016f);

		CollectDebugDraw(Annotations, Spheres, DashedLines);
		AITEST_EQUAL("DebugDraw still has 2 spheres after moving SmartObject A", Spheres.Num(), 2);
		AITEST_TRUE("Lane sphere moved to X=600", Spheres[0].Location.Equals(FVector(600.0, 0.0, 0.0), 1.0));
		AITEST_TRUE("Object sphere moved to X=600", Spheres[1].Location.Equals(FVector(600.0, 100.0, 0.0), 1.0));

		SpawnSmartObjectComponent(FVector(800.0, 100.0, 0.0));
		EditorWorld->Tick(LEVELTICK_All, 0.016f);

		CollectDebugDraw(Annotations, Spheres, DashedLines);
		AITEST_EQUAL("DebugDraw has 4 spheres after adding SmartObject B", Spheres.Num(), 4);
		AITEST_EQUAL("DebugDraw has 2 dashed lines after adding SmartObject B", DashedLines.Num(), 2);

		ActorA->Destroy();
		EditorWorld->Tick(LEVELTICK_All, 0.016f);

		CollectDebugDraw(Annotations, Spheres, DashedLines);
		AITEST_EQUAL("DebugDraw has 2 spheres after deleting SmartObject A", Spheres.Num(), 2);
		AITEST_EQUAL("DebugDraw has 1 dashed line after deleting SmartObject A", DashedLines.Num(), 1);
		AITEST_TRUE("Remaining lane sphere is SmartObject B at X=800", Spheres[0].Location.Equals(FVector(800.0, 0.0, 0.0), 1.0));

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(
	FZoneAnnotationsEditor_AddMoveDeleteUpdatesDebugDraw
	, "System.Mass.SmartObjects.ZoneAnnotations.Editor.AddMoveDeleteUpdatesDebugDraw"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

struct FZoneAnnotationsEditor_RebuildPreservesDataHandleAndCollectionUnregister : FZoneAnnotationsEditorTestBase
{
	virtual bool InstantTest() override
	{
		USmartObjectZoneAnnotations* Annotations = SpawnAnnotationsComponent(/*bEnableDebugDrawing=*/true);
		const FZoneGraphDataHandle DataHandle = ZoneGraphData->GetStorage().DataHandle;
		USmartObjectSubsystem* SmartObjectSubsystem = UWorld::GetSubsystem<USmartObjectSubsystem>(EditorWorld);
		AITEST_NOT_NULL("SmartObjectSubsystem exists", SmartObjectSubsystem);

		AActor* CollectionOwner = EditorWorld->SpawnActor<AActor>();
		USmartObjectComponent* SourceComp = NewObject<USmartObjectComponent>(CollectionOwner);
		SourceComp->SetDefinition(Definition);
		SourceComp->SetWorldLocation(FVector(350.0, 100.0, 0.0));
		CollectionOwner->SetRootComponent(SourceComp);

		ASmartObjectPersistentCollection* Collection = EditorWorld->SpawnActor<ASmartObjectPersistentCollection>();
		bool bAlreadyInCollection = false;
		const FSmartObjectCollectionEntry* AddedEntry = Collection->GetMutableSmartObjectContainer().AddSmartObject(SourceComp, bAlreadyInCollection);
		AITEST_NOT_NULL("Collection entry added", AddedEntry);

		// Unregister the auto-registered empty collection before registering the populated one.
		SmartObjectSubsystem->UnregisterCollection(*Collection);
		const ESmartObjectCollectionRegistrationResult RegResult = SmartObjectSubsystem->RegisterCollection(*Collection);
		AITEST_EQUAL("RegisterCollection succeeded", RegResult, ESmartObjectCollectionRegistrationResult::Succeeded);

		const FSmartObjectAnnotationData* AnnotationData = Annotations->GetAnnotationData(DataHandle);
		AITEST_NOT_NULL("AnnotationData exists after OnMainCollectionChanged rebuild", AnnotationData);
		AITEST_TRUE("DataHandle is preserved after RebuildForAllGraphs", AnnotationData->IsValid());
		AITEST_EQUAL("DataHandle matches ZoneGraphData", AnnotationData->DataHandle, DataHandle);

		TArray<FDebugRenderSceneProxy::FSphere> Spheres;
		TArray<FDebugRenderSceneProxy::FDashedLine> DashedLines;
		CollectDebugDraw(Annotations, Spheres, DashedLines);
		AITEST_EQUAL("DebugDraw has 2 spheres after RegisterCollection", Spheres.Num(), 2);

		// Unregistering must broadcast OnMainCollectionChanged and clear debug draw.
		SmartObjectSubsystem->UnregisterCollection(*Collection);

		AnnotationData = Annotations->GetAnnotationData(DataHandle);
		AITEST_NOT_NULL("AnnotationData exists after UnregisterCollection", AnnotationData);
		AITEST_TRUE("DataHandle remains valid after UnregisterCollection rebuild", AnnotationData->IsValid());

		CollectDebugDraw(Annotations, Spheres, DashedLines);
		AITEST_EQUAL("DebugDraw has 0 spheres after UnregisterCollection", Spheres.Num(), 0);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(
	FZoneAnnotationsEditor_RebuildPreservesDataHandleAndCollectionUnregister
	, "System.Mass.SmartObjects.ZoneAnnotations.Editor.RebuildPreservesDataHandleAndCollectionUnregister"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

struct FZoneAnnotationsEditor_ReloadOrderDoesNotWipeOrDirtyPackage : FZoneAnnotationsEditorTestBase
{
	FZoneAnnotationsEditor_ReloadOrderDoesNotWipeOrDirtyPackage()
	{
		bInitializeWorldComponentsInSetUp = false;
	}

	virtual bool InstantTest() override
	{
		// Register actors before UpdateWorldComponents to match level-load order.
		SpawnSmartObjectComponent(FVector(300.0, 100.0, 0.0));
		USmartObjectZoneAnnotations* Annotations = SpawnAnnotationsComponent(/*bEnableDebugDrawing=*/true);

		const USmartObjectSubsystem* SmartObjectSubsystem = UWorld::GetSubsystem<USmartObjectSubsystem>(EditorWorld);
		AITEST_NOT_NULL("SmartObjectSubsystem exists", SmartObjectSubsystem);
		AITEST_FALSE("SmartObjectSubsystem runtime is not initialized before UpdateWorldComponents", SmartObjectSubsystem->IsRuntimeInitialized());

		WorldPackage->SetDirtyFlag(false);
		AITEST_FALSE("WorldPackage starts clean", WorldPackage->IsDirty());

		EditorWorld->UpdateWorldComponents(/*bRerunConstructionScripts=*/false, /*bCurrentLevelOnly=*/false);
		AITEST_TRUE("SmartObjectSubsystem runtime initialized by UpdateWorldComponents", SmartObjectSubsystem->IsRuntimeInitialized());

		EditorWorld->Tick(LEVELTICK_All, 0.016f);

		const FZoneGraphDataHandle DataHandle = ZoneGraphData->GetStorage().DataHandle;
		const FSmartObjectAnnotationData* AnnotationData = Annotations->GetAnnotationData(DataHandle);
		AITEST_NOT_NULL("AnnotationData exists after reload", AnnotationData);
		AITEST_TRUE("AnnotationData DataHandle is valid after reload", AnnotationData->IsValid());

		TArray<FDebugRenderSceneProxy::FSphere> Spheres;
		TArray<FDebugRenderSceneProxy::FDashedLine> DashedLines;
		CollectDebugDraw(Annotations, Spheres, DashedLines);
		AITEST_EQUAL("DebugDraw shows 2 spheres after level reload", Spheres.Num(), 2);
		AITEST_EQUAL("DebugDraw shows 1 dashed line after level reload", DashedLines.Num(), 1);
		AITEST_FALSE("Level reload must not spuriously dirty the world package", WorldPackage->IsDirty());

		// Adding a SmartObject after load must dirty the package so the clean-load assertion is non-vacuous.
		SpawnSmartObjectComponent(FVector(700.0, 100.0, 0.0));
		AITEST_TRUE("Adding a SmartObject after reload marks the world package dirty", WorldPackage->IsDirty());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(
	FZoneAnnotationsEditor_ReloadOrderDoesNotWipeOrDirtyPackage
	, "System.Mass.SmartObjects.ZoneAnnotations.Editor.ReloadOrderDoesNotWipeOrDirtyPackage"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

struct FZoneAnnotationsEditor_ToggleDebugDrawAndUndoFlushPendingRebuild : FZoneAnnotationsEditorTestBase
{
	virtual bool InstantTest() override
	{
		USmartObjectZoneAnnotations* Annotations = SpawnAnnotationsComponent(/*bEnableDebugDrawing=*/false);

		SpawnSmartObjectComponent(FVector(400.0, 100.0, 0.0));

		// Toggle bEnableDebugDrawing via base-pointer dispatch without ticking.
		SetEnableDebugDrawing(Annotations, true);
		static const FName DebugDrawPropName("bEnableDebugDrawing", FNAME_Find);
		FProperty* DebugDrawProp = FindFProperty<FProperty>(UZoneGraphAnnotationComponent::StaticClass(), DebugDrawPropName);
		AITEST_NOT_NULL("bEnableDebugDrawing property found", DebugDrawProp);

		NotifyPropertyChanged(Annotations, DebugDrawProp);

		TArray<FDebugRenderSceneProxy::FSphere> Spheres;
		TArray<FDebugRenderSceneProxy::FDashedLine> DashedLines;
		CollectDebugDraw(Annotations, Spheres, DashedLines);
		AITEST_EQUAL("Toggling bEnableDebugDrawing flushes pending rebuild immediately", Spheres.Num(), 2);

		SpawnSmartObjectComponent(FVector(700.0, 100.0, 0.0));
		static_cast<UObject*>(Annotations)->PostEditUndo();

		CollectDebugDraw(Annotations, Spheres, DashedLines);
		AITEST_EQUAL("PostEditUndo flushes pending rebuild immediately", Spheres.Num(), 4);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(
	FZoneAnnotationsEditor_ToggleDebugDrawAndUndoFlushPendingRebuild
	, "System.Mass.SmartObjects.ZoneAnnotations.Editor.ToggleDebugDrawAndUndoFlushPendingRebuild"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

struct FZoneAnnotationsEditor_IdleTickGatingAndPiePause : FZoneAnnotationsEditorTestBase
{
	virtual bool InstantTest() override
	{
		const UZoneGraphAnnotationSubsystem* AnnotationSubsystem = UWorld::GetSubsystem<UZoneGraphAnnotationSubsystem>(EditorWorld);
		AITEST_NOT_NULL("ZoneGraphAnnotationSubsystem exists", AnnotationSubsystem);
		AITEST_TRUE("Editor world subsystem reports IsTickableInEditor() == true", AnnotationSubsystem->IsTickableInEditor());

		SpawnAnnotationsComponent(/*bEnableDebugDrawing=*/true);
		EditorWorld->Tick(LEVELTICK_All, 0.016f);
		AITEST_FALSE("Subsystem is not tickable when idle in editor", AnnotationSubsystem->IsTickable());

		SpawnSmartObjectComponent(FVector(250.0, 100.0, 0.0));
		AITEST_TRUE("Subsystem becomes tickable after SmartObject change", AnnotationSubsystem->IsTickable());

		EditorWorld->Tick(LEVELTICK_All, 0.016f);
		AITEST_FALSE("Subsystem returns to idle after flushing one editor tick", AnnotationSubsystem->IsTickable());

		// PIE worlds must not tick in editor so PIE pause semantics stay intact.
		UWorld::InitializationValues PieIVS;
		PieIVS.InitializeScenes(false);
		PieIVS.AllowAudioPlayback(false);
		PieIVS.CreatePhysicsScene(false);
		PieIVS.CreateNavigation(false);
		PieIVS.CreateAISystem(false);
		PieIVS.CreateFXSystem(false);
		UWorld* PieWorld = UWorld::CreateWorld(EWorldType::PIE, /*bInformEngineOfWorld=*/false, NAME_None, /*InWorldPackage=*/nullptr, /*bAddToRoot=*/true, SP_NumPlatforms, &PieIVS, /*bInSkipInitWorld=*/true);
		AITEST_NOT_NULL("PIE world created", PieWorld);
		FWorldContext& PieContext = GEngine->CreateNewWorldContext(EWorldType::PIE);
		PieContext.SetCurrentWorld(PieWorld);
		PieWorld->InitWorld(PieIVS);
		ON_SCOPE_EXIT
		{
			PieWorld->DestroyWorld(/*bInformEngineOfWorld=*/false);
			GEngine->DestroyWorldContext(PieWorld);
		};

		const UZoneGraphAnnotationSubsystem* PieAnnotationSubsystem = UWorld::GetSubsystem<UZoneGraphAnnotationSubsystem>(PieWorld);
		AITEST_NOT_NULL("PIE ZoneGraphAnnotationSubsystem exists", PieAnnotationSubsystem);
		AITEST_FALSE("PIE world subsystem must report IsTickableInEditor() == false", PieAnnotationSubsystem->IsTickableInEditor());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(
	FZoneAnnotationsEditor_IdleTickGatingAndPiePause
	, "System.Mass.SmartObjects.ZoneAnnotations.Editor.IdleTickGatingAndPiePause"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

struct FZoneAnnotationsEditor_SettingsSearchExtentsRebuildsAnnotations : FZoneAnnotationsEditorTestBase
{
	virtual bool InstantTest() override
	{
		USmartObjectZoneAnnotations* Annotations = SpawnAnnotationsComponent(/*bEnableDebugDrawing=*/true);

		SpawnSmartObjectComponent(FVector(300.0, 400.0, 0.0));
		EditorWorld->Tick(LEVELTICK_All, 0.016f);

		TArray<FDebugRenderSceneProxy::FSphere> Spheres;
		TArray<FDebugRenderSceneProxy::FDashedLine> DashedLines;
		CollectDebugDraw(Annotations, Spheres, DashedLines);
		AITEST_EQUAL("SmartObject at distance 400 is within default SearchExtents=500", Spheres.Num(), 2);

		const UZoneGraphAnnotationSubsystem* AnnotationSubsystem = UWorld::GetSubsystem<UZoneGraphAnnotationSubsystem>(EditorWorld);
		AITEST_NOT_NULL("ZoneGraphAnnotationSubsystem exists", AnnotationSubsystem);

		UMassSmartObjectSettings* Settings = GetMutableDefault<UMassSmartObjectSettings>();
		FProperty* SearchExtentsProp = FindFProperty<FProperty>(
			UMassSmartObjectSettings::StaticClass()
			, GET_MEMBER_NAME_CHECKED(UMassSmartObjectSettings, SearchExtents));
		AITEST_NOT_NULL("SearchExtents property found", SearchExtentsProp);

		WorldPackage->SetDirtyFlag(false);
		AITEST_FALSE("WorldPackage starts clean before SearchExtents edit", WorldPackage->IsDirty());

		Settings->SearchExtents = 200.f;
		NotifyPropertyChanged(Settings, SearchExtentsProp);
		AITEST_TRUE("Changing SearchExtents marks the world package dirty", WorldPackage->IsDirty());
		AITEST_TRUE("Changing SearchExtents defers rebuild to editor tick", AnnotationSubsystem->IsTickable());

		CollectDebugDraw(Annotations, Spheres, DashedLines);
		AITEST_EQUAL("DebugDraw has not rebuilt synchronously before editor tick", Spheres.Num(), 2);

		EditorWorld->Tick(LEVELTICK_All, 0.016f);
		AITEST_FALSE("Editor tick clears rebuild request after SearchExtents edit", AnnotationSubsystem->IsTickable());
		CollectDebugDraw(Annotations, Spheres, DashedLines);
		AITEST_EQUAL("Reducing SearchExtents to 200 discards SmartObject at distance 400", Spheres.Num(), 0);

		// Unrelated PostEditUndo (neither SmartObjectTag nor SearchExtents changed) must not dirty or schedule a rebuild.
		WorldPackage->SetDirtyFlag(false);
		AITEST_FALSE("WorldPackage starts clean before unrelated PostEditUndo", WorldPackage->IsDirty());
		static_cast<UObject*>(Settings)->PostEditUndo();
		AITEST_FALSE("Unrelated PostEditUndo does not dirty the world package", WorldPackage->IsDirty());
		AITEST_FALSE("Unrelated PostEditUndo does not request an editor tick", AnnotationSubsystem->IsTickable());

		// Undo restoring SearchExtents back to 500 must dirty and schedule a deferred rebuild.
		Settings->SearchExtents = 500.f;
		static_cast<UObject*>(Settings)->PostEditUndo();
		AITEST_TRUE("Undoing SearchExtents marks the world package dirty", WorldPackage->IsDirty());
		AITEST_TRUE("Undoing SearchExtents defers rebuild to editor tick", AnnotationSubsystem->IsTickable());

		EditorWorld->Tick(LEVELTICK_All, 0.016f);
		AITEST_FALSE("Editor tick clears rebuild request after SearchExtents undo", AnnotationSubsystem->IsTickable());
		CollectDebugDraw(Annotations, Spheres, DashedLines);
		AITEST_EQUAL("Undoing SearchExtents to 500 restores SmartObject at distance 400", Spheres.Num(), 2);

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(
	FZoneAnnotationsEditor_SettingsSearchExtentsRebuildsAnnotations
	, "System.Mass.SmartObjects.ZoneAnnotations.Editor.SettingsSearchExtentsRebuildsAnnotations"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

struct FZoneAnnotationsEditor_PieDuplicationAndDisabledDebugDrawStaysFresh : FZoneAnnotationsEditorTestBase
{
	virtual bool InstantTest() override
	{
		USmartObjectZoneAnnotations* Annotations = SpawnAnnotationsComponent(/*bEnableDebugDrawing=*/false);
		const FZoneGraphDataHandle DataHandle = ZoneGraphData->GetStorage().DataHandle;

		// Duplicate for PIE before any editor tick while debug draw is disabled.
		const USmartObjectComponent* CompA = SpawnSmartObjectComponent(FVector(250.0, 100.0, 0.0));

		SerializeForPieDuplication(Annotations);

		const TOptional<FSmartObjectLaneLocation> LocA = Annotations->GetSmartObjectLaneLocation(DataHandle, CompA->GetRegisteredHandle());
		AITEST_TRUE("PIE duplication flushes pending rebuild even when bEnableDebugDrawing is false", LocA.IsSet());
		AITEST_TRUE("SmartObject A projects near X=250", FMath::IsNearlyEqual(LocA->DistanceAlongLane, 250.f, 1.f));

		const USmartObjectComponent* CompB = SpawnSmartObjectComponent(FVector(750.0, 100.0, 0.0));
		EditorWorld->Tick(LEVELTICK_All, 0.016f);

		const TOptional<FSmartObjectLaneLocation> LocB = Annotations->GetSmartObjectLaneLocation(DataHandle, CompB->GetRegisteredHandle());
		AITEST_TRUE("Editor tick flushes pending rebuild even when bEnableDebugDrawing is false", LocB.IsSet());
		AITEST_TRUE("SmartObject B projects near X=750", FMath::IsNearlyEqual(LocB->DistanceAlongLane, 750.f, 1.f));

		// Flushing via Serialize with debug draw enabled must keep an editor tick queued.
		SetEnableDebugDrawing(Annotations, true);
		SpawnSmartObjectComponent(FVector(500.0, 100.0, 0.0));

		SerializeForPieDuplication(Annotations);

		const UZoneGraphAnnotationSubsystem* AnnotationSubsystem = UWorld::GetSubsystem<UZoneGraphAnnotationSubsystem>(EditorWorld);
		AITEST_NOT_NULL("ZoneGraphAnnotationSubsystem exists", AnnotationSubsystem);
		AITEST_TRUE("Deferred debug-draw refresh keeps editor tick requested after Serialize", AnnotationSubsystem->IsTickable());

		EditorWorld->Tick(LEVELTICK_All, 0.016f);
		AITEST_FALSE("Editor tick clears deferred debug-draw refresh request", AnnotationSubsystem->IsTickable());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(
	FZoneAnnotationsEditor_PieDuplicationAndDisabledDebugDrawStaysFresh
	, "System.Mass.SmartObjects.ZoneAnnotations.Editor.PieDuplicationAndDisabledDebugDrawStaysFresh"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);

struct FZoneAnnotationsEditor_RenderStateUpdates : FZoneAnnotationsEditorTestBase
{
	virtual bool InstantTest() override
	{
		// Run before spawning SmartObjects so an empty FZoneGraphAnnotationTagContainer is valid.
		USmartObjectZoneAnnotations* Annotations = SpawnAnnotationsComponent(/*bEnableDebugDrawing=*/false);
		EditorWorld->SendAllEndOfFrameUpdates();
		AITEST_TRUE("Annotations render state is created", Annotations->IsRenderStateCreated());
		AITEST_FALSE("Render state is clean before TickAnnotation", Annotations->IsRenderStateDirty());

		FZoneGraphAnnotationTagContainer TagContainer;
		static_cast<UZoneGraphAnnotationComponent*>(Annotations)->TickAnnotation(0.016f, TagContainer);
		AITEST_FALSE("TickAnnotation does not dirty render state when bEnableDebugDrawing is false", Annotations->IsRenderStateDirty());

		SetEnableDebugDrawing(Annotations, true);
		static_cast<UZoneGraphAnnotationComponent*>(Annotations)->TickAnnotation(0.016f, TagContainer);
		AITEST_TRUE("TickAnnotation dirties render state when bEnableDebugDrawing is true", Annotations->IsRenderStateDirty());

		// Removing a SmartObject must dirty the SmartObjectSubsystemRenderingActor render state.
		AActor* ActorA = SpawnSmartObjectComponent(FVector(200.0, 100.0, 0.0))->GetOwner();
		EditorWorld->SendAllEndOfFrameUpdates();

		const UPrimitiveComponent* RenderingComp = FindSmartObjectRenderingComponent(EditorWorld);
		AITEST_NOT_NULL("SmartObjectSubsystemRenderingActor primitive component exists", RenderingComp);
		AITEST_TRUE("RenderingComp render state is created", RenderingComp->IsRenderStateCreated());
		AITEST_FALSE("RenderingComp render state is clean before deletion", RenderingComp->IsRenderStateDirty());

		ActorA->Destroy();
		AITEST_TRUE("RenderingComp render state is dirtied on SmartObject removal", RenderingComp->IsRenderStateDirty());

		// Flushing via Serialize with debug draw enabled must still dirty render state on the next editor tick.
		EditorWorld->Tick(LEVELTICK_All, 0.016f);
		EditorWorld->SendAllEndOfFrameUpdates();
		AITEST_FALSE("Annotations render state is clean before post-Serialize tick", Annotations->IsRenderStateDirty());

		SpawnSmartObjectComponent(FVector(500.0, 100.0, 0.0));

		SerializeForPieDuplication(Annotations);
		AITEST_FALSE("Serialize itself does not dirty render state", Annotations->IsRenderStateDirty());

		EditorWorld->Tick(LEVELTICK_All, 0.016f);
		AITEST_TRUE("Editor tick after Serialize marks render state dirty for debug draw", Annotations->IsRenderStateDirty());

		return true;
	}
};
IMPLEMENT_AI_INSTANT_TEST_WITH_FLAGS(
	FZoneAnnotationsEditor_RenderStateUpdates
	, "System.Mass.SmartObjects.ZoneAnnotations.Editor.RenderStateUpdates"
	, EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter | EAutomationTestFlags::NonNullRHI);

#endif // WITH_EDITOR && UE_ENABLE_DEBUG_DRAWING

} // UE::Mass::SmartObjects::Tests

UE_ENABLE_OPTIMIZATION_SHIP
