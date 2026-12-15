// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "MassGameplayDebugTypes.h"
#include "MassSubsystemBase.h"
#include "Mass/ExternalSubsystemTraits.h"
#if WITH_MASSGAMEPLAY_DEBUG && WITH_EDITORONLY_DATA
#include "Mass/EntityQuery.h"
#endif // WITH_MASSGAMEPLAY_DEBUG && WITH_EDITORONLY_DATA
#include "Math/Transform.h"
#include "Misc/MTTransactionallySafeAccessDetector.h"
#include "MassSystem.h"
#include "MassDebuggerSubsystem.generated.h"

#define UE_API MASSGAMEPLAYDEBUG_API

class UAssignDebugVisProcessor;
class UDebugVisLocationProcessor;
class URemoveDebugVisProcessor;
class UStaticMesh;
struct FMassCommandBuffer;
struct FMassEntityManager;
struct FMassExecutionContext;

UCLASS(MinimalAPI)
class UMassDebuggerSubsystem : public UMassSubsystemBase
{
	GENERATED_BODY()

public:

#if WITH_MASSGAMEPLAY_DEBUG

	struct FShapeDesc
	{
		FVector Location = {}; // no init on purpose, value will come from constructor
		float Size = {};
		FShapeDesc(const FVector& InLocation, const float InSize) : Location(InLocation), Size(InSize)
		{
		}
	};

	// Methods to optimize the collection of data to only when category is enabled
	bool IsCollectingData() const
	{
		return bCollectingData;
	}

	void SetCollectingData()
	{
		bCollectingData = true;
	}

	void DataCollected()
	{
		bCollectingData = false;
	}

	void AddShape(EMassEntityDebugShape Shape, const FVector& Location, const float Size)
	{
		UE_MT_SCOPED_WRITE_ACCESS(MTDetector);
		Shapes[static_cast<uint8>(Shape)].Add(FShapeDesc(Location, Size));
	}

	UE_API void ForEachShape(EMassEntityDebugShape Shape, const TFunctionRef<void(const FShapeDesc&)> Function) const;

	UE_DEPRECATED(5.8, "Use ForEachShape instead.")
	const TArray<FShapeDesc>* GetShapes() const
	{
		return Shapes;
	}

	UE_API void ResetDebugShapes();

	UE_API void SetSelectedEntity(const FMassEntityHandle InSelectedEntity);
	FMassEntityHandle GetSelectedEntity() const
	{
		UE_MT_SCOPED_READ_ACCESS(MTDetector);
		return SelectedEntity;
	}

	UE_API void AppendSelectedEntityInfo(const FString& Info);
	const FString& GetSelectedEntityInfo() const
	{
		UE_MT_SCOPED_READ_ACCESS(MTDetector);
		return SelectedEntityDetails;
	}

#if WITH_EDITORONLY_DATA
	// Debug-vis ISM mesh state below is game-thread-only (not guarded by MTDetector, despite GameThreadOnly=false).
	// Both mutators and const getters must only be called on the game thread.

	/** Registers a debug mesh visual type and returns its index into VisualDataTable. */
	UE_API uint16 AddDebugVisType(const FAgentDebugVisualization& Data);

	/** Destroys all live MassEngine debug-vis ISM group entities while preserving registered visual types. */
	UE_API void ClearDebugVisuals();

	/** Returns the static mesh registered for VisualType, or nullptr if VisualType is out of range or has no valid mesh. */
	UE_API UStaticMesh* GetDebugVisStaticMesh(int32 VisualType) const;

	/** Returns the number of currently active (built) MassEngine debug-vis ISM group entities. */
	UE_API int32 GetDebugVisGroupEntityCount() const;

	/**
	 * Returns the MassEngine ISM group entity backing VisualType, or an unset handle if none exists.
	 * The returned handle may still be reserved while its deferred build is pending.
	 */
	UE_API FMassEntityHandle GetDebugVisGroupEntity(int32 VisualType) const;

	/**
	 * Returns the last published world-space instance transforms for VisualType.
	 * The returned view aliases PublishedTransforms and is valid only until the next gather or ClearDebugVisuals().
	 */
	UE_API TConstArrayView<FTransform> GetDebugVisInstanceTransforms(int32 VisualType) const;

	/** Returns true if any registered debug-vis type is pending a gather or flush. */
	UE_API bool HasDirtyDebugVisuals() const;

	/** Returns true if at least one debug mesh visual type has been registered. */
	UE_API bool HasDebugVisTypes() const;

	/** Returns the number of registered debug mesh visual types. */
	UE_API int32 GetNumDebugVisTypes() const;
#endif // WITH_EDITORONLY_DATA

protected:
#if WITH_EDITORONLY_DATA
	friend class UAssignDebugVisProcessor;
	friend class URemoveDebugVisProcessor;
	friend class UDebugVisLocationProcessor;
#endif // WITH_EDITORONLY_DATA

	//~ USubsystem BEGIN
	UE_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	UE_API virtual void PreDeinitialize() override;
	UE_API virtual void Deinitialize() override;
	//~ USubsystem END

	UE_API void OnEntitySelected(const FMassEntityManager& EntityManager, const FMassEntityHandle EntityHandle);

#if WITH_EDITORONLY_DATA
	struct FDebugVisGroupData
	{
		/** Backing MassEngine DynamicDense ISM group entity, unset when no instances exist. */
		FMassEntityHandle GroupEntity;
		/** Last published aligned transforms; swapped with ScratchTransforms on change. */
		TArray<FTransform> PublishedTransforms;
		/** Per-gather staging buffer reset in BeginDebugVisGather and compared against PublishedTransforms. */
		TArray<FTransform> ScratchTransforms;
		/** True when GroupEntity needs creation, update, or destruction on the next flush. */
		bool bDirty = false;
		/** True when an observer flagged membership change and the next flush must re-gather transforms first. */
		bool bNeedsGather = false;
		/** Cached per-gather mesh validity computed once per visual type in BeginDebugVisGather. */
		bool bHasValidMesh = false;
	};

	const FMassEntityManager* FindEntityManager() const;
	FMassEntityManager* FindMutableEntityManager();

	void MarkDebugVisTypeDirty(int32 VisualType);
	bool GatherDebugVisTransforms(FMassEntityQuery& Query, FMassExecutionContext& Context);
	void GatherDebugVisTransforms(FMassEntityManager& EntityManager);
	void RequestDeferredDebugVisFlush(FMassEntityManager& EntityManager);
	void RequestDeferredDebugVisFlush(FMassCommandBuffer& CommandBuffer);
	void FlushDebugVisuals(FMassEntityManager& EntityManager);
#endif // WITH_EDITORONLY_DATA

	TArray<FShapeDesc> Shapes[static_cast<uint8>(EMassEntityDebugShape::MAX)];

	FMassEntityHandle SelectedEntity;
	FString SelectedEntityDetails;

	uint64 UpdateFrameNumber = INDEX_NONE;

	FDelegateHandle OnEntitySelectedHandle;

#if WITH_EDITORONLY_DATA
	TArray<FDebugVisGroupData> VisualDataGroups;
	/** Cached entity query used by observer-triggered flushes to avoid re-matching archetypes each flush. */
	FMassEntityQuery DebugVisGatherQuery;
	/** Deduplicates deferred flush commands queued on the entity manager or execution context. */
	bool bDeferredFlushPending = false;
	/** Set in PreDeinitialize to prevent teardown observer flushes from recreating ISM groups mid-deinit. */
	bool bIsDeinitializing = false;
#endif // WITH_EDITORONLY_DATA

	UE_MT_DECLARE_TS_RW_ACCESS_DETECTOR(MTDetector);

	bool bCollectingData = false;
#endif // WITH_MASSGAMEPLAY_DEBUG

#if WITH_EDITORONLY_DATA
	UPROPERTY(Transient)
	TArray<FAgentDebugVisualization> VisualDataTable;
#endif // WITH_EDITORONLY_DATA

#if WITH_MASSGAMEPLAY_DEBUG && WITH_EDITORONLY_DATA
private:
	void BeginDebugVisGather();
	void RecordDebugVisTransform(int32 VisualType, const FTransform& EntityTransform);
	bool EndDebugVisGather();
#endif // WITH_MASSGAMEPLAY_DEBUG && WITH_EDITORONLY_DATA
};

USTRUCT()
struct FMassSystem_MassDebuggerSubsystem : public FMassSystem
{
	GENERATED_BODY()
};

UE_DECLARE_MASS_SUBSYSTEM_WRAPPER(UMassDebuggerSubsystem, FMassSystem_MassDebuggerSubsystem, /*GameThreadOnly=*/false, /*ThreadSafeWrite=*/false);

#undef UE_API
