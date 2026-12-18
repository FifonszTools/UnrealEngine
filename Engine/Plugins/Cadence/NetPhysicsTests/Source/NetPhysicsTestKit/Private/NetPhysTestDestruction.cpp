// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestDestruction.h"

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Engine/StaticMesh.h"
#include "GeometryCollection/Facades/CollectionAnchoringFacade.h"
#include "GeometryCollection/GeometryCollection.h"
#include "GeometryCollection/GeometryCollectionClusteringUtility.h"
#include "GeometryCollection/GeometryCollectionComponent.h"
#include "GeometryCollection/GeometryCollectionEngineConversion.h"
#include "GeometryCollection/GeometryCollectionObject.h"
#include "GeometryCollection/GeometryCollectionSimulationTypes.h"
#include "Materials/MaterialInterface.h"
#include "Math/UnrealMathUtility.h"
#include "Net/UnrealNetwork.h"
#include "NetPhysTestLog.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestDestruction)

ANetPhysTestCollection::ANetPhysTestCollection()
{
	PrimaryActorTick.bCanEverTick = false;
	bReplicates = true;
	bAlwaysRelevant = true;
	/** The collection corrects the place of its clusters on a client only while its actor replicates movement. */
	SetReplicatingMovement(true);
	SetNetUpdateFrequency(100.0f);

	/** The rest collection is set when the actor begins play and knows its shape; until then the root has no physics state. */
	Collection = CreateDefaultSubobject<UGeometryCollectionComponent>(TEXT("Collection"));
	RootComponent = Collection;
	Collection->SetEnableReplication(true);
	/** The pieces are one level below the root: by default a collection leaves that level to each client. */
	Collection->SetReplicationAbandonAfterLevel(1);
	Collection->bNotifyBreaks = true;
}

void ANetPhysTestCollection::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);
	DOREPLIFETIME(ANetPhysTestCollection, Setup);
}

void ANetPhysTestCollection::BeginPlay()
{
	Super::BeginPlay();
	SetPhysicsReplicationMode(Setup.Mode);

	Collection->OnChaosBreakEvent.AddUniqueDynamic(this, &ANetPhysTestCollection::HandleBreak);
	Collection->DamageThreshold = { Setup.DamageThreshold, Setup.DamageThreshold, Setup.DamageThreshold };
	Collection->BodyInstance.bEnableGravity = Setup.bEnableGravity;
	if (!Setup.bReplicates)
	{
		Collection->SetEnableReplication(false);
		Collection->SetIsReplicated(false);
	}
	if (const UGeometryCollection* RestCollection = FindOrBuildRestCollection(Setup.NumPieces, Setup.PieceSize, Setup.bAnchored))
	{
		/** Setting the rest collection builds the physics state from the values above; the asset's own defaults would overwrite them after it. */
		Collection->SetRestCollection(RestCollection, /*bApplyAssetDefaults*/ false);
	}
}

void ANetPhysTestCollection::HandleBreak(const FChaosBreakEvent& BreakEvent)
{
	++NumBreakEvents;
}

UGeometryCollection* ANetPhysTestCollection::FindOrBuildRestCollection(int32 NumPieces, float PieceSize, bool bAnchored)
{
#if WITH_EDITOR
	static TMap<FString, TWeakObjectPtr<UGeometryCollection>> RestCollections;
	const FString Key = FString::Printf(TEXT("%d_%d_%d"), NumPieces, FMath::RoundToInt32(PieceSize * 100.0f), bAnchored ? 1 : 0);
	if (UGeometryCollection* Known = RestCollections.FindRef(Key).Get())
	{
		return Known;
	}
	UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
	if (Cube == nullptr || NumPieces <= 0 || PieceSize <= 0.0f)
	{
		UE_LOGF(LogNetPhysicsTests, Error, "A test geometry collection of %d pieces of %f cm cannot be built: no cube mesh or no pieces", NumPieces, PieceSize);
		return nullptr;
	}
	TArray<UMaterialInterface*> Materials;
	for (const FStaticMaterial& Material : Cube->GetStaticMaterials())
	{
		Materials.Add(Material.MaterialInterface);
	}

	UGeometryCollection* RestCollection = NewObject<UGeometryCollection>(GetTransientPackage(), NAME_None, RF_Transient);
	/** Kept for the life of the process: the actors of later cases take the same object. */
	RestCollection->AddToRoot();
	/** The engine's cube is 100 cm across. */
	const double Scale = PieceSize / 100.0;
	int32 NumAppended = 0;
	for (int32 PieceIndex = 0; PieceIndex < NumPieces; ++PieceIndex)
	{
		const FTransform PieceTransform(FQuat::Identity, FVector((PieceIndex - 0.5 * (NumPieces - 1)) * PieceSize, 0.0, 0.0), FVector(Scale));
		NumAppended += FGeometryCollectionEngineConversion::AppendStaticMesh(Cube, Materials, PieceTransform, RestCollection, /*bReindexMaterials*/ false, /*bAddInternalMaterials*/ false, /*bSplitComponents*/ false, /*bSetInternalFromMaterialIndex*/ false) ? 1 : 0;
	}
	RestCollection->InitializeMaterials();

	FGeometryCollection* Geometry = RestCollection->GetGeometryCollection().Get();
	FGeometryCollectionClusteringUtility::ClusterAllBonesUnderNewRoot(Geometry);
	if (bAnchored)
	{
		Chaos::Facades::FCollectionAnchoringFacade Anchoring(*Geometry);
		Anchoring.AddAnchoredAttribute();
		Anchoring.SetAnchored(0, true);
	}
	/** A cube piece collides as the box it is; the asset's default asks for convex hulls, which a collection built in code has none of. */
	FGeometryCollectionSizeSpecificData& SizeData = RestCollection->GetDefaultSizeSpecificData();
	if (SizeData.CollisionShapes.Num() > 0)
	{
		SizeData.CollisionShapes[0].ImplicitType = EImplicitTypeEnum::Chaos_Implicit_Box;
	}
	RestCollection->InvalidateCollection();
	RestCollection->CreateSimulationData();

	const int32 NumTransforms = Geometry->NumElements(FGeometryCollection::TransformGroup);
	UE_LOGF(LogNetPhysicsTests, Display, "Built a test geometry collection: %d of %d pieces appended, %d transforms, root %d", NumAppended, NumPieces, NumTransforms, RestCollection->GetRootIndex());
	if (NumAppended != NumPieces || NumTransforms != NumPieces + 1 || RestCollection->GetRootIndex() == INDEX_NONE)
	{
		UE_LOGF(LogNetPhysicsTests, Error, "A test geometry collection of %d pieces came out with %d pieces appended, %d transforms and root %d", NumPieces, NumAppended, NumTransforms, RestCollection->GetRootIndex());
		return nullptr;
	}
	RestCollections.Add(Key, RestCollection);
	return RestCollection;
#else
	return nullptr;
#endif
}

void UNetPhysTestJointBreakCounter::HandleJointBroken(int32 ConstraintIndex)
{
	++NumBreaks;
}
