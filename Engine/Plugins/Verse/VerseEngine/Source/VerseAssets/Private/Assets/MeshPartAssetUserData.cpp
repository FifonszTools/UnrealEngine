// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Assets/MeshPartAssetUserData.h"
#include "Assets/MeshPartValidator.h"
#include "Engine/StaticMesh.h"
#include "PhysicsEngine/BodySetup.h"
#include "StaticMeshEngineData.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/UE5ReleaseStreamObjectVersion.h"

#define LOCTEXT_NAMESPACE "MeshPartAssetUserData"

bool UMeshPartAssetUserData::IsValid(FText* ErrorMessage) const
{
	FMeshPartValidatorCumulative Validator(this);
	return Validator.IsValid(ErrorMessage);
}

void UMeshPartAssetUserData::Serialize(FArchive& Ar)
{
	Ar.UsingCustomVersion(FUE5ReleaseStreamObjectVersion::GUID);

	Super::Serialize(Ar);

	if (Ar.IsLoading())
	{
		// Migrate legacy Interfaces (FString) to InterfaceNames (FName)
		if (Ar.CustomVer(FUE5ReleaseStreamObjectVersion::GUID) < FUE5ReleaseStreamObjectVersion::MeshPartAssetUserDataBodyShapeSeparateAndInterfaceFNameAndUniqueShapeNames)
		{
			for (FMeshPartAssetAssociation& Association : MeshPartAssetAssociations)
			{
				PRAGMA_DISABLE_DEPRECATION_WARNINGS
				if (!Association.Interfaces.IsEmpty() && Association.InterfaceNames.IsEmpty())
				{
					Association.InterfaceNames.Reserve(Association.Interfaces.Num());
					Algo::Transform(Association.Interfaces, Association.InterfaceNames,
						[](const FString& InterfaceStr)
						{
							return FName(InterfaceStr);
						}
					);
					Association.Interfaces.Empty();
				}
				PRAGMA_ENABLE_DEPRECATION_WARNINGS
			}
		}
	}
}

static FName GetUniqueShapeNameForMigration(const UBodySetup* BodySetup)
{
	constexpr const char* BaseName = "Shape";
	FName Name(BaseName);
	int32 Number = 0;

	while (UMeshPartAssetUserData::FindShapeIndexByName(BodySetup->AggGeom, Name) != INDEX_NONE)
	{
		++Number;
		Name.SetNumber(Number);
	}

	return Name;
}

void UMeshPartAssetUserData::PostLoad()
{
	Super::PostLoad();

	if (GetLinkerCustomVersion(FUE5ReleaseStreamObjectVersion::GUID) < FUE5ReleaseStreamObjectVersion::MeshPartAssetUserDataBodyShapeSeparateAndInterfaceFNameAndUniqueShapeNames)
	{
		// It's possible internal teams are using the old FMeshPartAssetAssociation BodyAssociations
		// 
		// Issues with the old way: 
		// 1) We only serialized body/shape indices (not names), which is less stable. 
		// I'd rather serialize both just in case until Chaos++ gives us a more stable way to do this. 
		// 2) Serialized body/shape indices together, meaning I can't represent "a mesh_part that's only associated with the body". 
		// Now we have PhysicsBodyAssociations and PhysicsShapeAssociations instead of just BodyAssociations

		bool bIsOldBodyAssociationsAsset = false;
		for (FMeshPartAssetAssociation& MeshPart : MeshPartAssetAssociations)
		{
			PRAGMA_DISABLE_DEPRECATION_WARNINGS
			if (!MeshPart.BodyAssociations.IsEmpty())
			PRAGMA_ENABLE_DEPRECATION_WARNINGS
			{
				bIsOldBodyAssociationsAsset = true;
				break;
			}
			// If there are no old body/shape associations, we don't even need to rename shapes in AggGeom. 
			// There's no physics associated with the mesh_part, so we can stop. 
		}
		if (bIsOldBodyAssociationsAsset)
		{
			const UStaticMesh* StaticMesh = Cast<UStaticMesh>(GetOuter());
			if (!StaticMesh)
			{
				return;
			}

			UBodySetup* BodySetup = StaticMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup();
			if (!BodySetup)
			{
				return;
			}

			// Auto-name any default-name NAME_None shapes in AggGeom (new shapes added via the physics panel default to NAME_None)
			// No need to do this with bodies; At the point in development where internal devs could've started populating BodyAssociations, we only supported static meshes. 
			// Static meshes = 1 body = the body's name is unique. 
			for (int32 ShapeIndex = 0; ShapeIndex < BodySetup->AggGeom.GetElementCount(); ++ShapeIndex)
			{
				if (FKShapeElem* Elem = BodySetup->AggGeom.GetElement(ShapeIndex))
				{
					if (Elem->GetName().IsNone())
					{
						Elem->SetName(GetUniqueShapeNameForMigration(BodySetup));
					}
				}
			}

			// Migrate legacy BodyAssociations to PhysicsBodyAssociations + PhysicsShapeAssociations
			const FName BodySetupName = FName(BodySetup->GetName());
			for (FMeshPartAssetAssociation& MeshPart : MeshPartAssetAssociations)
			{
				PRAGMA_DISABLE_DEPRECATION_WARNINGS
				if (MeshPart.BodyAssociations.IsEmpty())
				PRAGMA_ENABLE_DEPRECATION_WARNINGS
				{
					continue; // mesh_part with no associations
				}

				PRAGMA_DISABLE_DEPRECATION_WARNINGS
				for (const FMeshPartAssetBodyAssociation& OldBodyAssoc : MeshPart.BodyAssociations)
				PRAGMA_ENABLE_DEPRECATION_WARNINGS
				{
					FMeshPartAssetPhysicsBodyAssociation BodyAssoc;
					BodyAssoc.BodyIndex = OldBodyAssoc.BodyIndex;
					BodyAssoc.BodyName = BodySetupName;
					MeshPart.PhysicsBodyAssociations.Add(BodyAssoc);

					for (int32 ShapeIdx = 0; ShapeIdx < OldBodyAssoc.ShapeIndices.Num(); ++ShapeIdx)
					{
						const int32 ShapeIndex = OldBodyAssoc.ShapeIndices[ShapeIdx];
						bool bDroppedShape = true;

						// Get real shape name from AggGeom (they're now unique)
						if (ShapeIndex != INDEX_NONE && BodySetup->AggGeom.GetElementCount() > ShapeIndex)
						{
							if (const FKShapeElem* Elem = BodySetup->AggGeom.GetElement(ShapeIndex))
							{
								FMeshPartAssetPhysicsShapeAssociation ShapeAssoc;
								ShapeAssoc.BodyIndex = OldBodyAssoc.BodyIndex;
								ShapeAssoc.BodyName = BodySetupName;
								ShapeAssoc.ShapeIndex = ShapeIndex;
								ShapeAssoc.ShapeName = Elem->GetName();
								MeshPart.PhysicsShapeAssociations.Add(ShapeAssoc);
								bDroppedShape = false;
							}
						}

						// Intentionally no fallback if we can't find the element; The association is bad, we drop it
						// The entry would've been stale in the old system too, and there's not enough information to recover from that
						// Case in point of exactly why the new system serializes both name + indices 
						if (bDroppedShape)
						{
							UE_LOGF(LogTemp, Warning, "Auto-migrating legacy BodyAssociations dropped ShapeIndex %d", ShapeIndex);
						}
					}
				}

				PRAGMA_DISABLE_DEPRECATION_WARNINGS
				MeshPart.BodyAssociations.Empty();
				PRAGMA_ENABLE_DEPRECATION_WARNINGS
			}

			// Intentionally no asset dirtying
		}
	}
}

#if WITH_EDITOR
void UMeshPartAssetUserData::PreSave(FObjectPreSaveContext SaveContext)
{
	Super::PreSave(SaveContext);

	// Skeletal meshes (and any other outer) keep their indices: only a static mesh has a single body setup to resolve against.
	const UStaticMesh* StaticMesh = Cast<UStaticMesh>(GetOuter());
	const UBodySetup* BodySetup = StaticMesh ? StaticMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup() : nullptr;
	if (!BodySetup)
	{
		return;
	}

	// Saving is not an edit: no transaction, no Modify().
	ResolvePhysicsAssociationIndices(MakeArrayView(&BodySetup, 1), /*bModify*/ false);
}
#endif

int32 UMeshPartAssetUserData::FindShapeIndexByName(const FKAggregateGeom& AggGeom, const FName ShapeName, const int32 PreferredIndex)
{
	// Walk GetElement's own order rather than GetElementIndexByName, whose running offset skips the skinned level sets.
	int32 FirstMatch = INDEX_NONE;
	const int32 ElementCount = AggGeom.GetElementCount();
	for (int32 ElementIndex = 0; ElementIndex < ElementCount; ++ElementIndex)
	{
		const FKShapeElem* Elem = AggGeom.GetElement(ElementIndex);
		if (!Elem || Elem->GetName() != ShapeName)
		{
			continue;
		}
		if (ElementIndex == PreferredIndex)
		{
			return ElementIndex;
		}
		if (FirstMatch == INDEX_NONE)
		{
			FirstMatch = ElementIndex;
		}
	}
	return FirstMatch;
}

bool UMeshPartAssetUserData::ResolvePhysicsAssociationIndices(TConstArrayView<const UBodySetup*> BodySetups, const bool bModify)
{
	const auto FindBodyIndex = [BodySetups](const FName BodyName) -> int32
		{
			return BodySetups.IndexOfByPredicate([BodyName](const UBodySetup* BodySetup) { return BodySetup && FName(BodySetup->GetName()) == BodyName; });
		};

	bool bChanged = false;
	const auto SetIndex = [this, bModify, &bChanged](int32& StoredIndex, const int32 ResolvedIndex)
		{
			if (StoredIndex == ResolvedIndex)
			{
				return;
			}
			if (bModify && !bChanged)
			{
				Modify();
			}
			bChanged = true;
			StoredIndex = ResolvedIndex;
		};

	// Only the indices change: the names are the associations' identity (operator==, GetTypeHash). Entries are never dropped.
	for (FMeshPartAssetAssociation& MeshPart : MeshPartAssetAssociations)
	{
		for (FMeshPartAssetPhysicsBodyAssociation& BodyAssoc : MeshPart.PhysicsBodyAssociations)
		{
			SetIndex(BodyAssoc.BodyIndex, FindBodyIndex(BodyAssoc.BodyName));
		}
		for (FMeshPartAssetPhysicsShapeAssociation& ShapeAssoc : MeshPart.PhysicsShapeAssociations)
		{
			const int32 BodyIndex = FindBodyIndex(ShapeAssoc.BodyName);
			SetIndex(ShapeAssoc.BodyIndex, BodyIndex);
			SetIndex(ShapeAssoc.ShapeIndex, BodyIndex != INDEX_NONE ? FindShapeIndexByName(BodySetups[BodyIndex]->AggGeom, ShapeAssoc.ShapeName, ShapeAssoc.ShapeIndex) : INDEX_NONE);
		}
	}
	return bChanged;
}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
FMeshPartAssetAssociation::FMeshPartAssetAssociation() = default;
FMeshPartAssetAssociation::~FMeshPartAssetAssociation() = default;
FMeshPartAssetAssociation::FMeshPartAssetAssociation(const FMeshPartAssetAssociation&) = default;
FMeshPartAssetAssociation::FMeshPartAssetAssociation(FMeshPartAssetAssociation&&) = default;
FMeshPartAssetAssociation& FMeshPartAssetAssociation::operator=(const FMeshPartAssetAssociation&) = default;
FMeshPartAssetAssociation& FMeshPartAssetAssociation::operator=(FMeshPartAssetAssociation&&) = default;
PRAGMA_ENABLE_DEPRECATION_WARNINGS

#undef LOCTEXT_NAMESPACE
