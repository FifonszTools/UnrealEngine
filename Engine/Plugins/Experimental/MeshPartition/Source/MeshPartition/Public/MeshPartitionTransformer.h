// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#include "MeshPartitionMeshData.h"
#include "MeshPartitionTangents.h"
#include "Tasks/Task.h"
#include "StructUtils/InstancedStruct.h"

#if WITH_EDITOR
#include "DerivedDataRequestOwner.h"
#endif

#include "MeshPartitionTransformer.generated.h"

#define UE_API MESHPARTITION_API

namespace UE::MeshPartition
{

class UMeshPartitionDefinition;
class UMeshPartitionEditorComponent;
class UPreviewMeshComponent;
struct IDependencyInterface;
struct FCommonBuildVariant;
struct FTransformer;

/** Options for generating the normals and tangents of a transformer unit's mesh. */
struct FMeshNormalTangentSettings
{
	/** Tangents the partition material expects, from the definition. */
	FMeshPartitionTangentSettings MaterialTangentSettings;

	/** Whether the mesh builder recomputes normals. */
	bool bRecomputeNormals = false;
	/** Whether the mesh builder recomputes tangents when MaterialTangentSettings use the Default mode. */
	bool bRecomputeTangentsInDefaultMode = false;

	/** @return Whether the mesh builder should recompute tangents. False when MaterialTangentSettings set per-vertex tangents. */
	UE_API bool ShouldRecomputeTangents() const;

	/** @return Whether a static mesh build should recompute normals. False when MaterialTangentSettings set per-vertex tangents. Per-vertex tangents are computed from the normals passed to the build. */
	UE_API bool ShouldRecomputeNormalsInStaticMeshBuild() const;
};

struct FTransformerUnit
{
	TWeakObjectPtr<AActor> Section;
	TSharedPtr<const MeshPartition::FMeshData> MeshData;
	FMeshNormalTangentSettings NormalTangentSettings;
};

/** Construct a transformer unit from a section actor and its mesh data. */
UE_API FTransformerUnit MakeTransformerUnit(TWeakObjectPtr<AActor> InSection, TSharedPtr<const FMeshData> InMesh, const FMeshNormalTangentSettings& InNormalTangentSettings);

/**
 * Resolve the section actor from a transformer unit.
 * May return nullptr: the section can be destroyed while transformers are still running.
 */
UE_API AActor* ResolveSection(const FTransformerUnit& InTransformerUnit);

struct FTransformerContext
{
	UE_API FTransformerContext();
	UE_API ~FTransformerContext();

	FTransformerContext(const FTransformerContext&) = delete;
	FTransformerContext& operator=(const FTransformerContext&) = delete;

	TArray<TInstancedStruct<MeshPartition::FTransformer>> Transformers;
	TArray<MeshPartition::FTransformerUnit> TransformerUnits;
	UE::Tasks::FTask JoinTask;

#if WITH_EDITOR
	/**
	 * Owns every DDC request issued by the transformers
	 * Blocking waits use it to run queued requests on the waiting thread, and cancellation uses it to drop them.
	 * Mutable: the owner is a thread-safe handle, and issuing requests on it does not modify the context.
	 */
	mutable UE::DerivedData::FRequestOwner DDCRequestOwner;
#endif

	bool bWasCancelled = false;
};

void UE_API WaitOnGameThread(const FTransformerContext& InTransformerContext);

/**
 * Flags indicating which operations will be invoked on a transformer during its lifetime.
 * Passed to FTransformer::Initialize so a transformer knows what it is being initialized for.
 */
enum class ETransformerMode : uint8
{
	None = 0,

	/** Prepare() will be called on this transformer. */
	Prepare = 1 << 0,

	/** Launch() will be called on this transformer. */
	Execute = 1 << 1,
};
ENUM_CLASS_FLAGS(ETransformerMode)

/**
 * Parent struct for mesh partition transformers.
 * Transformers are pipeline processors being executed sequentially to produce derived data associated with sections.
 */
USTRUCT()
struct FTransformer
{
	GENERATED_BODY()

	virtual ~FTransformer() = default;

	/**
	 * After intantiating the transformer. Initializes it with the definition in use.
	 * Useful if the transformer needs to capture members from the definition.
	 * @param InDefinition The definition in use.
	 * @param InVariant The build variant in use.
	 * @param InMode Flags indicating which operations will be invoked on this transformer during its lifetime.
	 */
	virtual void Initialize(const MeshPartition::UMeshPartitionDefinition* InDefinition, const MeshPartition::FCommonBuildVariant& InVariant, const MeshPartition::ETransformerMode InMode) {}

	/**
	 * Prepare a built mesh partition section actor before the mesh data is assigned/generated.
	 * @return True if the execution succeeds.
	 */
	virtual bool Prepare(TNotNull<AActor*> InSection) const { return true; }

	/**
	 * Starts a transformer's payload. Called from inside the pipeline task launched by the editor component, after the previous
	 * transformer in the pipeline (including all of its outstanding work) has completed.
	 *
	 * Launch must never block: no Wait() on tasks, task events, DDC request owners or anything else. Blocking a worker on game
	 * thread work deadlocks as soon as the game thread itself waits on something that needs a worker.
	 * Express outstanding work as tasks instead, and either:
	 *  - return the task that completes when this transformer is done, and/or
	 *  - call UE::Tasks::AddNested() for additional work (Launch always runs inside a task).
	 * The pipeline won't start the next transformer, nor report itself complete, until the returned task and every nested task
	 * have completed.
	 *
	 * @param InTransformerContext The context associated with this transformer.
	 * @return The task tracking this transformer's work.
	 */
	virtual UE::Tasks::FTask Launch(MeshPartition::FTransformerContext& InTransformerContext) const { return {}; }

	virtual void GatherDependencies(MeshPartition::IDependencyInterface& InDependencies) const { return; }
};

} // namespace UE::MeshPartition

#undef UE_API
