// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshPartitionCompiledSectionBuildPipeline.h"

#include "MeshPartitionChannelCollection.h"
#include "MeshPartitionCompiledSection.h"
#include "MeshPartitionDefinition.h"
#include "MeshPartitionEditorComponent.h"
#include "MeshPartitionEditorModule.h"
#include "MeshPartitionTransformer.h"
#include "RenderCooker/MaterialCacheFieldBake.h"

namespace UE::MeshPartition
{

FCompiledSectionBuildPipeline::FCompiledSectionBuildPipeline(FParams&& InParams)
	: EditorComponent(InParams.EditorComponent)
	, Section(InParams.SectionToUse)
	, BuildInfo(MoveTemp(InParams.BuildInfo))
	, ModifierGroup(MoveTemp(InParams.ModifierGroup))
	, MeshBuildTask(MoveTemp(InParams.MeshBuildTask))
	, bReuseSection(InParams.SectionToUse != nullptr)
	, bClaimChannelTextureOwnership(InParams.bClaimChannelTextureOwnership)
{
	check(InParams.EditorComponent != nullptr);
}

MeshPartition::ACompiledSection* FCompiledSectionBuildPipeline::GetSection() const
{
	return Section.Get();
}

FCompiledSectionBuildPipeline::EState FCompiledSectionBuildPipeline::AdvanceToState(const EState InTargetState, const EAdvanceMode InMode)
{
	check(IsInGameThread());
	check(InTargetState != EState::MeshBuildInFlight);

	while ((State < InTargetState) && (State != EState::Completed))
	{
		switch (State)
		{
			case EState::MeshBuildInFlight:
			{
				if (InMode == EAdvanceMode::Blocking)
				{
					TRACE_CPUPROFILER_EVENT_SCOPE(MeshPartition::CompiledSectionBuildPipeline::BlockOnMeshBuild);
					MeshBuildTask.Wait();
				}

				if (!MeshBuildTask.IsCompleted())
				{
					return State;
				}

				ApplyBuiltMesh();
				break;
			}

			case EState::TransformersInFlight:
			{
				const bool bTransformersStillRunning = TransformerContext.IsValid()
					&& TransformerContext->JoinTask.IsValid()
					&& !TransformerContext->JoinTask.IsCompleted();

				if (bTransformersStillRunning)
				{
					if (InMode != EAdvanceMode::Blocking)
					{
						return State;
					}

					TRACE_CPUPROFILER_EVENT_SCOPE(MeshPartition::CompiledSectionBuildPipeline::BlockOnTransformers);
					MeshPartition::WaitOnGameThread(*TransformerContext);
				}

				PostProcess();
				break;
			}

			case EState::Completed:
				break;
		}
	}

	return State;
}

void FCompiledSectionBuildPipeline::Cancel()
{
	check(IsInGameThread());

	if (State == EState::Completed)
	{
		return;
	}

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(MeshPartition::CompiledSectionBuildPipeline::Cancel);

		// The mesh build reads the modifiers on worker threads: wait for it rather than releasing the handle mid-flight.
		MeshBuildTask.Wait();

		// Destroying the transformer context flags it as cancelled and waits for its tasks.
		TransformerContext.Reset();
	}

	Complete(EResult::Failed, TEXT("Cancelled."));
}

void FCompiledSectionBuildPipeline::ApplyBuiltMesh()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(MeshPartition::FCompiledSectionBuildPipeline::ApplyBuiltMesh);
	check(MeshBuildTask.IsCompleted());

	// Waiting on the mesh build pumps the game thread, which can stream out the section's level or
	// its editor component. Re-resolve both here.
	UMeshPartitionEditorComponent* EditorComponentPtr = EditorComponent.Get();
	MeshPartition::ACompiledSection* ReuseSection = Section.Get();

	if ((EditorComponentPtr == nullptr) || (bReuseSection && (ReuseSection == nullptr)))
	{
		Complete(EResult::Failed, TEXT("Section or its editor component were destroyed while the mesh build was in flight - dropping result."));
		return;
	}

	const TSharedPtr<MeshPartition::FBuildTask>& BuildTask = MeshBuildTask.GetTask();
	TSharedPtr<const FMeshData> BuiltMesh = BuildTask->GetMesh();
	TSharedPtr<const MeshPartition::FSectionChannels> SectionChannels = BuildTask->GetSectionChannels();

	if (!ensure(BuiltMesh.IsValid()))
	{
		Complete(EResult::Failed, TEXT("Mesh build task completed without producing mesh data."));
		return;
	}

	const MeshPartition::UMeshPartitionDefinition* Definition = TSoftObjectPtr<MeshPartition::UMeshPartitionDefinition>(FSoftObjectPath(BuildInfo.MegaMeshDefinitionPath)).Get();

	if (!Definition)
	{
		Definition = MeshPartition::UMeshPartitionDefinition::GetDefaultMegaMeshDefinition();
	}

	const MeshPartition::FCompiledSectionBuildVariant& BuildVariant = Definition->GetCompiledSectionBuildVariantByName(BuildInfo.BuildVariantName);

	// Channels are only built when the variant opts into channel resources; require them only then.
	if (BuildVariant.bBuildChannelResources && !ensure(SectionChannels.IsValid()))
	{
		Complete(EResult::Failed, TEXT("Build variant requires channel resources but the mesh build produced none."));
		return;
	}

	if (BuiltMesh->TriangleCount() == 0)
	{
		UE_LOGF(LogMegaMeshEditor, Verbose, "Skipping empty compiled section: %ls (%d bases)",
			   ReuseSection ? *ReuseSection->GetActorNameOrLabel() : TEXT("<unspawned>"), BuildInfo.BaseModifierPaths.Num());

		if (ReuseSection != nullptr)
		{
			ReuseSection->Destroy();
			Section.Reset();
		}

		Complete(EResult::Success);
		return;
	}

	const MeshPartition::FPrepareCompiledSectionParams PrepareParams{.ReuseSection = ReuseSection};
	MeshPartition::ACompiledSection* PreparedSection = EditorComponentPtr->PrepareCompiledSection(BuildInfo, PrepareParams);

	if (!ensure(PreparedSection != nullptr))
	{
		Complete(EResult::Failed, TEXT("PrepareCompiledSection returned no section."));
		return;
	}

	ensureMsgf(!bReuseSection || (PreparedSection == ReuseSection), TEXT("PrepareCompiledSection did not reuse the provided section actor."));
	Section = PreparedSection;

	// Assigned before the channels, since applying those is what recreates the cache textures
	if (TSharedPtr<const FMaterialCacheFieldBakedData> FieldData = BuildTask->GetMaterialCacheField())
	{
		UMaterialCacheField* Field = NewObject<UMaterialCacheField>(PreparedSection);
		SetMaterialCacheFieldFromBake(*Field, *FieldData);
		PreparedSection->SetMaterialCacheField(Field);
	}

	if (BuildVariant.bBuildChannelResources)
	{
		MeshPartition::ApplyChannels(PreparedSection, *SectionChannels, Definition->GetChannelMap(), Definition->GetMaterialCacheTexelSize(), bClaimChannelTextureOwnership);
	}

	EditorComponentPtr->PostBuildSectionMesh(PreparedSection, *BuiltMesh, ModifierGroup.AllResolvedModifierPtrs());

	TArray<MeshPartition::FTransformerUnit> Units;
	// Note we keep normals from the mesh build, as computed before channel UV seam splits. TODO: reconsider after seam support is added to FMeshData.
	Units.Add(MeshPartition::MakeTransformerUnit(PreparedSection, BuiltMesh, MeshPartition::FMeshNormalTangentSettings{.MaterialTangentSettings = Definition->GetTangentSettings(), .bRecomputeNormals = false, .bRecomputeTangentsInDefaultMode = true}));

	TransformerContext = EditorComponentPtr->LaunchTransformers(MoveTemp(Units), Definition, BuildVariant);

	PreparedSection->SetIsPlaceholder(false);

	UE_LOGF(LogMegaMeshEditor, Verbose, "Built Compiled Section: %p %ls (%d bases, %d vertices, %d tris)",
		   PreparedSection, *PreparedSection->GetActorNameOrLabel(), BuildInfo.BaseModifierPaths.Num(),
		   BuiltMesh->VertexCount(), BuiltMesh->TriangleCount());

	State = EState::TransformersInFlight;
}

void FCompiledSectionBuildPipeline::PostProcess()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(MeshPartition::FCompiledSectionBuildPipeline::PostProcess);

	// Waiting on the transformers pumps the game thread - the section (or its editor component) may
	// have been streamed out or destroyed while they ran. Their tasks were still waited on (they may
	// reference the shared mesh data); only the post-processing is skipped.
	MeshPartition::ACompiledSection* ResolvedSection = Section.Get();
	UMeshPartitionEditorComponent* Component = EditorComponent.Get();

	if ((ResolvedSection == nullptr) || (Component == nullptr))
	{
		Complete(EResult::Failed, TEXT("Section or its editor component were destroyed while its transformers ran - post-processing skipped."));
		return;
	}

	Component->PostProcessSection(ResolvedSection, ModifierGroup.AllResolvedModifierPtrs());
	Complete(EResult::Success);
}

void FCompiledSectionBuildPipeline::Complete(const EResult InResult, FString&& InErrorMessage)
{
	check(InResult != EResult::Building);

	// A failed pipeline destroys the section it spawned itself: it was never saved or post-processed
	// and would otherwise linger in the world.
	if ((InResult == EResult::Failed) && !bReuseSection)
	{
		if (MeshPartition::ACompiledSection* SpawnedSection = Section.Get())
		{
			SpawnedSection->Destroy();
		}

		Section.Reset();
	}

	Result = InResult;
	ErrorMessage = MoveTemp(InErrorMessage);
	State = EState::Completed;

	TransformerContext.Reset();
	MeshBuildTask = MeshPartition::FBuildTaskHandle();
}

} // namespace UE::MeshPartition
