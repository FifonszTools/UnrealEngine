// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "MeshConformer.h"

#include "Templates/PimplPtr.h"

#include "SnapConformer.generated.h"

class IConsoleVariable;

namespace UE::CharacterMeshConformer::Private
{
	class FSnapRigidBinding;
}

/** Data USnapConformer keeps only for DrawDebug. It exists only while a debug view is enabled. */
struct FSnapConformerDebugData
{
	/** Reference mesh vertex positions captured at bind time. */
	TArray<FVector3f> ReferenceVertices;

	/** Bounds and cell size of the spatial hash grid built during Bind. */
	FBox GridBounds = FBox(ForceInit);
	float GridCellSize = 0.0f;

	/** Target vertex positions read by the last Update, keyed by reference mesh description index. */
	TMap<int32, FVector3f> TargetVertices;

	/** Conformed vertex positions computed by the last Update. */
	TArray<FVector3f> ConformedVertices;

	/** Each root frame on the target at the last Update (one per card or strip root): origin, tangent, bitangent and normal, four entries per frame. */
	TArray<FVector3f> CardFrames;

	/** Releases only what Update() captured. */
	void ResetUpdateData();
};

/**
 * Conforms a skeletal mesh to a face mesh by snapping overlapping vertices.
 *
 * Vertices that coincide with the reference face archetype (e.g. eyelash roots) are snapped directly to the target face
 * position. Every other vertex moves rigidly with the frame of its root on the face, from the reference to the target, as
 * MetaHuman moves groom cards with the face (HairCardsDeformation.usf), so lash tips follow a sculpted lid:
 * - a card (connected island whose roots sit close together) turns as one rigid body with the frame of its root;
 * - a strip (connected island whose roots spread along the lid, as the Fort lashes) has a frame per root, and each lash
 *   turns with the roots at its foot (SnapConformerRigid.h).
 */
UCLASS()
class USnapConformer : public UMeshConformer
{
	GENERATED_BODY()

public:
	// ~Begin UMeshConformer interface
	virtual bool Bind(USkeletalMesh* InConformerMesh, USkeletalMesh* InReferenceMesh) override;
	virtual bool IsBound() const override;
	virtual void Update(USkeletalMesh* InTargetMesh, bool bInRebuildRenderData) override;
	virtual void DrawDebug(class FPrimitiveDrawInterface* PDI, const FTransform& InLocalToWorld) const override;
	// ~End UMeshConformer interface

	// ~Begin UObject interface
	virtual void BeginDestroy() override;
	// ~End UObject interface

	/** Number of spatial hash divisions along the longest axis of the reference mesh bounding box. */
	UPROPERTY(EditAnywhere, Category = "Conformer", meta = (ClampMin = 1))
	int32 SpatialHashDivisions = 10;

private:
	// Evaluates the mapping against InTargetMesh. With bInDebugRefreshOnly the result is only captured for DrawDebug and the conformer mesh is left untouched.
	void UpdateInternal(USkeletalMesh* InTargetMesh, bool bInRebuildRenderData, bool bInDebugRefreshOnly);

	// Captures the debug data when a debug view is turned on after Bind or Update, and releases it when all views are off
	void OnDebugDrawCVarChanged(IConsoleVariable* InCVar);

	// Fills in whatever debug data is missing, re-reading the meshes captured by Bind and Update
	void CaptureMissingDebugData();

	// Mapping from conformer mesh description index -> reference mesh description index for overlapping vertices
	TMap<int32, int32> VertexMapping;

	// Original undeformed vertex positions in mesh description order, captured at bind time
	TArray<FVector3f> OriginalVertices;

	// Islands, their root frames on the reference and the motion of the unmapped vertices (SnapConformerRigid.h)
	TPimplPtr<UE::CharacterMeshConformer::Private::FSnapRigidBinding> RigidBinding;

	// Only allocated while a debug view is enabled
	TUniquePtr<FSnapConformerDebugData> DebugData;

	// Reference mesh from Bind(), used to capture debug data when a view is enabled after binding
	TWeakObjectPtr<USkeletalMesh> ReferenceMesh;

	// Target mesh from the last Update(), used to capture debug data when a view is enabled after updating
	TWeakObjectPtr<USkeletalMesh> LastTargetMesh;

	// Valid while OnDebugDrawCVarChanged is subscribed to the debug draw cvars
	FDelegateHandle DebugDrawCVarChangedHandle;
	FDelegateHandle DebugDrawGridCVarChangedHandle;

	// The mesh being conformed (kept so Update can write back to it)
	UPROPERTY(Transient)
	TObjectPtr<USkeletalMesh> ConformerMesh;
};
