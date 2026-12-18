// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Assets/MeshPartValidator.h"
#include "Assets/MeshPartAssetUserData.h"
#include "Engine/StaticMesh.h"
#include "PhysicsEngine/BodySetup.h"
#include "StaticMeshEngineData.h"

#define LOCTEXT_NAMESPACE "VerseMeshPartValidator"

FMeshPartValidatorPhysics::FMeshPartValidatorPhysics(const UMeshPartAssetUserData* UserData)
{
	check(UserData);
	for (const FMeshPartAssetAssociation& Association : UserData->MeshPartAssetAssociations)
	{
		AddPart(Association);
	}

	if (const UStaticMesh* StaticMesh = Cast<UStaticMesh>(UserData->GetOuter()))
	{
		// For static meshes, there's only one body. Therefore body index is hardcoded at 0.
		const int32 BodyIndex = 0;
		FBodyData& BodyData = BodyDataMap.FindOrAdd(BodyIndex);

		// Look at the body setup to determine the "complex as simple" state for the body
		if (const UBodySetup* BodySetup = StaticMesh->GetPartial<FStaticMeshEngineData>().GetBodySetup())
		{
			BodyData.bComplexAsSimple = (BodySetup->CollisionTraceFlag == ECollisionTraceFlag::CTF_UseComplexAsSimple);
		}
	}
}

void FMeshPartValidatorPhysics::AddPart(const FMeshPartAssetAssociation& Part)
{
	FStoredPart& StoredPart = StoredParts.FindOrAdd(Part.Name);

	// An association whose body or shape is no longer on the mesh is stored with INDEX_NONE. It is kept (the user
	// releases it explicitly) but claims nothing, so two such stale associations never overlap.
	for (const FMeshPartAssetPhysicsBodyAssociation& BodyAssoc : Part.PhysicsBodyAssociations)
	{
		if (BodyAssoc.BodyIndex != INDEX_NONE)
		{
			StoredPart.BodyClaims.Add(BodyAssoc.BodyIndex);
		}
	}

	for (const FMeshPartAssetPhysicsShapeAssociation& ShapeAssoc : Part.PhysicsShapeAssociations)
	{
		if (ShapeAssoc.BodyIndex != INDEX_NONE && ShapeAssoc.ShapeIndex != INDEX_NONE)
		{
			StoredPart.ShapeClaims.FindOrAdd(ShapeAssoc.BodyIndex).Add(ShapeAssoc.ShapeIndex);
		}
	}
}

bool FMeshPartValidatorPhysics::DoPartsOverlapAssociations(const FName PartA, const FName PartB) const
{
	const FStoredPart* A = StoredParts.Find(PartA);
	const FStoredPart* B = StoredParts.Find(PartB);
	if (!A || !B)
	{
		return false;
	}
	return DoStoredPartsOverlapAssociations(*A, *B);
}

bool FMeshPartValidatorPhysics::DoStoredPartsOverlapAssociations(const FStoredPart& A, const FStoredPart& B)
{
	// Body-claim overlap: any shared body index in the explicit body claims
	for (const FBodyIndex BodyIndex : A.BodyClaims)
	{
		if (B.BodyClaims.Contains(BodyIndex))
		{
			return true;
		}
	}

	// Shape-claim overlap: for each body that both parts have shapes on, check if
	// either part has a whole-body shape claim (empty TSet) or they share a specific shape
	for (const TPair<FBodyIndex, TSet<FShapeIndex>>& APair : A.ShapeClaims)
	{
		const FBodyIndex BodyIndex = APair.Key;
		const TSet<FShapeIndex>* BShapes = B.ShapeClaims.Find(BodyIndex);
		if (!BShapes)
		{
			continue;
		}

		for (const FShapeIndex ShapeIndex : APair.Value)
		{
			if (BShapes->Contains(ShapeIndex))
			{
				return true;
			}
		}
	}

	// BodyClaims and ShapeClaims are intentionally not cross-checked. 
	// This is valid: 
	// mesh_part Dynamics = Body0, has_dynamics
	// mesh_part Left = Body0's Shape0, has_collision
	// mesh_part Right = Body0's Shape1, has_collision
	return false;
}

bool FMeshPartValidatorPhysics::IsValid(FName PartName, const TSet<FName>& InterfaceNames, FText* ErrorMessage) const
{
	const FStoredPart* StoredPart = StoredParts.Find(PartName);

	// Something's wrong if we don't have a stored part
	if (StoredPart == nullptr)
	{
		if (ErrorMessage)
		{
			*ErrorMessage = FText::FromString(TEXT("Unknown internal validator error"));
		}
		return false;
	}

	// Objects which are marked complex as simple cannot simulate, and therefore
	// probably shouldn't have the has_dynamics interface. At the moment, it will
	// throw an ensure, but in the future maybe we will support sim on complex objects.
	if (InterfaceNames.Contains("has_dynamics"))
	{
		for (FBodyIndex BodyIndex : StoredPart->BodyClaims)
		{
			const FBodyData* BodyData = BodyDataMap.Find(BodyIndex);

			// BodyDataMap is only populated for static-mesh outers (the only case where we can read a
			// BodySetup's complex-as-simple flag). For any other outer there is no complex-as-simple data
			// to check against, so an absent entry simply means there is nothing to reject for this body.
			if (BodyData == nullptr)
			{
				continue;
			}

			// If we have complex as simple for this body, but we also have has_dynamics,
			// fail validation
			if (BodyData->bComplexAsSimple)
			{
				if (ErrorMessage)
				{
					*ErrorMessage = LOCTEXT("ComplexAsSimpleError", "Cannot add has_dynamics to a part associated with a body which has ComplexAsSimple collision");
				}
				return false;
			}
		}
	}

	return true;
}

bool FMeshPartValidatorPhysics::SpeculativeAddBodyToAll(const FBodyIndex BodyIndex, const FName BodyName,
	TConstArrayView<FName> PartNames, TFunctionRef<bool(FName, FName)> InterfacesOverlap, FText* ErrorMessage) const
{
	TMap<FName, FStoredPart> TempParts = StoredParts;
	for (const FName& PartName : PartNames)
	{
		TempParts.FindOrAdd(PartName).BodyClaims.Add(BodyIndex);
	}

	for (const FName& PartName : PartNames)
	{
		const FStoredPart& ModifiedPart = TempParts[PartName];
		for (const TPair<FName, FStoredPart>& OtherPair : TempParts)
		{
			if (OtherPair.Key == PartName)
			{
				continue;
			}

			if (DoStoredPartsOverlapAssociations(ModifiedPart, OtherPair.Value) && InterfacesOverlap(PartName, OtherPair.Key))
			{
				if (ErrorMessage)
				{
					*ErrorMessage = FText::Format(
						LOCTEXT("BodyConflict", "Body \"{BodyName}\" is already associated with mesh part \"{ConflictingPart}\""),
						FFormatNamedArguments{
							{ TEXT("BodyName"), FText::FromName(BodyName) },
							{ TEXT("ConflictingPart"), FText::FromName(OtherPair.Key) }
						}
					);
				}
				return false;
			}
		}
	}

	if (ErrorMessage)
	{
		*ErrorMessage = FText::GetEmpty();
	}
	return true;
}

bool FMeshPartValidatorPhysics::SpeculativeAddShapeToAll(const FBodyIndex BodyIndex, const FName BodyName,
	const FShapeIndex ShapeIndex, const FName ShapeName, TConstArrayView<FName> PartNames,
	TFunctionRef<bool(FName, FName)> InterfacesOverlap, FText* ErrorMessage) const
{
	TMap<FName, FStoredPart> TempParts = StoredParts;
	for (const FName& PartName : PartNames)
	{
		TempParts.FindOrAdd(PartName).ShapeClaims.FindOrAdd(BodyIndex).Add(ShapeIndex);
	}

	for (const FName& PartName : PartNames)
	{
		const FStoredPart& ModifiedPart = TempParts[PartName];
		for (const TPair<FName, FStoredPart>& OtherPair : TempParts)
		{
			if (OtherPair.Key == PartName)
			{
				continue;
			}

			if (DoStoredPartsOverlapAssociations(ModifiedPart, OtherPair.Value) && InterfacesOverlap(PartName, OtherPair.Key))
			{
				if (ErrorMessage)
				{
					*ErrorMessage = FText::Format(
						LOCTEXT("ShapeConflict", "Shape \"{ShapeName}\" is already associated with mesh part \"{ConflictingPart}\""),
						FFormatNamedArguments{
							{ TEXT("ShapeName"), FText::FromName(ShapeName) },
							{ TEXT("ConflictingPart"), FText::FromName(OtherPair.Key) }
						}
					);
				}
				return false;
			}
		}
	}

	if (ErrorMessage)
	{
		*ErrorMessage = FText::GetEmpty();
	}
	return true;
}

FMeshPartValidatorOrigin::FMeshPartValidatorOrigin(const UMeshPartAssetUserData* UserData)
{
	check(UserData);
	for (const FMeshPartAssetAssociation& Association : UserData->MeshPartAssetAssociations)
	{
		AddPart(Association);
	}
}

void FMeshPartValidatorOrigin::AddPart(const FMeshPartAssetAssociation& Part)
{
	OriginSockets.Add(Part.Name, Part.OriginSocket);
}

bool FMeshPartValidatorOrigin::DoPartsOverlapAssociations(const FName PartA, const FName PartB) const
{
	const FName* SocketA = OriginSockets.Find(PartA);
	const FName* SocketB = OriginSockets.Find(PartB);
	return SocketA && SocketB && !SocketA->IsNone() && *SocketA == *SocketB;
}

bool FMeshPartValidatorOrigin::IsValid(FName PartName, const TSet<FName>& InterfaceNames, FText* ErrorMessage) const
{
	// OriginSocket is a single field, so one origin socket per mesh part is structural.
	return true;
}

FMeshPartValidatorMaterial::FMeshPartValidatorMaterial(const UMeshPartAssetUserData* UserData)
{
	check(UserData);
	for (const FMeshPartAssetAssociation& Association : UserData->MeshPartAssetAssociations)
	{
		AddPart(Association);
	}
}

void FMeshPartValidatorMaterial::AddPart(const FMeshPartAssetAssociation& Part)
{
	TSet<FName>& MaterialSlots = StoredParts.FindOrAdd(Part.Name);
	for (const FMeshPartAssetMaterialAssociation& MaterialAssociation : Part.MaterialAssociations)
	{
		MaterialSlots.Add(MaterialAssociation.MaterialSlotName);
	}
}

bool FMeshPartValidatorMaterial::DoPartsOverlapAssociations(const FName PartA, const FName PartB) const
{
	FName SharedMaterialSlot;
	return FindSharedMaterialSlot(PartA, PartB, SharedMaterialSlot);
}

bool FMeshPartValidatorMaterial::FindSharedMaterialSlot(const FName PartA, const FName PartB, FName& OutMaterialSlot) const
{
	const TSet<FName>* MaterialSlotsA = StoredParts.Find(PartA);
	const TSet<FName>* MaterialSlotsB = StoredParts.Find(PartB);
	if (!MaterialSlotsA || !MaterialSlotsB)
	{
		return false;
	}

	for (const FName& MaterialSlot : *MaterialSlotsA)
	{
		if (MaterialSlotsB->Contains(MaterialSlot))
		{
			OutMaterialSlot = MaterialSlot;
			return true;
		}
	}
	return false;
}

bool FMeshPartValidatorMaterial::IsValid(const FName /*PartName*/, const TSet<FName>& /*InterfaceNames*/, FText* /*ErrorMessage*/) const
{
	// Material validation is performed through pair overlap; a part may claim multiple slots.
	return true;
}

FMeshPartValidatorCumulative::FMeshPartValidatorCumulative(const UMeshPartAssetUserData* UserData)
	: ValidatorPhysics(UserData)
	, ValidatorOrigin(UserData)
	, ValidatorMaterial(UserData)
{
	check(UserData);

	Validators.Add(&ValidatorPhysics);
	Validators.Add(&ValidatorMaterial);
	Validators.Add(&ValidatorOrigin);

	for (const FMeshPartAssetAssociation& Association : UserData->MeshPartAssetAssociations)
	{
		TSet<FName>& Interfaces = PartInterfaces.FindOrAdd(Association.Name);
		for (const FName& Interface : Association.InterfaceNames)
		{
			Interfaces.Add(Interface);
		}
	}
}

const FMeshPartValidatorPhysics& FMeshPartValidatorCumulative::GetValidatorPhysics() const
{
	return ValidatorPhysics;
}

bool FMeshPartValidatorCumulative::IsValid(FText* ErrorMessage) const
{
	TArray<FName> PartNames;
	PartInterfaces.GetKeys(PartNames);

	for (int32 PartAIndex = 0; PartAIndex < PartNames.Num(); ++PartAIndex)
	{
		const FName& PartA = PartNames[PartAIndex];
		for (int32 PartBIndex = PartAIndex + 1; PartBIndex < PartNames.Num(); ++PartBIndex)
		{
			const FName& PartB = PartNames[PartBIndex];

			if (!DoPartsOverlapInterfaces(PartA, PartB))
			{
				continue;
			}

			for (const IMeshPartValidator* Validator : Validators)
			{
				if (Validator->DoPartsOverlapAssociations(PartA, PartB))
				{
					if (ErrorMessage)
					{
						if (Validator == &ValidatorMaterial)
						{
							FName SharedMaterialSlot;
							if (ValidatorMaterial.FindSharedMaterialSlot(PartA, PartB, SharedMaterialSlot))
							{
								*ErrorMessage = FText::Format(LOCTEXT("SharedMaterialSlotError", "Material slot \"{MaterialSlot}\" is assigned to mesh parts \"{PartAName}\" and \"{PartBName}\""),
									FFormatNamedArguments{
										{ TEXT("MaterialSlot"), FText::FromName(SharedMaterialSlot) },
										{ TEXT("PartAName"), FText::FromName(PartA) },
										{ TEXT("PartBName"), FText::FromName(PartB) }
									});
								return false;
							}
						}

						*ErrorMessage = FText::Format(LOCTEXT("MeshPartOverlappingInterfaceError", "Mesh parts \"{PartAName}\" and \"{PartBName}\" have overlapping interfaces and overlapping associations"),
							FFormatNamedArguments{
								{ TEXT("PartAName"), FText::FromName(PartA) },
								{ TEXT("PartBName"), FText::FromName(PartB) }
							});
					}
					return false;
				}
			}
		}

		for (const IMeshPartValidator* Validator : Validators)
		{
			if (!Validator->IsValid(PartA, *PartInterfaces.Find(PartA), ErrorMessage))
			{
				return false;
			}
		}
	}

	if (ErrorMessage)
	{
		*ErrorMessage = FText::GetEmpty();
	}
	return true;
}

bool FMeshPartValidatorCumulative::DoPartsOverlapInterfaces(const FName PartA, const FName PartB) const
{
	const TSet<FName>* InterfacesA = PartInterfaces.Find(PartA);
	const TSet<FName>* InterfacesB = PartInterfaces.Find(PartB);
	if (!InterfacesA || !InterfacesB)
	{
		return false;
	}
	return !InterfacesA->Intersect(*InterfacesB).IsEmpty();
}

bool FMeshPartValidatorCumulative::SpeculativeAddInterface(
	const FName Interface, TConstArrayView<FName> PartNames, FText* ErrorMessage) const
{
	// Collect all parts that will have this interface after the operation:
	// existing parts that already have it, plus the incoming PartNames
	TArray<FName> PartsWithInterface;
	for (const TPair<FName, TSet<FName>>& Pair : PartInterfaces)
	{
		if (Pair.Value.Contains(Interface))
		{
			PartsWithInterface.Add(Pair.Key);
		}
	}
	for (const FName& PartName : PartNames)
	{
		PartsWithInterface.AddUnique(PartName);
	}

	// Check every pair of parts that will share this interface for association overlap
	for (int32 PartAIndex = 0; PartAIndex < PartsWithInterface.Num(); ++PartAIndex)
	{
		for (int32 PartBIndex = PartAIndex + 1; PartBIndex < PartsWithInterface.Num(); ++PartBIndex)
		{
			const FName& PartA = PartsWithInterface[PartAIndex];
			const FName& PartB = PartsWithInterface[PartBIndex];

			for (const IMeshPartValidator* Validator : Validators)
			{
				if (Validator->DoPartsOverlapAssociations(PartA, PartB))
				{
					if (ErrorMessage)
					{
						// The part that already has the interface, not the one it is being added to.
						// TODO: which part to name when both parts of the pair are being added.
						const FName ConflictingPart = PartNames.Contains(PartB) && !PartNames.Contains(PartA) ? PartA : PartB;
						*ErrorMessage = FText::Format(
							LOCTEXT("InterfaceConflict", "Interface \"{Interface}\" is already associated with mesh part \"{ConflictingPart}\""),
							FFormatNamedArguments{
								{ TEXT("Interface"), FText::FromName(Interface) },
								{ TEXT("ConflictingPart"), FText::FromName(ConflictingPart) }
							}
						);
					}
					return false;
				}
			}
		}
	}

	// Per-part validity (e.g. has_dynamics on a complex-as-simple body) is independent of pair overlap, so
	// mirror the check the final IsValid() performs. Adding Interface only changes the interface set of the
	// incoming PartNames, so check each of those against the set it would have after the operation.
	for (const FName& PartName : PartNames)
	{
		TSet<FName> PostInterfaces;
		if (const TSet<FName>* Existing = PartInterfaces.Find(PartName))
		{
			PostInterfaces = *Existing;
		}
		PostInterfaces.Add(Interface);

		for (const IMeshPartValidator* Validator : Validators)
		{
			if (!Validator->IsValid(PartName, PostInterfaces, ErrorMessage))
			{
				return false;
			}
		}
	}

	if (ErrorMessage)
	{
		*ErrorMessage = FText::GetEmpty();
	}
	return true;
}

#undef LOCTEXT_NAMESPACE
