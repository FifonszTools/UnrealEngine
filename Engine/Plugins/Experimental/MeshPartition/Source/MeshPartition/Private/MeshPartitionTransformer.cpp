// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshPartitionTransformer.h"

#include "GameFramework/Actor.h"
#include "MeshPartitionMeshData.h"

#if WITH_EDITOR
#include "DerivedDataRequestTypes.h"
#endif

namespace UE::MeshPartition
{

namespace MeshPartitionTransformerLocals
{

} // namespace MeshPartitionTransformerLocals

bool FMeshNormalTangentSettings::ShouldRecomputeTangents() const
{
	return bRecomputeTangentsInDefaultMode && !SetsPerVertexTangents(MaterialTangentSettings);
}

bool FMeshNormalTangentSettings::ShouldRecomputeNormalsInStaticMeshBuild() const
{
	return bRecomputeNormals && !SetsPerVertexTangents(MaterialTangentSettings);
}

FTransformerUnit MakeTransformerUnit(TWeakObjectPtr<AActor> InSection, TSharedPtr<const FMeshData> InMesh, const FMeshNormalTangentSettings& InNormalTangentSettings)
{
	return FTransformerUnit{InSection, MoveTemp(InMesh), InNormalTangentSettings};
}

AActor* ResolveSection(const FTransformerUnit& InTransformerUnit)
{
	AActor* Section = InTransformerUnit.Section.Get();

	return Section;
}

FTransformerContext::FTransformerContext()
#if WITH_EDITOR
	: DDCRequestOwner(UE::DerivedData::EPriority::Normal)
#endif
{
}

FTransformerContext::~FTransformerContext()
{
	bWasCancelled = true;

#if WITH_EDITOR
	// Requests still queued complete right away as canceled instead of running. The transformers check bWasCancelled first.
	DDCRequestOwner.Cancel();
#endif

	if (JoinTask.IsValid() && !JoinTask.IsCompleted())
	{
		if (IsInGameThread())
		{
			WaitOnGameThread(*this);
		}
		else
		{
			JoinTask.Wait();
		}
	}
}

void WaitOnGameThread(const FTransformerContext& InTransformerContext)
{
#if WITH_EDITOR
	if (InTransformerContext.bWasCancelled)
	{
		InTransformerContext.DDCRequestOwner.Cancel();
	}
	else
	{
		// Block on the DDC request to ensure that when we later block on a TaskGraph thread, we never run the risk of starving
		// worker threads from the ddc system and guarantee that the transformers will always progress.
		// It's important that we make all future requests on the owner here blocking, since we are about to block on the result
		// and if transformers have not yet launched their ddc request, we would've missed them and could still end up deadlocking.
		InTransformerContext.DDCRequestOwner.SetPriority(UE::DerivedData::EPriority::Blocking);
		InTransformerContext.DDCRequestOwner.Wait();
	}
#endif

	UE::Tasks::FTask WaitTask = UE::Tasks::Launch(TEXT("WaitOnGameThread_Task"), []() {},
												  UE::Tasks::Prerequisites(InTransformerContext.JoinTask),
												  UE::Tasks::ETaskPriority::Normal,
												  UE::Tasks::EExtendedTaskPriority::GameThreadNormalPri);

	WaitTask.Wait();
}

} // namespace UE::MeshPartition
