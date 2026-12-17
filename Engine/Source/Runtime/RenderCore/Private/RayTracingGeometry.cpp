// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RayTracingGeometry.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "HAL/IConsoleManager.h"
#include "Misc/ScopeExit.h"
#include "RayTracingGeometryManagerInterface.h"
#include "Rendering/RayTracingStreamableAsset.h"
#include "RenderUtils.h"
#include "RHIResourceReplace.h"
#include "RHITextureReference.h"

#if RHI_RAYTRACING

IRayTracingGeometryManager* GRayTracingGeometryManager = nullptr;

TAutoConsoleVariable<int32> CVarRayTracingEnable(
	TEXT("r.RayTracing.Enable"),
	1,
	TEXT("Whether ray tracing is enabled at runtime.\n")
	TEXT("Ray tracing can be toggled on/off at runtime when ray tracing is enabled for the project (requires r.RayTracing=1)."),
	ECVF_Preview | ECVF_RenderThreadSafe
);

TAutoConsoleVariable<bool> CVarRayTracingUseReferenceBasedResidency(
	TEXT("r.RayTracing.UseReferenceBasedResidency"),
	true,
	TEXT("Whether raytracing geometries should be resident or evicted based on whether they're referenced in TLAS."),
	ECVF_RenderThreadSafe
);

void IRayTracingGeometryManager::SetBuildRequestHandle(FRayTracingGeometry& Geometry, RayTracing::FBuildRequestHandle Handle)
{
	Geometry.RayTracingBuildRequestIndex = Handle;
}

void IRayTracingGeometryManager::SetBuildRequestHandle(RayTracing::FOpacityMicromapArray& MicromapArray, RayTracing::FOpacityMicromapBuildRequestHandle Handle)
{
	MicromapArray.BuildRequestHandle = Handle;
}

#endif

int32 GRayTracingStreamingExtraIOLatencyMs = 0;

static TAutoConsoleVariable<int32> CVarDebugForceRuntimeBLAS(
	TEXT("r.Raytracing.Debug.ForceRuntimeBLAS"),
	0,
	TEXT("Force building BLAS at runtime."),
	ECVF_ReadOnly);

bool RayTracing::ShouldForceRuntimeBLAS()
{
	static const bool bDebugForceRuntimeBLAS = CVarDebugForceRuntimeBLAS.GetValueOnAnyThread() != 0;
	return bDebugForceRuntimeBLAS;
}

static TAutoConsoleVariable<int32> CVarMaxAccelerationStructureBuildScratchSize(
	TEXT("r.RayTracing.MaxAccelerationStructureBuildScratchSize"),
	-1,
	TEXT("Set the maximum size in bytes of scratch buffer used for acceleration structures build. Setting it to 0 will serialize all builds. (default 2GB)"));

// Splits the builds into batches that fit in a single scratch buffer, since RHI buffers are limited to 2GB.
template <typename BuildParamsType>
static void BuildAccelerationStructuresInScratchBatches(FRHIComputeCommandList& RHICmdList, TConstArrayView<BuildParamsType> Params, TConstArrayView<uint64> ScratchSizes)
{
	checkf(Params.Num() == ScratchSizes.Num(), TEXT("Expected one scratch size per build param (%d params, %d sizes)."), Params.Num(), ScratchSizes.Num());

	if (Params.IsEmpty())
	{
		return;
	}

	// Buffer size is limited to 2Gb, thus split acceleration structure building into pieces to accommodate this limitation
	const uint64 MaxScratchMemorySize = FMath::Min(uint32(CVarMaxAccelerationStructureBuildScratchSize.GetValueOnRenderThread()), 2147483647u);

	const uint64 ScratchAlignment = FMath::Max<uint64>(GRHIGlobals.RayTracing.ScratchBufferAlignment, 1);

	uint64 TotalScratchMemorySize = 0;
	uint64 LargestScratchMemorySize = 0;
	for (const uint64 ScratchSize : ScratchSizes)
	{
		const uint64 AlignedScratchSize = Align(ScratchSize, ScratchAlignment);
		TotalScratchMemorySize += AlignedScratchSize;
		LargestScratchMemorySize = FMath::Max(AlignedScratchSize, LargestScratchMemorySize);
	}

	const uint64 TotalRequiredScratchMemorySize = FMath::Max(LargestScratchMemorySize, FMath::Min(MaxScratchMemorySize, TotalScratchMemorySize));

	check(uint32(TotalRequiredScratchMemorySize) == TotalRequiredScratchMemorySize);
	const FRHIBufferCreateDesc CreateDesc =
		FRHIBufferCreateDesc::Create(TEXT("RHIScratchBuffer"), TotalRequiredScratchMemorySize, 0, EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::RayTracingScratch)
		.SetInitialState(ERHIAccess::UAVCompute);
	const FBufferRHIRef ScratchBuffer = RHICmdList.CreateBuffer(CreateDesc);

	FRHIBufferRange ScratchBufferRange{};
	ScratchBufferRange.Buffer = ScratchBuffer;

	const int32 ParamTotalCount = Params.Num();
	int32 ParamIt = 0;
	while (ParamIt < ParamTotalCount)
	{
		const int32 ParamBegin = ParamIt;
		int32 ParamCount = 0;

		// Select a sub-range of input params which fits into TotalRequiredScratchMemorySize
		uint64 RequiredScratchMemorySize = 0;
		for (; ParamIt < ParamTotalCount; ++ParamIt)
		{
			const uint64 ScratchSize = Align(ScratchSizes[ParamIt], ScratchAlignment);
			if (ScratchSize + RequiredScratchMemorySize <= TotalRequiredScratchMemorySize)
			{
				RequiredScratchMemorySize += ScratchSize;
				ParamCount++;
			}
			else
			{
				break;
			}
		}

		// Build the acceleration structures for the selected sub-range
		if (ParamCount > 0)
		{
			RHICmdList.BuildAccelerationStructures(Params.Slice(ParamBegin, ParamCount), ScratchBufferRange);
		}
	}
}

void RayTracing::BuildAccelerationStructures(FRHIComputeCommandList& RHICmdList, TConstArrayView<FRayTracingGeometryBuildParams> Params, TConstArrayView<uint64> ScratchSizes)
{
	BuildAccelerationStructuresInScratchBatches(RHICmdList, Params, ScratchSizes);
}

void RayTracing::BuildAccelerationStructures(FRHIComputeCommandList& RHICmdList, TConstArrayView<FRHIOpacityMicromapBuildParams> Params, TConstArrayView<uint64> ScratchSizes)
{
	BuildAccelerationStructuresInScratchBatches(RHICmdList, Params, ScratchSizes);
}

namespace RayTracing
{
	static ERHIOpacityMicromapFormat GetOpacityMicromapFormat(bool bTwoState)
	{
		return bTwoState ? ERHIOpacityMicromapFormat::TwoState : ERHIOpacityMicromapFormat::FourState;
	}

	void FOpacityMicromapArray::SetData(TConstArrayView<uint8> InData, TConstArrayView<FEntryDesc> InEntries)
	{
		checkf(!OpacityMicromapArrayRHI.IsValid(), TEXT("Must ReleaseRHI() before changing data."));

		Data.Empty(InData.Num());
		Data.AddUninitialized(InData.Num());
		FMemory::Memcpy(Data.GetData(), InData.GetData(), Data.Num());

		Entries = InEntries;
	}

	void FOpacityMicromapArray::Serialize(FArchive& Ar)
	{
		Data.BulkSerialize(Ar);

		Ar << Entries;
	}

	void FOpacityMicromapArray::DiscardCPUData()
	{
		Data.SetAllowCPUAccess(false);
		Data.Discard();
	}
	
	FRHIOpacityMicromapArrayDesc FOpacityMicromapArray::GetRHIDesc() const
	{
		FRHIOpacityMicromapArrayDesc Desc;
		Desc.OwnerName = GetOwnerName();
		static const FName OpacityMicromapArrayName("OpacityMicromapArray");
		static int32 DebugNumber = 0;
		Desc.DebugName = FDebugName(OpacityMicromapArrayName, DebugNumber++);

		for (const FEntryDesc& Entry : Entries)
		{
			const ERHIOpacityMicromapFormat Format = GetOpacityMicromapFormat(Entry.bTwoState);

			FRHIOpacityMicromapHistogramEntry* HistogramEntry = Desc.HistogramDesc.FindByPredicate(
				[&Entry, Format](const FRHIOpacityMicromapHistogramEntry& Candidate)
				{
					return Candidate.SubdivisionLevel == Entry.SubdivisionLevel && Candidate.Format == Format;
				});

			if (HistogramEntry == nullptr)
			{
				HistogramEntry = &Desc.HistogramDesc.AddDefaulted_GetRef();
				HistogramEntry->SubdivisionLevel = Entry.SubdivisionLevel;
				HistogramEntry->Format = Format;
			}

			++HistogramEntry->Num;
		}

		return Desc;
	}

	void FOpacityMicromapArray::RequestBuild(FRHICommandListBase& RHICmdList, ERTAccelerationStructureBuildPriority InBuildPriority)
	{
#if RHI_RAYTRACING
		checkf(OpacityMicromapArrayRHI.IsValid(), TEXT("OpacityMicromapArray must be initialized before calling RequestBuild(...)."));

		// The build reads the raw micromap payload directly from GPU memory, so upload Data into a buffer the array build can address.
		// The buffer is only an input to the build, so ownership is handed to the build request and it is released as soon as the build has been kicked off.
		// Note that the resource array is discarded once uploaded, which means the data can only be uploaded once in cooked builds.
		FBufferRHIRef InputBufferRHI;
		{
			static const FName ClassName(TEXT("RayTracing::FOpacityMicromapArray"));

			const FRHIBufferCreateDesc InputBufferDesc =
				FRHIBufferCreateDesc::Create(TEXT("OpacityMicromapArrayInput"), Data.GetResourceDataSize(), 0, EBufferUsageFlags::Static | EBufferUsageFlags::ShaderResource)
				.SetInitialState(ERHIAccess::SRVMask)
				.SetInitActionResourceArray(&Data)
				.SetClassName(ClassName)
				.SetOwnerName(GetOwnerName());

			InputBufferRHI = RHICmdList.CreateBuffer(InputBufferDesc);
		}

		TArray<FRHIOpacityMicromapDesc> MicromapDescs;
		MicromapDescs.Reserve(Entries.Num());

		for (const FEntryDesc& Entry : Entries)
		{
			FRHIOpacityMicromapDesc& MicromapDesc = MicromapDescs.AddDefaulted_GetRef();
			MicromapDesc.ByteOffset = Entry.ByteOffset;
			MicromapDesc.SubdivisionLevel = Entry.SubdivisionLevel;
			MicromapDesc.Format = GetOpacityMicromapFormat(Entry.bTwoState);
		}

		{
			IRayTracingGeometryManager::FOpacityMicromapBuildParams BuildParams;
			BuildParams.MicromapArray = this;
			BuildParams.InputBuffer = InputBufferRHI;
			BuildParams.Descs = MicromapDescs;
			BuildParams.Priority = InBuildPriority;

			GRayTracingGeometryManager->RequestBuildAccelerationStructure(BuildParams);
		}
#endif // RHI_RAYTRACING
	}

	void FOpacityMicromapArray::InitRHI(FRHICommandListBase& RHICmdList)
	{
		checkf(IsRayTracingAllowed(), TEXT("Shouldn't create FOpacityMicromapArray resources when ray tracing is not allowed"));
		checkf(!OpacityMicromapArrayRHI.IsValid(), TEXT("InitRHI() has already been called."));

		if (!AreOpacityMicromapsEnabled())
		{
			return;
		}

		// Nothing to size the array from, so leave the resource null rather than allocating an acceleration structure no geometry can reference.
		if (Entries.IsEmpty())
		{
			return;
		}

		checkf(Data.GetResourceDataSize() > 0, TEXT("FOpacityMicromapArray has %d entries but no micromap data to build them from."), Entries.Num());

		OpacityMicromapArrayRHI = RHICmdList.CreateOpacityMicromapArray(GetRHIDesc());
		SizeInfo = OpacityMicromapArrayRHI->GetSizeInfo();

		RequestBuild(RHICmdList, ERTAccelerationStructureBuildPriority::Immediate);
	}

	void FOpacityMicromapArray::ReleaseRHI()
	{
		RemoveBuildRequest();
		OpacityMicromapArrayRHI.SafeRelease();
		SizeInfo = {};
	}

	void FOpacityMicromapArray::RemoveBuildRequest()
	{
#if RHI_RAYTRACING
		if (!BuildRequestHandle.IsNull())
		{
			GRayTracingGeometryManager->RemoveBuildRequest(BuildRequestHandle);
		}
#endif // RHI_RAYTRACING
	}
}

PRAGMA_DISABLE_DEPRECATION_WARNINGS // Remove this in UE 5.10 once Initializer is made private

#if RHI_RAYTRACING

bool FRayTracingGeometry::HasValidInitializer() const
{
	bool bAllSegmentsAreValid = Initializer.Segments.Num() > 0;
	for (const FRayTracingGeometrySegment& Segment : Initializer.Segments)
	{
		if (!Segment.VertexBuffer)
		{
			bAllSegmentsAreValid = false;
			checkf(Initializer.bTemplate || Initializer.OfflineData == nullptr, TEXT("RayTracingGeometry (%s) should not have OfflineData"), *Initializer.DebugName.ToString());
			break;
		}
	}

	return bAllSegmentsAreValid;
}

static const TCHAR* LexToString(FRayTracingGeometry::EStreamingState StreamingState)
{
	switch (StreamingState)
	{
	case FRayTracingGeometry::EStreamingState::NotStreamable:	return TEXT("NotStreamable");
	case FRayTracingGeometry::EStreamingState::StreamedOut:		return TEXT("StreamedOut");
	case FRayTracingGeometry::EStreamingState::StreamedIn:		return TEXT("StreamedIn");
	default:													return TEXT("Unknown");
	}
}

// Translates the deprecated initializer type: StreamingDestination maps to EStreamingState::StreamedOut and stored initializers are always Rendering.
// TODO: Remove when FRayTracingGeometryInitializer::Type is removed.
static FRayTracingGeometry::EStreamingState TranslateInitializerType(FRayTracingGeometryInitializer& InOutInitializer, FRayTracingGeometry::EStreamingState InStreamingState)
{
	FRayTracingGeometry::EStreamingState StreamingState = InStreamingState;

	if (InOutInitializer.Type == ERayTracingGeometryInitializerType::StreamingDestination)
	{
		checkf(InStreamingState == FRayTracingGeometry::EStreamingState::NotStreamable,
			TEXT("RayTracingGeometry (%s) initializer has deprecated StreamingDestination type and streaming state %s. Pass EStreamingState::StreamedOut instead."),
			*InOutInitializer.DebugName.ToString(), LexToString(InStreamingState));

		StreamingState = FRayTracingGeometry::EStreamingState::StreamedOut;
	}
	else
	{
		ensureMsgf(InOutInitializer.Type != ERayTracingGeometryInitializerType::StreamingSource,
			TEXT("RayTracingGeometry (%s) initializer has deprecated StreamingSource type. Streaming intermediates are regular Rendering geometries."), *InOutInitializer.DebugName.ToString());
	}

	InOutInitializer.Type = ERayTracingGeometryInitializerType::Rendering;

	return StreamingState;
}

void FRayTracingGeometry::SetInitializer(FRayTracingGeometryInitializer InInitializer, EStreamingState InStreamingState)
{
	// High level code should release RHI and/or recreate geometry when changing the initializer to avoid ending up in stale state.

	const EStreamingState RequestedStreamingState = TranslateInitializerType(InInitializer, InStreamingState);

	if (IsInitialized())
	{
		// InitResource() won't recreate the RHI object (e.g. InitResources(...) running again on already-initialized mesh render data), so keep the state matching it.
		// StreamedIn and StreamedOut only differ by streaming that happened since (or ray tracing being disabled at creation), so only a change of streamability is unexpected.
		const bool bWasStreamable = StreamingState != EStreamingState::NotStreamable;
		const bool bIsStreamable = RequestedStreamingState != EStreamingState::NotStreamable;
		UE_CLOGF(bWasStreamable != bIsStreamable, LogRHI, Warning, "SetInitializer(...) on initialized RayTracingGeometry (%ls) requested streaming state %ls but keeps %ls.",
			*InInitializer.DebugName.ToString(), LexToString(RequestedStreamingState), LexToString(StreamingState));
	}
	else
	{
		StreamingState = RequestedStreamingState;
	}

	Initializer = MoveTemp(InInitializer);

	if (!CVarDebugForceRuntimeBLAS.GetValueOnAnyThread())
	{
		Initializer.OfflineDataHeader = RawDataHeader;
	}
}

void FRayTracingGeometry::InitRHIForStreaming(FRHIRayTracingGeometry* IntermediateGeometry, FRHIResourceReplaceBatcher& Batcher)
{
	checkf(IntermediateGeometry,
		TEXT("IntermediateGeometry should be valid when streaming-in ray tracing geometry.\n")
		TEXT("This will result in FRayTracingGeometry (%s) not being correctly initialized.\n"),
		*Initializer.DebugName.ToString()
	);

	checkf(RayTracingGeometryRHI, TEXT("RayTracingGeometryRHI (%s) must be valid when InitRHIForStreaming is called.\n"), *Initializer.DebugName.ToString());

	UE_CLOGF(StreamingState != EStreamingState::StreamedOut, LogRHI, Warning, "RayTracingGeometry (%ls) is streamed in from streaming state %ls, expected StreamedOut.",
		*Initializer.DebugName.ToString(), LexToString(StreamingState));

	Batcher.EnqueueReplace(RayTracingGeometryRHI, IntermediateGeometry);
	SizeInfo = IntermediateGeometry->GetSizeInfo();

	EnumAddFlags(GeometryState, EGeometryStateFlags::Valid);
	StreamingState = EStreamingState::StreamedIn;

	GRayTracingGeometryManager->RefreshRegisteredGeometry(RayTracingGeometryHandle);
}

void FRayTracingGeometry::ReleaseRHIForStreaming(FRHIResourceReplaceBatcher& Batcher)
{
	RemoveBuildRequest();

	checkf(RayTracingGeometryRHI, TEXT("RayTracingGeometryRHI (%s) must be valid when ReleaseRHIForStreaming is called.\n"), *Initializer.DebugName.ToString());

	UE_CLOGF(StreamingState != EStreamingState::StreamedIn, LogRHI, Warning, "RayTracingGeometry (%ls) is streamed out from streaming state %ls, expected StreamedIn.",
		*Initializer.DebugName.ToString(), LexToString(StreamingState));

	EnumRemoveFlags(GeometryState, EGeometryStateFlags::Valid);

	Batcher.EnqueueReplace(RayTracingGeometryRHI, nullptr);
	SizeInfo = {};

	StreamingState = EStreamingState::StreamedOut;

	GRayTracingGeometryManager->RefreshRegisteredGeometry(RayTracingGeometryHandle);
}

void FRayTracingGeometry::RequestBuildIfNeeded(FRHICommandListBase& RHICmdList, ERTAccelerationStructureBuildPriority InBuildPriority)
{
	if (GetRequiresBuild())
	{
		GRayTracingGeometryManager->RequestBuildAccelerationStructure(this, InBuildPriority);
		SetRequiresBuild(false);
	}
}

void FRayTracingGeometry::MakeResident(FRHICommandList& RHICmdList)
{
	checkf(EnumHasAllFlags(GeometryState, EGeometryStateFlags::Evicted) && RayTracingGeometryRHI == nullptr, 
		TEXT("Evicted FRayTracingGeometry (%s) should have evicted flag set and no RHI object."), *Initializer.DebugName.ToString());
	checkf(!IsStreamedIn(),
		TEXT("Evicted FRayTracingGeometry (%s) shouldn't be streamed in."), *Initializer.DebugName.ToString());

	if (!ensureMsgf(DynamicGeometrySharedBufferGenerationID == NonSharedVertexBuffers,
		TEXT("Cannot call MakeResident(...) on FRayTracingGeometry using shared vertex buffers.\n")
		TEXT("Dynamic geometry (%s) should be rebuilt instead."), *Initializer.DebugName.ToString()))
	{
		// if geometry is using shared buffers those buffers might not be valid at this point
		// instead of being made resident here, dynamic geometries need to be manually updated as necessary
		return;
	}

	EnumRemoveFlags(GeometryState, EGeometryStateFlags::Evicted);

	InitRHI(RHICmdList);
}

void FRayTracingGeometry::Evict()
{
	checkf(!EnumHasAllFlags(GeometryState, EGeometryStateFlags::Evicted) && RayTracingGeometryRHI != nullptr,
		TEXT("RayTracingGeometry (%s) must not have been evicted already."), *Initializer.DebugName.ToString());
	checkf(!IsStreamedIn(),
		TEXT("RayTracingGeometry (%s) must be streamed out before it can be evicted."), *Initializer.DebugName.ToString());

	RemoveBuildRequest();
	RayTracingGeometryRHI.SafeRelease();
	SizeInfo = {};
	EnumAddFlags(GeometryState, EGeometryStateFlags::Evicted);
	
	GRayTracingGeometryManager->RefreshRegisteredGeometry(RayTracingGeometryHandle);

	if (!GroupHandle.IsNull())
	{
		GRayTracingGeometryManager->RequestUpdateCachedRenderState(GroupHandle);
	}
}

bool FRayTracingGeometry::HasOfflineData() const
{
	// Presence check only. Validating the blob content is the RHI's job - the format is platform-defined.
	return RawDataHeader.IsValid() && RawData.Num() > 0;
}

void FRayTracingGeometry::CreateRayTracingGeometry(FRHICommandListBase& RHICmdList, ERTAccelerationStructureBuildPriority InBuildPriority)
{
	// Release previous RHI object if any
	ReleaseRHI();

	if (RawData.Num())
	{
		check(!RayTracing::ShouldForceRuntimeBLAS());
		check(Initializer.OfflineData == nullptr);
		if (HasOfflineData())
		{
			Initializer.OfflineData = &RawData;
		}
		else
		{
			UE_LOGF(LogRHI, Error, "Offline ray tracing BVH for '%ls' failed integrity validation (corrupt or stale cooked data); building the BLAS at runtime.", *Initializer.DebugName.ToString());
		}
	}

	ON_SCOPE_EXIT
	{
		// Offline data ownership is transferred to the RHI, which discards it after use.
		// It is no longer valid to use it after this point. When no RHI object or only a null placeholder was created, RawData is kept and the next CreateRayTracingGeometry() hands it off again.
		Initializer.OfflineData = nullptr;

		GRayTracingGeometryManager->RefreshRegisteredGeometry(RayTracingGeometryHandle);
	};

	const bool bRayTracingEnabled = IsRayTracingEnabled();

	// Evicted geometries are never streamed in: streamable geometries created while ray tracing is disabled start streamed out, and the geometry manager streams them in once it is enabled.
	if (!bRayTracingEnabled && StreamingState == EStreamingState::StreamedIn)
	{
		StreamingState = EStreamingState::StreamedOut;
	}

	if (!HasValidInitializer())
	{
		return;
	}

	const bool bWithOfflineData = Initializer.OfflineData != nullptr;

	if (!bRayTracingEnabled)
	{
		if (!IsStreamedOut())
		{
			EnumAddFlags(GeometryState, EGeometryStateFlags::Valid);
			SetRequiresBuild(!bWithOfflineData && InBuildPriority == ERTAccelerationStructureBuildPriority::Skip);
		}

		EnumAddFlags(GeometryState, EGeometryStateFlags::Evicted);
		return;
	}

	// Streamed out geometries stay in invalid state with a null placeholder RHI object until they are streamed in (see InitRHIForStreaming).
	// Null geometries own no acceleration structure memory and have nothing to build.
	if (IsStreamedOut())
	{
		RayTracingGeometryRHI = RHICmdList.CreateRayTracingGeometry(FRayTracingGeometryInitializer::CreateNull(Initializer.DebugName, Initializer.OwnerName));
		return;
	}

	EnumAddFlags(GeometryState, EGeometryStateFlags::Valid);

	RayTracingGeometryRHI = RHICmdList.CreateRayTracingGeometry(Initializer);

	if (RayTracingGeometryRHI)
	{
		SizeInfo = RayTracingGeometryRHI->GetSizeInfo();
	}

	if (!bWithOfflineData)
	{
		if (InBuildPriority == ERTAccelerationStructureBuildPriority::Skip)
		{
			SetRequiresBuild(true);
		}
		else if (RayTracingGeometryRHI)
		{
			GRayTracingGeometryManager->RequestBuildAccelerationStructure(this, InBuildPriority);
		}
	}
	else if (RayTracingGeometryRHI && RayTracingGeometryRHI->IsCompressed() && !Initializer.bTemplate)
	{
		GRayTracingGeometryManager->RequestBuildAccelerationStructure(this, InBuildPriority);
	}
}

bool FRayTracingGeometry::IsValid() const
{
	// can't check IsInitialized() because current implementation of hair ray tracing support doesn't initialize resource
	//check(IsInitialized());

	const bool bIsValid = EnumHasAllFlags(GeometryState, EGeometryStateFlags::Valid);

	if (bIsValid)
	{
		checkf(Initializer.TotalPrimitiveCount > 0, TEXT("Valid RayTracingGeometry (%s) must have non-zero primitive count."), *Initializer.DebugName.ToString());
		checkf(RayTracingGeometryRHI != nullptr || EnumHasAllFlags(GeometryState, EGeometryStateFlags::Evicted), TEXT("Valid RayTracingGeometry (%s) must have valid RHI object or evicted flag set"), *Initializer.DebugName.ToString());
	}

	return bIsValid;
}

bool FRayTracingGeometry::IsEvicted() const
{
	// can't check IsInitialized() because current implementation of hair ray tracing support doesn't initialize resource
	//check(IsInitialized());

	const bool bIsEvicted = EnumHasAllFlags(GeometryState, EGeometryStateFlags::Evicted);

	if (bIsEvicted)
	{
		checkf(RayTracingGeometryRHI == nullptr, TEXT("Evicted RayTracingGeometry (%s) cannot have valid RHI object."), *Initializer.DebugName.ToString());
	}

	return bIsEvicted;
}

void FRayTracingGeometry::InitRHI(FRHICommandListBase& RHICmdList)
{
	if (!IsRayTracingAllowed())
		return;

	ERTAccelerationStructureBuildPriority BuildPriority = (IsStreamedOut() || Initializer.bTemplate)
		? ERTAccelerationStructureBuildPriority::Skip
		: ERTAccelerationStructureBuildPriority::Normal;
	CreateRayTracingGeometry(RHICmdList, BuildPriority);
}

void FRayTracingGeometry::ReleaseRHI()
{
	RemoveBuildRequest();
	RayTracingGeometryRHI.SafeRelease();
	SizeInfo = {};
	GeometryState = EGeometryStateFlags::Invalid;

	GRayTracingGeometryManager->RefreshRegisteredGeometry(RayTracingGeometryHandle);
}

void FRayTracingGeometry::RemoveBuildRequest()
{
	if (HasPendingBuildRequest())
	{
		GRayTracingGeometryManager->RemoveBuildRequest(RayTracingBuildRequestIndex);
	}
}

void FRayTracingGeometry::InitResource(FRHICommandListBase& RHICmdList)
{
	ensureMsgf(IsRayTracingAllowed(), TEXT("FRayTracingGeometry (%s) should only be initialized when Ray Tracing is allowed."), *Initializer.DebugName.ToString());

	FRenderResource::InitResource(RHICmdList);

	if (RayTracingGeometryHandle.IsNull())
	{
		RayTracingGeometryHandle = GRayTracingGeometryManager->RegisterRayTracingGeometry(this);
	}
}

void FRayTracingGeometry::ReleaseResource()
{
	ensureMsgf(IsRayTracingAllowed() || !IsInitialized(), TEXT("FRayTracingGeometry (%s) should only be initialized when Ray Tracing is allowed."), *Initializer.DebugName.ToString());

	if (!RayTracingGeometryHandle.IsNull())
	{
		GRayTracingGeometryManager->ReleaseRayTracingGeometryHandle(RayTracingGeometryHandle);
		RayTracingGeometryHandle = {};
	}

	FRenderResource::ReleaseResource();

	// Release any resource references held by the initializer.
	// This includes index and vertex buffers used for building the BLAS.
	Initializer = FRayTracingGeometryInitializer{};
	StreamingState = EStreamingState::NotStreamable;
}

bool FRayTracingGeometry::HasPendingBuildRequest() const
{
	const bool bHasPendingBuildRequest = !RayTracingBuildRequestIndex.IsNull();

	if (bHasPendingBuildRequest)
	{
		ensureMsgf(IsValid() && !IsEvicted(), TEXT("RayTracingGeometry (%s) with pending build request must be valid and not evicted."), *Initializer.DebugName.ToString());
	}

	return bHasPendingBuildRequest;
}

void FRayTracingGeometry::BoostBuildPriority(float InBoostValue) const
{
	checkf(HasPendingBuildRequest(), TEXT("RayTracingGeometry (%s) must have pending build request"), *Initializer.DebugName.ToString());
	GRayTracingGeometryManager->BoostPriority(RayTracingBuildRequestIndex, InBoostValue);
}

#endif // RHI_RAYTRACING

PRAGMA_ENABLE_DEPRECATION_WARNINGS
