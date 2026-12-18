// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OptimusSkinnedMeshTrackingExtension.h"

#include "ComputeWorkerInterface.h"
#include "ScenePrivate.h"
#include "ScenePrimitiveUpdates.h"
#include "SkeletalMeshDeformerHelpers.h"
#include "SkeletalRenderPublic.h"

IMPLEMENT_SCENE_EXTENSION(FOptimusSkinnedMeshTrackingExtension);

// ---------------------------------------------------------------------------
// Updater
// ---------------------------------------------------------------------------

class FOptimusSkinnedMeshTrackingExtension::FUpdater : public ISceneExtensionUpdater
{
	DECLARE_SCENE_EXTENSION_UPDATER(FUpdater, FOptimusSkinnedMeshTrackingExtension);

public:
	explicit FUpdater(FOptimusSkinnedMeshTrackingExtension& InExtension)
		: Extension(InExtension)
	{
	}

	virtual void PreSceneUpdate(
		FRDGBuilder& GraphBuilder,
		const FScenePreUpdateChangeSet& ChangeSet) override
	{
		for (FPrimitiveSceneInfo* PrimitiveSceneInfo : ChangeSet.RemovedPrimitiveSceneInfos)
		{
			Extension.ComponentDataMap.Remove(PrimitiveSceneInfo->PrimitiveComponentId);
		}
	}

private:
	FOptimusSkinnedMeshTrackingExtension& Extension;
};

ISceneExtensionUpdater* FOptimusSkinnedMeshTrackingExtension::CreateUpdater()
{
	return new FUpdater(*this);
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------

namespace UE::Optimus::Private
{
	constexpr EMeshDeformerOutputBuffer RecordedOutputBuffers[] = { EMeshDeformerOutputBuffer::SkinnedMeshPosition, EMeshDeformerOutputBuffer::SkinnedMeshTangents, EMeshDeformerOutputBuffer::SkinnedMeshVertexColor };

	FOptimusSkinnedMeshTrackingExtension::FRecordedOutputs* FindGroupOutputs(FOptimusSkinnedMeshTrackingExtension::FComponentData& Data, FName ExecutionGroup)
	{
		if (ExecutionGroup == ComputeTaskExecutionGroup::EndOfFrameUpdate)
		{
			return &Data.EndOfFrameUpdateOutputs;
		}

		if (ExecutionGroup == ComputeTaskExecutionGroup::BeginInitViews)
		{
			return &Data.BeginInitViewsOutputs;
		}

		return nullptr;
	}
}

void FOptimusSkinnedMeshTrackingExtension::FRecordedOutputs::Record(EMeshDeformerOutputBuffer InBuffers, FOptimusGraphInvocation Writer)
{
	check(Writer.Graph);

	for (int32 BufferIndex = 0; BufferIndex < UE_ARRAY_COUNT(UE::Optimus::Private::RecordedOutputBuffers); ++BufferIndex)
	{
		if (EnumHasAnyFlags(InBuffers, UE::Optimus::Private::RecordedOutputBuffers[BufferIndex]))
		{
			Writers[BufferIndex] = Writer;
		}
	}
}

EMeshDeformerOutputBuffer FOptimusSkinnedMeshTrackingExtension::FRecordedOutputs::GetReadableBuffers(FOptimusGraphInvocation Reader) const
{
	EMeshDeformerOutputBuffer Buffers = EMeshDeformerOutputBuffer::None;

	for (int32 BufferIndex = 0; BufferIndex < UE_ARRAY_COUNT(UE::Optimus::Private::RecordedOutputBuffers); ++BufferIndex)
	{
		const FOptimusGraphInvocation& Writer = Writers[BufferIndex];
		const bool bIsWritten = Writer.Graph != nullptr;
		// Another instance of the same deformer runs the same graph, and its output is input like any other graph's.
		const bool bIsOwnEarlierOutput = Writer.Instance == Reader.Instance && Writer.Graph == Reader.Graph && Writer.Serial != Reader.Serial;

		if (bIsWritten && !bIsOwnEarlierOutput)
		{
			Buffers |= UE::Optimus::Private::RecordedOutputBuffers[BufferIndex];
		}
	}

	return Buffers;
}

EMeshDeformerOutputBuffer FOptimusSkinnedMeshTrackingExtension::FRecordedOutputs::GetWrittenBuffers() const
{
	EMeshDeformerOutputBuffer Buffers = EMeshDeformerOutputBuffer::None;

	for (int32 BufferIndex = 0; BufferIndex < UE_ARRAY_COUNT(UE::Optimus::Private::RecordedOutputBuffers); ++BufferIndex)
	{
		if (Writers[BufferIndex].Graph)
		{
			Buffers |= UE::Optimus::Private::RecordedOutputBuffers[BufferIndex];
		}
	}

	return Buffers;
}

void FOptimusSkinnedMeshTrackingExtension::MarkDeformed(
	FRDGBuilder& GraphBuilder, FSceneInterface* SceneInterface, FPrimitiveComponentId ComponentId, FSkeletalMeshObject* MeshObject,
	EMeshDeformerOutputBuffer OutputBuffers, FName ExecutionGroup, FOptimusGraphInvocation Writer)
{
	if (!SceneInterface || !MeshObject || !ComponentId.IsValid())
	{
		return;
	}

	FOptimusSkinnedMeshTrackingExtension* Extension = Get(SceneInterface);
	if (!Extension)
	{
		return;
	}

	FComponentData& Data = Extension->ComponentDataMap.FindOrAdd(ComponentId);
	const int32 LodIndex = MeshObject->GetLOD();

	// Start fresh when it is a new frame
	if (Data.DeformedFrame != GFrameNumberRenderThread)
	{
		Data.DeformedFrame = GFrameNumberRenderThread;

		// Avoid using previous position from the new lod during LOD transition, 
		// because it likely contains position data too outdated to be used to 
		// compute motion vectors for the current frame
		Data.bInvalidatePreviousPosition = false;
		if (LodIndex != Data.LastLodIndex)
		{
			Data.LastLodIndex = LodIndex;
			Data.bInvalidatePreviousPosition = true;
		}

		// Restart output buffer tracking
		Data.EndOfFrameUpdateOutputs = FRecordedOutputs();
		Data.BeginInitViewsOutputs = FRecordedOutputs();
	}

	FSkeletalMeshDeformerHelpers::UpdateVertexFactoryBufferOverrides(
		GraphBuilder.RHICmdList, MeshObject, LodIndex, Data.bInvalidatePreviousPosition);

	if (FRecordedOutputs* GroupOutputs = UE::Optimus::Private::FindGroupOutputs(Data, ExecutionGroup))
	{
		GroupOutputs->Record(OutputBuffers, Writer);
	}
}

EMeshDeformerOutputBuffer FOptimusSkinnedMeshTrackingExtension::GetReadableDeformedBuffers(
	FSceneInterface* SceneInterface, FPrimitiveComponentId ComponentId,
	FName ReaderExecutionGroup, bool bIsPrimaryComponent, FOptimusGraphInvocation Reader)
{
	FOptimusSkinnedMeshTrackingExtension* Extension = Get(SceneInterface);
	if (!Extension)
	{
		return EMeshDeformerOutputBuffer::None;
	}

	const FComponentData* Data = Extension->ComponentDataMap.Find(ComponentId);
	if (!Data || Data->DeformedFrame != GFrameNumberRenderThread)
	{
		// Component was not deformed by Optimus this frame
		return EMeshDeformerOutputBuffer::None;
	}

	EMeshDeformerOutputBuffer Result = EMeshDeformerOutputBuffer::None;

	if (bIsPrimaryComponent)
	{
		const EMeshDeformerOutputBuffer EndOfFrameUpdateReadable = Data->EndOfFrameUpdateOutputs.GetReadableBuffers(Reader) & ~Data->BeginInitViewsOutputs.GetWrittenBuffers();
		Result = EndOfFrameUpdateReadable | Data->BeginInitViewsOutputs.GetReadableBuffers(Reader);
	}
	else
	{
		// Secondary read from BeginInitViews can read EndOfFrameUpdate outputs (earlier group)
		if (ReaderExecutionGroup == ComputeTaskExecutionGroup::BeginInitViews)
		{
			Result = Data->EndOfFrameUpdateOutputs.GetReadableBuffers(Reader);
		}
	}
	
	return Result;
}

void FOptimusSkinnedMeshTrackingExtension::BeginKernelWrite(FSceneInterface* SceneInterface, FPrimitiveComponentId ComponentId, EMeshDeformerOutputBuffer OutputBuffers)
{
	FOptimusSkinnedMeshTrackingExtension* Extension = Get(SceneInterface);
	if (!Extension || !ComponentId.IsValid() || OutputBuffers == EMeshDeformerOutputBuffer::None)
	{
		return;
	}

	// A kernel can write one mesh through several data interfaces.
	Extension->ComponentDataMap.FindOrAdd(ComponentId).DispatchingKernelOutputs |= OutputBuffers;
}

void FOptimusSkinnedMeshTrackingExtension::EndKernelWrite(FSceneInterface* SceneInterface, FPrimitiveComponentId ComponentId)
{
	FOptimusSkinnedMeshTrackingExtension* Extension = Get(SceneInterface);
	FComponentData* Data = Extension ? Extension->ComponentDataMap.Find(ComponentId) : nullptr;
	if (Data)
	{
		Data->DispatchingKernelOutputs = EMeshDeformerOutputBuffer::None;
	}
}

EMeshDeformerOutputBuffer FOptimusSkinnedMeshTrackingExtension::GetDispatchingKernelOutputs(FSceneInterface* SceneInterface, FPrimitiveComponentId ComponentId)
{
	FOptimusSkinnedMeshTrackingExtension* Extension = Get(SceneInterface);
	const FComponentData* Data = Extension ? Extension->ComponentDataMap.Find(ComponentId) : nullptr;
	return Data ? Data->DispatchingKernelOutputs : EMeshDeformerOutputBuffer::None;
}

FOptimusSkinnedMeshTrackingExtension* FOptimusSkinnedMeshTrackingExtension::Get(FSceneInterface* SceneInterface)
{
	if (!SceneInterface)
	{
		return nullptr;
	}

	FScene* RenderScene = SceneInterface->GetRenderScene();
	if (!RenderScene)
	{
		return nullptr;
	}

	return RenderScene->GetExtensionPtr<FOptimusSkinnedMeshTrackingExtension>();
}

