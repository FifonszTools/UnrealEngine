// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshExtension.h"
#include "Interfaces/Interface_CollisionDataProvider.h"

#include "StaticMeshEngineData.generated.h"

class UBodySetup;
class UNavCollisionBase;
class UStaticMeshDescription;
struct FStaticMeshSection;

/**
 * The Engine part of a static mesh: its collision and navigation data, its lighting settings, and the collision data it gives physics as
 * its IInterface_CollisionDataProvider (Cast<IInterface_CollisionDataProvider>(Mesh) returns this partial).
 *
 * It is also the mesh's IStaticMeshExtension: UStaticMesh tells it where the mesh is built from mesh descriptions and where its render
 * data is replaced, and it does the collision and navigation work there. Its data in the mesh's stream goes through SerializeExtension,
 * at the points UStaticMesh calls it. After a load and an edit it works in its own PostLoad and PostEditChangeProperty.
 *
 * The members are read and written through UStaticMesh's accessors, which wait for the async build to release them. Moving them here
 * changed UStaticMesh's property order: [CookedPropertyOrder] in FortniteGame's DefaultEngine.ini keeps the unversioned order of
 * LightMapResolution, LightMapCoordinateIndex and BodySetup, and of the editor-only bCustomizedCollision in saves that keep editor data.
 * The unversioned header counts transient properties too, so BodySetup needs a line although it isn't written. NavCollision was the
 * class's last property and is still last.
 *
 * Its Serialize writes nothing, so its place in the stream doesn't depend on its name: UStaticMesh::Serialize calls SerializeExtension
 * where the collision and navigation data are, and Editor.Meshes.StaticMesh.EngineDataSerialize pins their bytes.
 */
UPARTIAL(UStaticMesh)
struct FStaticMeshEngineData : public IInterface_CollisionDataProvider, public IStaticMeshExtension
{
	GENERATED_BODY()

	// The interfaces' generated destructors are protected and not virtual. Partials are destroyed through their own type
	// (FPartialClass::Destructor), so this only keeps the destructor consistent with the virtual functions (C4265).
	virtual ~FStaticMeshEngineData() = default;

	/**
	 * Writes nothing. A load drops the collision data kept for a cooked cooker: it describes the render data the mesh had, and cooked
	 * render data that comes with its own sets it again after this (the partials serialize before the render data).
	 */
	void Serialize(FArchive& Ar);

	/** After the owner's post load: creates what CreateCollisionObjects creates, for builds without the editor build's post load. */
	void PostLoad();

#if WITH_EDITOR
	/** After an edit of the materials: rebuilds the physics meshes of the body setup, after the editor build's rebuild of the mesh. */
	void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent);
#endif

	/**
	 * Creates the body setup of a mesh that has none, and the navigation collision of a mesh with navigation data, on the game thread.
	 * The editor build calls it at the start of the post load, before the post load can go async.
	 */
	void CreateCollisionObjects();

	/**
	 * Adds the collision tags (CollisionPrims, DefaultCollision, CollisionComplexity and, with editor-only data, PhysicsSize), the
	 * distance field size and the estimated compressed sizes, which are 0 outside the editor. UStaticMesh::GetAssetRegistryTags
	 * forwards here only when the mesh isn't compiling.
	 */
	void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const;

	// A function of UStaticMesh for Blueprint and Python, in games too. Calls UStaticMesh::GetStaticMeshDescription, which reads the source
	// models, so its body lives with them in Engine.

	/** Return a new StaticMeshDescription referencing the MeshDescription of the given LOD */
	UFUNCTION(BlueprintCallable, Category="StaticMesh")
	UStaticMeshDescription* GetStaticMeshDescription(int32 LODIndex);

	//~ Begin Interface_CollisionDataProvider Interface
	virtual bool GetPhysicsTriMeshData(struct FTriMeshCollisionData* CollisionData, bool InUseAllTriData) override;
	virtual bool ContainsPhysicsTriMeshData(bool InUseAllTriData) const override;
	virtual bool PollAsyncPhysicsTriMeshData(bool InUseAllTriData) const override;
	virtual bool GetTriMeshSizeEstimates(struct FTriMeshCollisionDataEstimates& OutTriMeshEstimates, bool bInUseAllTriData) const override;
	virtual bool WantsNegXTriMesh() override
	{
		return true;
	}
	virtual void GetMeshId(FString& OutMeshId) override;
	//~ End Interface_CollisionDataProvider Interface

	//~ Begin IStaticMeshExtension Interface
	/**
	 * Asset: the body setup and navigation collision references, which fix up the collision profile of old data, and when counting
	 * memory the two objects. CookedPlatformData: the collision data kept for a cooked cooker (CollisionDataForCookedCooker).
	 */
	virtual void SerializeExtension(FArchive& Ar, EStaticMeshSerializePoint Point) override;
	/**
	 * After a fast build, gives the mesh a fresh body setup, with a box around the render bounds when Params asks for simple collision
	 * (UStaticMesh::Build does its own). Then recreates the physics state of the components that use the mesh, when it had render
	 * resources before the build.
	 */
	virtual void OnBuiltFromMeshDescriptions(const FStaticMeshBuildMeshDescriptionsParams& Params, bool bHadRenderResources) override;
#if WITH_EDITORONLY_DATA
	/** Drops the collision data kept for a cooked cooker, which describes the old render data. */
	virtual void OnRenderDataReplaced() override;
#endif
	//~ End IStaticMeshExtension Interface

#if WITH_EDITORONLY_DATA
	/** Keeps the collision data a cooked cooker loads with the cooked render data, which physics gets instead of building it from the LODs. */
	void SetCollisionDataForCookedCooker(TUniquePtr<FTriMeshCollisionData> InCollisionData)
	{
		CollisionDataForCookedCooker = MoveTemp(InCollisionData);
	}
#endif

private:
	friend class UStaticMesh;

	bool GetPhysicsTriMeshDataCheckComplex(struct FTriMeshCollisionData* CollisionData, bool bInUseAllTriData, bool bInCheckComplexCollisionMesh);
	bool PollAsyncPhysicsTriMeshDataCheckComplex(bool InUseAllTriData, bool bInCheckComplexCollisionMesh) const;
	bool ContainsPhysicsTriMeshDataCheckComplex(bool InUseAllTriData, bool bInCheckComplexCollisionMesh) const;
	bool SectionHasCollisionEnabled(const FStaticMeshSection& Section, int32 LODIndex, int32 SectionIndex) const;

	UPROPERTY(EditAnywhere, Category=StaticMesh, meta=(ClampMax = 4096, ToolTip="The light map resolution", FixedIncrement="4.0"))
	int32 LightMapResolution = 4;

	/** The light map coordinate index */
	UPROPERTY(EditAnywhere, AdvancedDisplay, Category=StaticMesh, meta=(ToolTip="The light map coordinate index", UIMin = "0", UIMax = "3"))
	int32 LightMapCoordinateIndex = 0;

	// Physics data.
	// Partial members can't be DuplicateTransient (UHT allows it only on class members). Transient already
	// keeps BodySetup and NavCollision out of DuplicateObject (the duplicate writer is persistent), and
	// Serialize writes both by hand.
	UPROPERTY(EditAnywhere, transient, Instanced, Category = StaticMesh)
	TObjectPtr<UBodySetup> BodySetup;

	/** Pre-build navigation collision */
	UPROPERTY(VisibleAnywhere, transient, Instanced, Category = Navigation, meta = (EditCondition = "bHasNavigationData"))
	TObjectPtr<UNavCollisionBase> NavCollision;

#if WITH_EDITORONLY_DATA
	/** If the user has modified collision in any way or has custom collision imported. Used for determining if to auto generate collision on import */
	UPROPERTY(EditAnywhere, Category = Collision)
	bool bCustomizedCollision = false;

	/**
	 * The collision data a static mesh cooked for the cooked cooker platform (see TCookedCookerTargetPlatform) carries with its render
	 * data. The cooked cooker can cook a new spline mesh that deforms a cooked static mesh, so it asks for the mesh's collision data.
	 * Null everywhere else.
	 */
	TUniquePtr<FTriMeshCollisionData> CollisionDataForCookedCooker;
#endif // WITH_EDITORONLY_DATA
};
