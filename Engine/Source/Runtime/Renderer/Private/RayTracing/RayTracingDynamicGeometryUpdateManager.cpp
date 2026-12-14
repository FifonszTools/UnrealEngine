// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RayTracingDynamicGeometryUpdateManager.h"
#include "RayTracing/RayTracingDynamicGeometryUpdateOrder.h"
#include "MeshMaterialShader.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "ScenePrivate.h"
#include "RayTracingInstance.h"
#include "RayTracingGeometry.h"
#include "RenderGraphBuilder.h"
#include "PSOPrecacheMaterial.h"
#include "PSOPrecacheValidation.h"
#include "Rendering/RayTracingGeometryManager.h"
#include "UnrealEngine.h"
#include "RayTracing/RaytracingOptions.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "Algo/StableSort.h"
#include "RHIRayTracing.h"

namespace UE::RayTracing::DynamicGeometry
{
	bool IsUpdatedBefore(const FUpdateRank& A, const FUpdateRank& B, bool bPriorityBased)
	{
		if (bPriorityBased)
		{
			return A.Priority < B.Priority;
		}

		if (A.LastUpdatedFrame == B.LastUpdatedFrame)
		{
			return A.NumUpdatesSinceLastBuild > B.NumUpdatesSinceLastBuild;
		}

		return A.LastUpdatedFrame < B.LastUpdatedFrame;
	}

	void MergeRefitOrder(TConstArrayView<FUpdateRank> Internal, TConstArrayView<FUpdateRank> External, bool bPriorityBased, TArray<FMergedUpdate, SceneRenderingAllocator>& OutOrder)
	{
		OutOrder.Reset(Internal.Num() + External.Num());

		TArray<int32, SceneRenderingAllocator> ExternalOrder;
		ExternalOrder.SetNumUninitialized(External.Num());

		for (int32 Index = 0; Index < External.Num(); ++Index)
		{
			ExternalOrder[Index] = Index;
		}

		Algo::StableSort(ExternalOrder, [External, bPriorityBased](int32 A, int32 B)
		{
			return IsUpdatedBefore(External[A], External[B], bPriorityBased);
		});

		int32 InternalIndex = 0;
		int32 ExternalCursor = 0;

		while (InternalIndex < Internal.Num() || ExternalCursor < ExternalOrder.Num())
		{
			// Ties go to internal requests.
			const bool bTakeExternal = ExternalCursor < ExternalOrder.Num()
				&& (InternalIndex == Internal.Num() || IsUpdatedBefore(External[ExternalOrder[ExternalCursor]], Internal[InternalIndex], bPriorityBased));

			if (bTakeExternal)
			{
				OutOrder.Add({ ExternalOrder[ExternalCursor++], true });
			}
			else
			{
				OutOrder.Add({ InternalIndex++, false });
			}
		}
	}
}

#if RHI_RAYTRACING

#include "Materials/MaterialRenderProxy.h"

DECLARE_LOG_CATEGORY_CLASS(LogRayTracingDynamicGeometryManager, Log, All);

DECLARE_GPU_STAT(RayTracingDynamicGeometry);

DECLARE_DWORD_COUNTER_STAT(TEXT("Ray tracing dynamic build primitives"), STAT_RayTracingDynamicBuildPrimitives, STATGROUP_SceneRendering);
DECLARE_DWORD_COUNTER_STAT(TEXT("Ray tracing dynamic update primitives"), STAT_RayTracingDynamicUpdatePrimitives, STATGROUP_SceneRendering);
DECLARE_DWORD_COUNTER_STAT(TEXT("Ray tracing dynamic skipped primitives"), STAT_RayTracingDynamicSkippedPrimitives, STATGROUP_SceneRendering);
DECLARE_DWORD_COUNTER_STAT(TEXT("Ray tracing dynamic feedback skipped primitives"), STAT_RayTracingDynamicFeedbackSkippedPrimitives, STATGROUP_SceneRendering);
DECLARE_MEMORY_STAT(TEXT("Ray tracing dynamic shared vertex buffer memory"), STAT_RayTracingDynamicSharedVertexBufferMemory, STATGROUP_SceneRendering);

CSV_DEFINE_CATEGORY(RayTracing, true);

static int32 GRTDynGeomSharedVertexBufferSizeInMB = 4;
static FAutoConsoleVariableRef CVarRTDynGeomSharedVertexBufferSizeInMB(
	TEXT("r.RayTracing.DynamicGeometry.SharedVertexBufferSizeInMB"),
	GRTDynGeomSharedVertexBufferSizeInMB,
	TEXT("Size of the a single shared vertex buffer used during the BLAS update of dynamic geometries (default 4MB)"),
	ECVF_RenderThreadSafe
);

static int32 GRTDynGeomSharedVertexBufferGarbageCollectLatency = 30;
static FAutoConsoleVariableRef CVarRTDynGeomSharedVertexBufferGarbageCollectLatency(
	TEXT("r.RayTracing.DynamicGeometry.SharedVertexBufferGarbageCollectLatency"),
	GRTDynGeomSharedVertexBufferGarbageCollectLatency,
	TEXT("Amount of update cycles before a heap is deleted when not used (default 30)."),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<int32> CVarRTDynGeomMaxUpdatePrimitivesPerFrame(
	TEXT("r.RayTracing.DynamicGeometry.MaxUpdatePrimitivesPerFrame"),
	-1,
	TEXT("Sets the dynamic ray tracing acceleration structure build budget in terms of maximum number of updated triangles per frame (<= 0 then disabled and all acceleration structures are updated - default)"),
	ECVF_RenderThreadSafe | ECVF_Scalability
);

static TAutoConsoleVariable<int32> CVarRTDynGeomForceBuildMaxUpdatePrimitivesPerFrame(
	TEXT("r.RayTracing.DynamicGeometry.ForceBuild.MaxPrimitivesPerFrame"),
	0,
	TEXT("Sets the dynamic ray tracing acceleration structure build budget in terms of maximum number of triangles that are rebuild per frame (default 0)"),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<int32> CVarRTDynGeomForceBuildMinUpdatesSinceLastBuild(
	TEXT("r.RayTracing.DynamicGeometry.ForceBuild.MinUpdatesSinceLastBuild"),
	-1,
	TEXT("Sets minimum number of updates before the dynamic geometry acceleration structure will be considered for rebuild (default INT_MAX)"),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<int32> CVarRTDynGeomPriorityBasedUpdate(
	TEXT("r.RayTracing.DynamicGeometry.PriorityBasedUpdate"),
	0,
	TEXT("Whether dynamic geometry should be update based on priority."),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<int32> CVarRTDynGeomPriorityBasedUpdateMaxFramesSinceLastUpdate(
	TEXT("r.RayTracing.DynamicGeometry.PriorityBasedUpdate.MaxFramesSinceLastUpdate"),
	60,
	TEXT("Sets the maximum number of frames since the last update after which it is assigned the highest update priority."),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<float> CVarRTDynGeomPriorityBasedUpdateLastUpdateWeight(
	TEXT("r.RayTracing.DynamicGeometry.PriorityBasedUpdate.LastUpdateWeight"),
	0.01f,
	TEXT("Sets how time (frames since last update) affects the overall geometry priority weight (value between 0.0 - 1.0)."),
	ECVF_RenderThreadSafe
);

// Lower value means higher priority - max priority is 0.0.
float CalculatePriority(const FSceneView* View,	const FPrimitiveSceneProxy* PrimitiveSceneProxy, const FRayTracingDynamicGeometryUpdateParams& UpdateParams)
{
	const float MaxDistance = GetRayTracingCullingRadius();
	const float InvMaxDistanceSq = 1.0f / (MaxDistance * MaxDistance);
	const FBoxSphereBounds& ProxyBounds = PrimitiveSceneProxy->GetBounds();

	const float InvMaxAge = 1.0f / float(CVarRTDynGeomPriorityBasedUpdateMaxFramesSinceLastUpdate.GetValueOnRenderThread());

	const float Distance = ProxyBounds.ComputeSquaredDistanceFromBoxToPoint(View->ViewMatrices.GetViewOrigin());
	const float Age = GFrameCounterRenderThread - UpdateParams.Geometry->LastUpdatedFrame;

	const float DistancePriority = FMath::Clamp(Distance * InvMaxDistanceSq, 0.0f, 1.0f);
	const float AgePriority = 1.0f - FMath::Clamp(Age * InvMaxAge, 0.0f, 1.0f);

	const float AgeWeight = FMath::Clamp(CVarRTDynGeomPriorityBasedUpdateLastUpdateWeight.GetValueOnRenderThread(), 0.0f, 1.0f);
	float Priority = AgeWeight * AgePriority + (1.0f - AgeWeight) * DistancePriority;

	const bool bInFrustum = View->GetCullingFrustum().IntersectBox(ProxyBounds.Origin, ProxyBounds.BoxExtent);
	if (bInFrustum)
	{
		Priority *= 0.5;
	}
	return FMath::Clamp(Priority, 0.0f, 1.0f);
}

class FRayTracingDynamicGeometryConverterCS : public FMeshMaterialShader
{
	DECLARE_SHADER_TYPE(FRayTracingDynamicGeometryConverterCS, MeshMaterial);

	class FVertexMask : SHADER_PERMUTATION_BOOL("USE_VERTEX_MASK");

	using FPermutationDomain = TShaderPermutationDomain<FVertexMask>;

public:
	FRayTracingDynamicGeometryConverterCS(const FMeshMaterialShaderType::CompiledShaderInitializerType& Initializer)
		: FMeshMaterialShader(Initializer)
	{
		PassUniformBuffer.Bind(Initializer.ParameterMap, FSceneTextureUniformParameters::FTypeInfo::GetStructMetadata()->GetShaderVariableName());

		RWVertexPositions.Bind(Initializer.ParameterMap, TEXT("RWVertexPositions"));
		UsingIndirectDraw.Bind(Initializer.ParameterMap, TEXT("UsingIndirectDraw"));
		NumVertices.Bind(Initializer.ParameterMap, TEXT("NumVertices"));
		MaxNumThreads.Bind(Initializer.ParameterMap, TEXT("MaxNumThreads"));
		MinVertexIndex.Bind(Initializer.ParameterMap, TEXT("MinVertexIndex"));
		PrimitiveId.Bind(Initializer.ParameterMap, TEXT("PrimitiveId"));
		OutputVertexBaseIndex.Bind(Initializer.ParameterMap, TEXT("OutputVertexBaseIndex"));
		bApplyWorldPositionOffset.Bind(Initializer.ParameterMap, TEXT("bApplyWorldPositionOffset"));
		InstanceId.Bind(Initializer.ParameterMap, TEXT("InstanceId"));
		WorldToInstance.Bind(Initializer.ParameterMap, TEXT("WorldToInstance"));
		IndexBuffer.Bind(Initializer.ParameterMap, TEXT("IndexBuffer"));
		IndexBufferOffset.Bind(Initializer.ParameterMap, TEXT("IndexBufferOffset"));
	}

	FRayTracingDynamicGeometryConverterCS() = default;

	static bool ShouldCompilePermutation(const FMeshMaterialShaderPermutationParameters& Parameters)
	{
		const FPermutationDomain PermutationVector(Parameters.PermutationId);

		if (!RHISupportsManualVertexFetch(Parameters.Platform))
		{
			return false;
		}

		if (!IsRayTracingEnabledForProject(Parameters.Platform))
		{
			return false;
		}

		if (!Parameters.VertexFactoryType->SupportsRayTracingDynamicGeometry())
		{
			return false;
		}

		if (PermutationVector.Get<FVertexMask>())
		{
			return Parameters.MaterialParameters.BlendMode == BLEND_Masked;
		}
		
		return true;
	}

	static void ModifyCompilationEnvironment(const FMaterialShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		OutEnvironment.SetDefine(TEXT("SCENE_TEXTURES_DISABLED"), 1);
		OutEnvironment.SetDefine(TEXT("RAYTRACING_DYNAMIC_GEOMETRY_CONVERTER"), 1);
	}

	void GetShaderBindings(
		const FRenderSceneInterface* Scene,
		ERHIFeatureLevel::Type FeatureLevel,
		const FPrimitiveSceneProxy* PrimitiveSceneProxy,
		const FMaterialRenderProxy& MaterialRenderProxy,
		const FMaterial& Material,
		const FMeshMaterialShaderElementData& ShaderElementData,
		FMeshDrawSingleShaderBindings& ShaderBindings) const
	{
		FMeshMaterialShader::GetShaderBindings(Scene, FeatureLevel, PrimitiveSceneProxy, MaterialRenderProxy, Material, ShaderElementData, ShaderBindings);
	}

	void GetElementShaderBindings(
		const FShaderMapPointerTable& PointerTable,
		const FRenderSceneInterface* Scene,
		const FSceneView* ViewIfDynamicMeshCommand,
		const FVertexFactory* VertexFactory,
		const EVertexInputStreamType InputStreamType,
		ERHIFeatureLevel::Type FeatureLevel,
		const FPrimitiveSceneProxy* PrimitiveSceneProxy,
		const FMeshBatch& MeshBatch, 
		const FMeshBatchElement& BatchElement,
		const FMeshMaterialShaderElementData& ShaderElementData,
		FMeshDrawSingleShaderBindings& ShaderBindings,
		FVertexInputStreamArray& VertexStreams) const
	{
		FMeshMaterialShader::GetElementShaderBindings(PointerTable, Scene, ViewIfDynamicMeshCommand, VertexFactory, InputStreamType, FeatureLevel, PrimitiveSceneProxy, MeshBatch, BatchElement, ShaderElementData, ShaderBindings, VertexStreams);
	}

	LAYOUT_FIELD(FShaderResourceParameter, RWVertexPositions);
	LAYOUT_FIELD(FShaderParameter, UsingIndirectDraw);
	LAYOUT_FIELD(FShaderParameter, MaxNumThreads);
	LAYOUT_FIELD(FShaderParameter, NumVertices);
	LAYOUT_FIELD(FShaderParameter, MinVertexIndex);
	LAYOUT_FIELD(FShaderParameter, PrimitiveId);
	LAYOUT_FIELD(FShaderParameter, bApplyWorldPositionOffset);
	LAYOUT_FIELD(FShaderParameter, OutputVertexBaseIndex);
	LAYOUT_FIELD(FShaderParameter, InstanceId);
	LAYOUT_FIELD(FShaderParameter, WorldToInstance);
	LAYOUT_FIELD(FShaderResourceParameter, IndexBuffer);
	LAYOUT_FIELD(FShaderParameter, IndexBufferOffset);
};

IMPLEMENT_MATERIAL_SHADER_TYPE(, FRayTracingDynamicGeometryConverterCS, TEXT("/Engine/Private/RayTracing/RayTracingDynamicMesh.usf"), TEXT("RayTracingDynamicGeometryConverterCS"), SF_Compute);

static const TCHAR* RayTracingDynamicGeometryPSOCollectorName = TEXT("RayTracingDynamicGeometry");

class FRayTracingDynamicGeometryPSOCollector : public IPSOCollector
{
public:
	FRayTracingDynamicGeometryPSOCollector(ERHIFeatureLevel::Type InFeatureLevel) : 
		IPSOCollector(FPSOCollectorCreateManager::GetIndex(GetFeatureLevelShadingPath(InFeatureLevel), RayTracingDynamicGeometryPSOCollectorName)),
		FeatureLevel(InFeatureLevel)
	{
	}

	virtual void CollectPSOInitializers(
		const FSceneTexturesConfig& SceneTexturesConfig,
		const FMaterial& Material,
		const FPSOPrecacheVertexFactoryData& VertexFactoryData,
		const FPSOPrecacheParams& PreCacheParams,
		TArray<FPSOPrecacheData>& PSOInitializers
	) override final;

private:

	ERHIFeatureLevel::Type FeatureLevel;
};


void FRayTracingDynamicGeometryPSOCollector::CollectPSOInitializers(
	const FSceneTexturesConfig& SceneTexturesConfig,
	const FMaterial& Material,
	const FPSOPrecacheVertexFactoryData& VertexFactoryData,
	const FPSOPrecacheParams& PreCacheParams,
	TArray<FPSOPrecacheData>& PSOInitializers
)
{
	// Check if RT dynamic geometry update is needed or not for this component
	if (!PreCacheParams.bRequireRTDynamicGeometryUpdate)
	{
		return;
	}
		
	if (!VertexFactoryData.VertexFactoryType->SupportsRayTracingDynamicGeometry())
	{
		return;
	}

	TShaderRef<FRayTracingDynamicGeometryConverterCS> Shader;
	auto GetShader = [&](bool bMasked)
	{
		FRayTracingDynamicGeometryConverterCS::FPermutationDomain PermutationVectorCS;
		PermutationVectorCS.Set<FRayTracingDynamicGeometryConverterCS::FVertexMask>(bMasked);

		FMaterialShaderTypes ShaderTypes;
		ShaderTypes.AddShaderType<FRayTracingDynamicGeometryConverterCS>(PermutationVectorCS.ToDimensionValueId());

		FMaterialShaders MaterialShaders;
		if (!Material.TryGetShaders(ShaderTypes, VertexFactoryData.VertexFactoryType, MaterialShaders))
		{
			return false;
		}

		if (!MaterialShaders.TryGetShader(SF_Compute, Shader))
		{
			return false;
		}

		return true;
	};

	// Try with masked setup and otherwise fallback to reverse
	const bool bAlphaMasked = Material.IsMasked() && !PreCacheParams.bIgnoreMaskMaterial;
	if (!GetShader(bAlphaMasked))
	{
		GetShader(!bAlphaMasked);
	}

	if (!Shader.IsValid())
	{
		return;
	}

	FPSOPrecacheData RTPrecacheData;
	RTPrecacheData.Type = FPSOPrecacheData::EType::Compute;
	if (RTPrecacheData.SetComputeShader(Shader))
	{
#if PSO_PRECACHING_VALIDATE
		RTPrecacheData.ResourceName = Material.GetAssetName();
		RTPrecacheData.PSOCollectorIndex = PSOCollectorIndex;
		RTPrecacheData.VertexFactoryType = VertexFactoryData.VertexFactoryType;
#endif // PSO_PRECACHING_VALIDATE
		PSOInitializers.Add(MoveTemp(RTPrecacheData));
	}
}

IPSOCollector* CreateRayTracingDynamicGeometryPSOCollector(ERHIFeatureLevel::Type FeatureLevel)
{
	// check if raytracing is runtime enabled
	static IConsoleVariable* CVarRayTracingEnable = IConsoleManager::Get().FindConsoleVariable(TEXT("r.RayTracing.Enable"));
	return (CVarRayTracingEnable->GetInt() != 0) ? new FRayTracingDynamicGeometryPSOCollector(FeatureLevel) : nullptr;
}
FRegisterPSOCollectorCreateFunction RegisterRayTracingDynamicGeometryPSOCollector(&CreateRayTracingDynamicGeometryPSOCollector, EShadingPath::Deferred, RayTracingDynamicGeometryPSOCollectorName);

struct FMeshComputeDispatchCommand
{
	FMeshDrawShaderBindings ShaderBindings;
	TShaderRef<FRayTracingDynamicGeometryConverterCS> MaterialShader;

	uint32 NumThreads;
	uint32 NumCPUVertices;
	FRWBuffer* TargetBuffer;
	FUnorderedAccessViewRHIRef TargetUAV;

#if WANTS_DRAW_MESH_EVENTS
	FDebugName GeometryDebugName;
	uint32 MinVertexIndex;
	bool bApplyWorldPositionOffset;
#endif 
};

FRayTracingDynamicGeometryUpdateManager::FRayTracingDynamicGeometryUpdateManager() 
{
}

FRayTracingDynamicGeometryUpdateManager::~FRayTracingDynamicGeometryUpdateManager()
{
	for (FSharedBuffer* Buffer : VertexPositionBuffers)
	{
		delete Buffer;
	}
	VertexPositionBuffers.Empty();
}

void FRayTracingDynamicGeometryUpdateManager::Clear()
{
	DispatchCommandsPerView = {};
	InstancedViewUniformBuffers = {};

	BuildParams = nullptr;
	BuildScratchSizes = nullptr;

	// Clear working arrays - keep max size allocated
	BuildRequests.Empty(BuildRequests.Max());
	UpdateRequests.Empty(UpdateRequests.Max());

	for (FExternalUpdater& External : ExternalUpdaters)
	{
		External.Builds.Reset();
		External.Refits.Reset();
		External.GrantedRefits.Reset();
		External.GrantedRefitModes.Reset();
	}

	ScratchBufferSize = 0;
}

int64 FRayTracingDynamicGeometryUpdateManager::BeginUpdate()
{
	check(DispatchCommandsPerView.IsEmpty());
	check(InstancedViewUniformBuffers.IsEmpty());
	check(BuildParams == nullptr);
	check(BuildScratchSizes == nullptr);
	check(ReferencedUniformBuffers.IsEmpty());
	check(BuildRequests.IsEmpty());
	check(UpdateRequests.IsEmpty());
	check(!HasExternalRequests());

	// Garbage collect unused buffers for n generations (never GC pinned buffers).
	for (int32 BufferIndex = 0; BufferIndex < VertexPositionBuffers.Num(); ++BufferIndex)
	{
		FSharedBuffer* Buffer = VertexPositionBuffers[BufferIndex];

		if (!Buffer->bPinned && Buffer->LastUsedGenerationID + GRTDynGeomSharedVertexBufferGarbageCollectLatency <= SharedBufferGenerationID)
		{
			VertexPositionBuffers.RemoveAtSwap(BufferIndex);
			delete Buffer;
			BufferIndex--;
		}
	}

	// Increment generation ID used for validation
	SharedBufferGenerationID++;

	return SharedBufferGenerationID;
}

void FRayTracingDynamicGeometryUpdateManager::RegisterExternalUpdater(const TSharedRef<IRayTracingExternalGeometryUpdater>& Updater)
{
	check(IsInRenderingThread());

	// The new updater may reuse a destroyed one's address.
	ExternalUpdaters.RemoveAll([](const FExternalUpdater& External) { return !External.Updater.IsValid(); });
	check(!ExternalUpdaters.ContainsByPredicate([&Updater](const FExternalUpdater& External) { return External.Updater.HasSameObject(&Updater.Get()); }));
	ExternalUpdaters.AddDefaulted_GetRef().Updater = Updater;
}

void FRayTracingDynamicGeometryUpdateManager::GatherExternalRequests()
{
	ExternalUpdaters.RemoveAll([](const FExternalUpdater& External) { return !External.Updater.IsValid(); });

	for (FExternalUpdater& External : ExternalUpdaters)
	{
		check(External.Builds.IsEmpty() && External.Refits.IsEmpty());
		External.PinnedUpdater = External.Updater.Pin();

		if (External.PinnedUpdater)
		{
			External.PinnedUpdater->GetRequests(External.Builds, External.Refits);
		}

		// ScheduleUpdates can return without an update pass.
		if (External.Builds.IsEmpty() && External.Refits.IsEmpty())
		{
			External.PinnedUpdater.Reset();
		}
	}
}

bool FRayTracingDynamicGeometryUpdateManager::HasExternalRequests() const
{
	return ExternalUpdaters.ContainsByPredicate([](const FExternalUpdater& External)
	{
		return !External.Builds.IsEmpty() || !External.Refits.IsEmpty();
	});
}

FRayTracingDynamicGeometryUpdateManager::FSharedBuffer* FRayTracingDynamicGeometryUpdateManager::FindVertexPositionBuffer(FRHIBuffer* Buffer) const
{
	// TODO: could replace with map if this becomes a bottleneck

	for (FSharedBuffer* VertexPositionBuffer : VertexPositionBuffers)
	{
		if (VertexPositionBuffer->RWBuffer.Buffer == Buffer)
		{
			return VertexPositionBuffer;
		}
	}

	return nullptr;
}

bool FRayTracingDynamicGeometryUpdateManager::PinSharedBuffer(FRayTracingGeometry& Geometry)
{
	// Only pin if the geometry's shared buffer data is from last frame (still valid).
	// If the geometry has been absent for multiple frames, the data has been overwritten so there's nothing to preserve.
	if (Geometry.DynamicGeometrySharedBufferGenerationID != SharedBufferGenerationID - 1)
	{
		return false;
	}

	const TArray<FRayTracingGeometrySegment>& Segments = Geometry.GetInitializer().Segments;
	if (Segments.Num() > 0 && Segments[0].VertexBuffer != nullptr)
	{
#if DO_CHECK
		for (const FRayTracingGeometrySegment& Segment : Segments)
		{
			checkf(Segment.VertexBuffer == Segments[0].VertexBuffer, TEXT("All segments are expected to use the same shared vertex buffer."));
		}
#endif

		FSharedBuffer* PinnedBuffer = FindVertexPositionBuffer(Segments[0].VertexBuffer);
		if (PinnedBuffer)
		{
			PinnedBuffer->bPinned = true;
			PinnedBuffer->LastUsedGenerationID = SharedBufferGenerationID;
			Geometry.DynamicGeometrySharedBufferGenerationID = SharedBufferGenerationID;
			return true;
		}
	}

	return false;
}

PRAGMA_DISABLE_DEPRECATION_WARNINGS
// TODO: Shouldn't directly modify FRayTracingGeometry initializer

void FRayTracingDynamicGeometryUpdateManager::AddDynamicGeometryToUpdate(
	FRHICommandListBase& RHICmdList,
	const FScene* Scene,
	const FSceneView* View,
	const FPrimitiveSceneProxy* PrimitiveSceneProxy,
	FRayTracingDynamicGeometryUpdateParams UpdateParams,
	uint32 PrimitiveId
)
{
	// Keep View and InstancedView UB alive until EndUpdate()
	ReferencedUniformBuffers.Add(View->ViewUniformBuffer);
	ReferencedUniformBuffers.Add(View->GetInstancedViewUniformBuffer());

	DispatchCommandsPerView.FindOrAdd(View->ViewUniformBuffer, nullptr);
	InstancedViewUniformBuffers.FindOrAdd(View->ViewUniformBuffer, View->GetInstancedViewUniformBuffer());

	FRayTracingGeometry& Geometry = *UpdateParams.Geometry;
	check(Geometry.IsInitialized());

	if (UpdateParams.bAlphaMasked)
	{
		check(UpdateParams.IndexBuffer);
		check(!UpdateParams.bUsingIndirectDraw);

		UpdateParams.NumVertices = UpdateParams.NumTriangles * 3;
		UpdateParams.VertexBufferSize = UpdateParams.NumVertices * (uint32)sizeof(FVector3f);
	}

	bool bRecreateGeometry = false;

	if (!Geometry.IsValid() || Geometry.IsEvicted())
	{
		bRecreateGeometry = true;
	}

	// Primitive count or triangle count changed then setup the initializer and segment data again
	// TODO: Move this to higher level code since it only works with 1 segment. These "resizes" should be handled by the systems that request dynamic geometry updates.
	const bool bTotalPrimitiveCountChanges = Geometry.Initializer.TotalPrimitiveCount != UpdateParams.NumTriangles;
	const bool bVertexCountChanges = Geometry.Initializer.Segments.Num() == 1 ? Geometry.Initializer.Segments[0].MaxVertices != UpdateParams.NumVertices : false;
	if ((bTotalPrimitiveCountChanges || bVertexCountChanges) && UpdateParams.NumTriangles > 0)
	{
		checkf(Geometry.Initializer.Segments.Num() <= 1, TEXT("Dynamic ray tracing geometry '%s' has an unexpected number of segments."), *Geometry.Initializer.DebugName.ToString());
		Geometry.Initializer.TotalPrimitiveCount = UpdateParams.NumTriangles;
		Geometry.Initializer.Segments.Empty();
		FRayTracingGeometrySegment Segment;
		Segment.NumPrimitives = UpdateParams.NumTriangles;
		Segment.MaxVertices = UpdateParams.NumVertices;
		Geometry.Initializer.Segments.Add(Segment);
		bRecreateGeometry = true;
	}

	if (UpdateParams.bAlphaMasked)
	{
		Geometry.Initializer.IndexBuffer = nullptr;
	}

	FUpdateRequest UpdateRequest;
	UpdateRequest.Scene = Scene;
	UpdateRequest.View = View;
	UpdateRequest.PrimitiveSceneProxy = PrimitiveSceneProxy;
	UpdateRequest.UpdateParams = MoveTemp(UpdateParams);
	UpdateRequest.PrimitiveId = PrimitiveId;
	// recreating geometry is delayed until ScheduleUpdates since it needs VB to be assigned
	UpdateRequest.bRecreateGeometry = bRecreateGeometry;

	if (CVarRTDynGeomPriorityBasedUpdate.GetValueOnRenderThread())
	{
		UpdateRequest.Priority = CalculatePriority(View, PrimitiveSceneProxy, UpdateRequest.UpdateParams);
	}

	if (Geometry.GetRequiresBuild() || bRecreateGeometry)
	{
		BuildRequests.Add(MoveTemp(UpdateRequest));
	}
	else
	{
		UpdateRequests.Add(MoveTemp(UpdateRequest));
	}
}
PRAGMA_ENABLE_DEPRECATION_WARNINGS

FRWBuffer* FRayTracingDynamicGeometryUpdateManager::AllocateSharedBuffer(FRHICommandListBase& RHICmdList, uint32 VertexBufferSize, uint32& OutVertexBufferOffset)
{
	FSharedBuffer* VertexPositionBuffer = nullptr;
	for (FSharedBuffer* Buffer : VertexPositionBuffers)
	{
		// Don't allocate from pinned buffers - their data must be preserved for budget/visibility-skipped geometry
		if (Buffer->bPinned)
		{
			continue;
		}

		if (Buffer->RWBuffer.NumBytes >= (VertexBufferSize + Buffer->UsedSize))
		{
			VertexPositionBuffer = Buffer;
			break;
		}
	}

	// Allocate a new buffer?
	if (VertexPositionBuffer == nullptr)
	{
		VertexPositionBuffer = new FSharedBuffer;
		VertexPositionBuffers.Add(VertexPositionBuffer);

		static const uint32 VertexBufferCacheSize = GRTDynGeomSharedVertexBufferSizeInMB * 1024 * 1024;
		uint32 AllocationSize = FMath::Max(VertexBufferCacheSize, VertexBufferSize);

		VertexPositionBuffer->RWBuffer.Initialize(RHICmdList, TEXT("FRayTracingDynamicGeometryUpdateManager::RayTracingDynamicVertexBuffer"), sizeof(float), AllocationSize / sizeof(float), PF_R32_FLOAT, BUF_UnorderedAccess | BUF_ShaderResource);
		VertexPositionBuffer->UsedSize = 0;
	}

	// Update the last used generation ID
	VertexPositionBuffer->LastUsedGenerationID = SharedBufferGenerationID;

	// Get the offset and update used size
	OutVertexBufferOffset = VertexPositionBuffer->UsedSize;
	VertexPositionBuffer->UsedSize += VertexBufferSize;

	// Make sure vertex buffer offset is aligned to 16 (required for Raw SRV views)
	VertexPositionBuffer->UsedSize = Align(VertexPositionBuffer->UsedSize, RHI_RAW_VIEW_ALIGNMENT);

	return &VertexPositionBuffer->RWBuffer;
}

void FRayTracingDynamicGeometryUpdateManager::AddDispatchCommands(
	FRHICommandListBase& RHICmdList,
	const FScene* Scene, 
	const FSceneView* View, 
	const FPrimitiveSceneProxy* PrimitiveSceneProxy, 
	const FRayTracingDynamicGeometryUpdateParams& UpdateParams,
	uint32 PrimitiveId,
	FRWBuffer* RWBuffer,
	uint32 VertexBufferOffset,
	TArray<FMeshComputeDispatchCommand, SceneRenderingAllocator>& OutDispatchCommands)
{	
	const int32 PSOCollectorIndex = FPSOCollectorCreateManager::GetIndex(EShadingPath::Deferred, RayTracingDynamicGeometryPSOCollectorName);

	for (const FMeshBatch& MeshBatch : UpdateParams.GetMeshBatches())
	{
		if (!ensureMsgf(MeshBatch.VertexFactory->GetType()->SupportsRayTracingDynamicGeometry(),
		                TEXT("FRayTracingDynamicGeometryConverterCS doesn't support %s. Skipping rendering of %s.  This can happen when the skinning cache runs out of space and falls back to GPUSkinVertexFactory."),
		                MeshBatch.VertexFactory->GetType()->GetName(), *PrimitiveSceneProxy->GetOwnerName().ToString()))
		{
			continue;
		}

		const FMaterialRenderProxy* MaterialRenderProxyPtr = MeshBatch.MaterialRenderProxy;
		while (MaterialRenderProxyPtr)
		{
			const FMaterial* MaterialPtr = MaterialRenderProxyPtr->GetMaterialNoFallback(Scene->GetFeatureLevel());
			if (MaterialPtr && MaterialPtr->GetRenderingThreadShaderMap())
			{
				const FMaterial& Material = *MaterialPtr;
				const FMaterialRenderProxy& MaterialRenderProxy = *MaterialRenderProxyPtr;

				auto* MaterialInterface = Material.GetMaterialInterface();

				FMeshComputeDispatchCommand DispatchCmd;

				FRayTracingDynamicGeometryConverterCS::FPermutationDomain PermutationVectorCS;
				PermutationVectorCS.Set<FRayTracingDynamicGeometryConverterCS::FVertexMask>(UpdateParams.bAlphaMasked);

				FMaterialShaderTypes ShaderTypes;
				ShaderTypes.AddShaderType<FRayTracingDynamicGeometryConverterCS>(PermutationVectorCS.ToDimensionValueId());

				FMaterialShaders MaterialShaders;
				if (Material.TryGetShaders(ShaderTypes, MeshBatch.VertexFactory->GetType(), MaterialShaders))
				{
					TShaderRef<FRayTracingDynamicGeometryConverterCS> Shader;
					MaterialShaders.TryGetShader(SF_Compute, Shader);

					FMeshProcessorShaders MeshProcessorShaders;
					MeshProcessorShaders.ComputeShader = Shader;

					DispatchCmd.MaterialShader = Shader;
					FMeshDrawShaderBindings& ShaderBindings = DispatchCmd.ShaderBindings;
					ShaderBindings.Initialize(MeshProcessorShaders);

					FMeshMaterialShaderElementData ShaderElementData;
					ShaderElementData.InitializeMeshMaterialData(View, PrimitiveSceneProxy, MeshBatch, -1, false);

					FMeshDrawSingleShaderBindings SingleShaderBindings = ShaderBindings.GetSingleShaderBindings(SF_Compute);
					Shader->GetShaderBindings(Scene, Scene->GetFeatureLevel(), PrimitiveSceneProxy, MaterialRenderProxy, Material, ShaderElementData, SingleShaderBindings);

					FVertexInputStreamArray DummyArray;
					FMeshMaterialShader::GetElementShaderBindings(Shader, Scene, View, MeshBatch.VertexFactory, EVertexInputStreamType::Default, Scene->GetFeatureLevel(), PrimitiveSceneProxy, MeshBatch, MeshBatch.Elements[0], ShaderElementData, SingleShaderBindings, DummyArray);

					DispatchCmd.TargetBuffer = RWBuffer;
					DispatchCmd.TargetUAV = RWBuffer->UAV;

					// Setup the loose parameters directly on the binding
					uint32 OutputVertexBaseIndex = VertexBufferOffset / sizeof(float);
					uint32 MinVertexIndex = MeshBatch.Elements[0].MinVertexIndex;
					uint32 NumCPUVertices = UpdateParams.NumVertices;
					if (MeshBatch.Elements[0].MinVertexIndex < MeshBatch.Elements[0].MaxVertexIndex)
					{
						NumCPUVertices = 1 + MeshBatch.Elements[0].MaxVertexIndex - MeshBatch.Elements[0].MinVertexIndex;
					}

					const uint32 VertexBufferNumElements = UpdateParams.VertexBufferSize / sizeof(FVector3f) - MinVertexIndex;
					if (!ensureMsgf(NumCPUVertices <= VertexBufferNumElements,
					                TEXT("%s: Vertex buffer contains %d vertices, but RayTracingDynamicGeometryConverterCS dispatch command expects at least %d."),
					                *PrimitiveSceneProxy->GetOwnerName().ToString(), VertexBufferNumElements, NumCPUVertices))
					{
						NumCPUVertices = VertexBufferNumElements;
					}

					DispatchCmd.NumCPUVertices = NumCPUVertices;

					SingleShaderBindings.Add(Shader->UsingIndirectDraw, UpdateParams.bUsingIndirectDraw ? 1 : 0);
					SingleShaderBindings.Add(Shader->NumVertices, NumCPUVertices);
					SingleShaderBindings.Add(Shader->MinVertexIndex, MinVertexIndex);
					SingleShaderBindings.Add(Shader->PrimitiveId, PrimitiveId);
					SingleShaderBindings.Add(Shader->OutputVertexBaseIndex, OutputVertexBaseIndex);
					SingleShaderBindings.Add(Shader->bApplyWorldPositionOffset, UpdateParams.bApplyWorldPositionOffset ? 1 : 0);
					SingleShaderBindings.Add(Shader->InstanceId, UpdateParams.InstanceId);
					SingleShaderBindings.Add(Shader->WorldToInstance, UpdateParams.WorldToInstance);

					if (UpdateParams.bAlphaMasked)
					{
						FRHIBuffer* IndexBufferRHI = UpdateParams.IndexBuffer;

						const uint32 IndexStride = IndexBufferRHI->GetStride();
						const uint32 NumTriangles = UpdateParams.NumTriangles;
						const uint32 IndexBufferOffset = UpdateParams.Geometry->GetInitializer().IndexBufferOffset / IndexStride + MeshBatch.Elements[0].FirstIndex;

						SingleShaderBindings.Add(Shader->IndexBuffer,
							RHICmdList.CreateShaderResourceView(IndexBufferRHI,
								FRHIViewDesc::CreateBufferSRV()
								.SetType(FRHIViewDesc::EBufferType::Typed)
								.SetFormat(IndexStride == 4 ? PF_R32_UINT : PF_R16_UINT))
						);

						SingleShaderBindings.Add(Shader->MaxNumThreads, NumTriangles);
						SingleShaderBindings.Add(Shader->IndexBufferOffset, IndexBufferOffset);

						DispatchCmd.NumThreads = NumTriangles;
					}
					else
					{
						SingleShaderBindings.Add(Shader->MaxNumThreads, NumCPUVertices);
						SingleShaderBindings.Add(Shader->IndexBufferOffset, 0);

						DispatchCmd.NumThreads = UpdateParams.NumVertices;
					}				

				#if MESH_DRAW_COMMAND_DEBUG_DATA
					ShaderBindings.Finalize(&MeshProcessorShaders);
				#endif

				#if PSO_PRECACHING_VALIDATE
					FRHIComputeShader* ComputeShader = DispatchCmd.MaterialShader.GetComputeShader();
					if (ComputeShader != nullptr)
					{
						EPSOPrecacheResult PSOPrecacheResult = PipelineStateCache::CheckPipelineStateInCache(ComputeShader);
						PSOCollectorStats::CheckComputePipelineStateInCache(*ComputeShader, PSOPrecacheResult, &MaterialRenderProxy, PSOCollectorIndex);
					}
				#endif

#if WANTS_DRAW_MESH_EVENTS
					DispatchCmd.GeometryDebugName = UpdateParams.Geometry->GetInitializer().DebugName;
					DispatchCmd.MinVertexIndex = MinVertexIndex;
					DispatchCmd.bApplyWorldPositionOffset = UpdateParams.bApplyWorldPositionOffset;
#endif

					OutDispatchCommands.Add(DispatchCmd);

					break;
				}
			}

			MaterialRenderProxyPtr = MaterialRenderProxyPtr->GetFallback(Scene->GetFeatureLevel());
		}
	}
}

void FRayTracingDynamicGeometryUpdateManager::ClassifyRequests(const TSet<RayTracing::FGeometryHandle>* VisibleGeometries, bool bVertexBufferRequired)
{
	const uint32 MaxUpdatePrimitivesPerFrame = uint32(CVarRTDynGeomMaxUpdatePrimitivesPerFrame.GetValueOnRenderThread());
	const uint32 MaxForceBuildPrimitivesPerFrame = uint32(CVarRTDynGeomForceBuildMaxUpdatePrimitivesPerFrame.GetValueOnRenderThread());
	const uint32 MinUpdatesSinceLastBuild = uint32(CVarRTDynGeomForceBuildMinUpdatesSinceLastBuild.GetValueOnRenderThread());

	// Sort UpdateRequests for budget prioritization
	const bool bNeedsSorting = (int32(MaxUpdatePrimitivesPerFrame) != -1) || (MaxForceBuildPrimitivesPerFrame != 0);
	const bool bPriorityBased = CVarRTDynGeomPriorityBasedUpdate.GetValueOnRenderThread() != 0;

	// The only ranking rule; MergeRefitOrder relies on it.
	const auto GetRank = [](const FRayTracingGeometry& Geometry, float Priority)
	{
		return UE::RayTracing::DynamicGeometry::FUpdateRank{ Geometry.LastUpdatedFrame, Geometry.NumUpdatesSinceLastBuild, Priority };
	};

	if (bNeedsSorting)
	{
		// TODO: If moving FUpdateRequest turns out too be too slow, add indirection and sort indices instead.
		UpdateRequests.Sort([bPriorityBased, &GetRank](const FUpdateRequest& InLHS, const FUpdateRequest& InRHS)
			{
				return UE::RayTracing::DynamicGeometry::IsUpdatedBefore(GetRank(*InLHS.UpdateParams.Geometry, InLHS.Priority), GetRank(*InRHS.UpdateParams.Geometry, InRHS.Priority), bPriorityBased);
			});
	}

	// Classify each UpdateRequest as scheduled (build/update) or skipped based on budget and visibility.
	// When vertex buffers must survive past the BLAS build (SBT references them), skipped geometries
	// have their shared vertex buffers pinned to prevent reuse. This must happen before any new VB
	// allocations so that AllocateSharedBuffer() knows which buffers to avoid.

	uint32 NumUpdatedPrimitives = 0;
	uint32 NumFeedbackSkippedPrimitives = 0;
	uint32 NumForceBuildPrimitives = 0;
	bool bBudgetExhausted = false;

	// Only skips are recorded (builds are never skipped). If another request of the same geometry was scheduled, the debug view shows it as updated anyway.
	auto RecordDebugUpdateOutcome = [this](const FRayTracingGeometry* Geometry, EDebugUpdateOutcome Outcome)
	{
		if (bRecordDebugUpdateOutcomes)
		{
			DebugUpdateOutcomes.Add(Geometry, Outcome);
		}
	};

	auto ClassifyBuildMode = [&](FRayTracingGeometry* RayTracingGeometry) -> EAccelerationStructureBuildMode
		{
			const FRayTracingGeometryInitializer& GeometryInitializer = RayTracingGeometry->GetInitializer();
			const uint32 TotalPrimitiveCount = GeometryInitializer.TotalPrimitiveCount;

			if (MaxForceBuildPrimitivesPerFrame > 0 && RayTracingGeometry->NumUpdatesSinceLastBuild > MinUpdatesSinceLastBuild && NumForceBuildPrimitives <= MaxForceBuildPrimitivesPerFrame)
			{
				NumForceBuildPrimitives += TotalPrimitiveCount;
				return EAccelerationStructureBuildMode::Build;
			}
			else if (!GeometryInitializer.bAllowUpdate)
			{
				return EAccelerationStructureBuildMode::Build;
			}

			return EAccelerationStructureBuildMode::Update;
		};

	auto ClassifyUpdateRequest = [&](FUpdateRequest& UpdateRequest)
	{
		FRayTracingGeometry* RayTracingGeometry = UpdateRequest.UpdateParams.Geometry;
		const FRayTracingGeometryInitializer& GeometryInitializer = RayTracingGeometry->GetInitializer();
		const uint32 TotalPrimitiveCount = GeometryInitializer.TotalPrimitiveCount;

		UpdateRequest.bSkipped = false;
		bool bSkippedByFeedback = false;

		if (bBudgetExhausted)
		{
			UpdateRequest.bSkipped = true;
		}
		else if (VisibleGeometries && !VisibleGeometries->Contains(RayTracingGeometry->GetGeometryHandle()))
		{
			UpdateRequest.bSkipped = true;
			bSkippedByFeedback = true;
		}

		// If update will be skipped and the geometry uses shared vertex buffer then we need to pin the buffer to avoid vertex data being overwritten.
		// Only applies when the geometry actually uses shared buffers (no external buffer provided) 
		// AND MeshBatches is non-empty (compute shader will write vertex data into the shared buffer).
		// Geometries with their own buffer or with no dispatch work don't use shared buffers and can safely stay skipped.
		if (UpdateRequest.bSkipped && bVertexBufferRequired && UpdateRequest.UpdateParams.Buffer == nullptr && !UpdateRequest.UpdateParams.GetMeshBatches().IsEmpty())
		{
			// Try to pin the shared buffer to preserve its vertex data.
			// If pinning fails (geometry absent too long, buffer already recycled), force the update to be processed regardless of budget,
			// since there's no valid fallback data so the geometry would be invisible otherwise.
			if (!PinSharedBuffer(*RayTracingGeometry))
			{
				UpdateRequest.bSkipped = false;
			}
		}

		if (UpdateRequest.bSkipped)
		{
			INC_DWORD_STAT_BY(STAT_RayTracingDynamicSkippedPrimitives, TotalPrimitiveCount);

			if (bSkippedByFeedback)
			{
				NumFeedbackSkippedPrimitives += TotalPrimitiveCount;
			}

			RecordDebugUpdateOutcome(RayTracingGeometry, bSkippedByFeedback ? EDebugUpdateOutcome::SkippedByFeedback : EDebugUpdateOutcome::SkippedByBudget);
		}
		else
		{
			UpdateRequest.ScheduledBuildMode = ClassifyBuildMode(RayTracingGeometry);

			NumUpdatedPrimitives += TotalPrimitiveCount;

			if (!bBudgetExhausted && NumUpdatedPrimitives > MaxUpdatePrimitivesPerFrame)
			{
				bBudgetExhausted = true;
			}
		}
	};

	// No shared buffers to pin and no tracing feedback.
	auto ClassifyExternalRefit = [&](FExternalUpdater& External, const FRayTracingExternalUpdateRequest& Refit)
	{
		const uint32 TotalPrimitiveCount = Refit.Geometry->GetInitializer().TotalPrimitiveCount;

		if (bBudgetExhausted && !Refit.bIgnoresBudget)
		{
			INC_DWORD_STAT_BY(STAT_RayTracingDynamicSkippedPrimitives, TotalPrimitiveCount);
			RecordDebugUpdateOutcome(Refit.Geometry, EDebugUpdateOutcome::SkippedByBudget);
			return;
		}

		External.GrantedRefits.Add(Refit);
		External.GrantedRefitModes.Add(ClassifyBuildMode(Refit.Geometry));

		NumUpdatedPrimitives += TotalPrimitiveCount;

		if (NumUpdatedPrimitives > MaxUpdatePrimitivesPerFrame)
		{
			bBudgetExhausted = true;
		}
	};

	TArray<TPair<int32, int32>, SceneRenderingAllocator> ExternalRefits;

	for (int32 RequestsIndex = 0; RequestsIndex < ExternalUpdaters.Num(); ++RequestsIndex)
	{
		for (int32 RefitIndex = 0; RefitIndex < ExternalUpdaters[RequestsIndex].Refits.Num(); ++RefitIndex)
		{
			ExternalRefits.Emplace(RequestsIndex, RefitIndex);
		}
	}

	// Without a budget or force build limit the order doesn't matter.
	if (!bNeedsSorting || ExternalRefits.IsEmpty())
	{
		for (FUpdateRequest& UpdateRequest : UpdateRequests)
		{
			ClassifyUpdateRequest(UpdateRequest);
		}

		for (const TPair<int32, int32>& ExternalRefit : ExternalRefits)
		{
			FExternalUpdater& External = ExternalUpdaters[ExternalRefit.Key];
			ClassifyExternalRefit(External, External.Refits[ExternalRefit.Value]);
		}
	}
	else
	{
		using namespace UE::RayTracing::DynamicGeometry;

		TArray<FUpdateRank, SceneRenderingAllocator> InternalRanks;
		InternalRanks.Reserve(UpdateRequests.Num());

		for (const FUpdateRequest& UpdateRequest : UpdateRequests)
		{
			InternalRanks.Add(GetRank(*UpdateRequest.UpdateParams.Geometry, UpdateRequest.Priority));
		}

		TArray<FUpdateRank, SceneRenderingAllocator> ExternalRanks;
		ExternalRanks.Reserve(ExternalRefits.Num());

		for (const TPair<int32, int32>& ExternalRefit : ExternalRefits)
		{
			const FRayTracingExternalUpdateRequest& Refit = ExternalUpdaters[ExternalRefit.Key].Refits[ExternalRefit.Value];
			ExternalRanks.Add(GetRank(*Refit.Geometry, Refit.Priority));
		}

		TArray<FMergedUpdate, SceneRenderingAllocator> Order;
		MergeRefitOrder(InternalRanks, ExternalRanks, bPriorityBased, Order);

		for (const FMergedUpdate& Step : Order)
		{
			if (Step.bExternal)
			{
				FExternalUpdater& External = ExternalUpdaters[ExternalRefits[Step.Index].Key];
				ClassifyExternalRefit(External, External.Refits[ExternalRefits[Step.Index].Value]);
			}
			else
			{
				ClassifyUpdateRequest(UpdateRequests[Step.Index]);
			}
		}
	}

	INC_DWORD_STAT_BY(STAT_RayTracingDynamicUpdatePrimitives, NumUpdatedPrimitives);

	if (VisibleGeometries)
	{
		INC_DWORD_STAT_BY(STAT_RayTracingDynamicFeedbackSkippedPrimitives, NumFeedbackSkippedPrimitives);
		CSV_CUSTOM_STAT(RayTracing, DynamicGeometryFeedbackSkippedPrimitives, int32(NumFeedbackSkippedPrimitives), ECsvCustomStatOp::Accumulate);
	}
}

void FRayTracingDynamicGeometryUpdateManager::AddRequestsToBuildList(FRDGBuilder& GraphBuilder)
{
	const int32 NumInternalGeometryBuilds = BuildRequests.Num() + UpdateRequests.Num();
	int32 TotalNumGeometryBuilds = NumInternalGeometryBuilds;

	for (const FExternalUpdater& External : ExternalUpdaters)
	{
		TotalNumGeometryBuilds += External.Builds.Num() + External.GrantedRefits.Num();
	}

	checkf(BuildParams == nullptr, TEXT("BuildParams is not empty. Previous frame updates were not dispatched."));
	BuildParams = &GraphBuilder.AllocArray<FRayTracingGeometryBuildParams>();
	BuildParams->Reserve(TotalNumGeometryBuilds);

	checkf(BuildScratchSizes == nullptr, TEXT("BuildScratchSizes is not empty. Previous frame updates were not dispatched."));
	BuildScratchSizes = &GraphBuilder.AllocArray<uint64>();
	BuildScratchSizes->Reserve(TotalNumGeometryBuilds);

	// reserve for worst case (might be wasteful if there are too many views)
	for (auto& ViewDispatchCommandsPair : DispatchCommandsPerView)
	{
		checkf(ViewDispatchCommandsPair.Value == nullptr, TEXT("DispatchCommandsPerView is not empty. Previous frame updates were not dispatched."));
		ViewDispatchCommandsPair.Value = &GraphBuilder.AllocArray<FMeshComputeDispatchCommand>();
		ViewDispatchCommandsPair.Value->Reserve(NumInternalGeometryBuilds);
	}

	uint64 BLASScratchSize = 0;
	uint32 NumBuildPrimitives = 0;

	// These builds bypass FRayTracingGeometryManager, which then can't tell that a compacted size it recorded is stale,
	// nor keep a full build out of an acceleration structure it compacted.
	const bool bCompactionEnabled = FRayTracingGeometryManager::IsCompactionEnabled();
	auto EnsureNotCompactable = [bCompactionEnabled](const FRayTracingGeometry& Geometry)
		{
			ensureMsgf(!bCompactionEnabled || !RHIIsRayTracingGeometryCompactable(Geometry.GetInitializer()),
				TEXT("Dynamic ray tracing geometry '%s' must not be compactable: set bFastBuild, or bAllowCompaction = false."),
				*Geometry.GetInitializer().DebugName.ToString());
		};

	auto AddRequestToBuildList = [this, &GraphBuilder, &BLASScratchSize, &NumBuildPrimitives, &EnsureNotCompactable](FUpdateRequest& UpdateRequest, EAccelerationStructureBuildMode BuildMode)
		{
			FRayTracingGeometry& RayTracingGeometry = *UpdateRequest.UpdateParams.Geometry;

			FRWBuffer* RWBuffer = UpdateRequest.UpdateParams.Buffer;
			uint32 VertexBufferOffset = 0;
			bool bUseSharedVertexBuffer = false;

			// Only update when we have mesh batches
			const bool bHasMeshBatches = !UpdateRequest.UpdateParams.GetMeshBatches().IsEmpty();

			// If update params didn't provide a buffer then use a shared vertex position buffer
			if (bHasMeshBatches && RWBuffer == nullptr)
			{
				RWBuffer = AllocateSharedBuffer(GraphBuilder.RHICmdList, UpdateRequest.UpdateParams.VertexBufferSize, VertexBufferOffset);
				bUseSharedVertexBuffer = true;
			}

			// Optionally resize the buffer when not shared (could also be lazy allocated and still empty)
			if (!bUseSharedVertexBuffer && RWBuffer && RWBuffer->NumBytes != UpdateRequest.UpdateParams.VertexBufferSize)
			{
				RWBuffer->Initialize(GraphBuilder.RHICmdList, TEXT("FRayTracingDynamicGeometryUpdateManager::RayTracingDynamicVertexBuffer"), sizeof(float), UpdateRequest.UpdateParams.VertexBufferSize / sizeof(float), PF_R32_FLOAT, BUF_UnorderedAccess | BUF_ShaderResource);
			}

			if (bHasMeshBatches)
			{
				// Always valid here: a null buffer was replaced by a shared allocation above.
				check(RWBuffer);
				check(IsAligned(VertexBufferOffset, RHI_RAW_VIEW_ALIGNMENT));

				AddDispatchCommands(
					GraphBuilder.RHICmdList,
					UpdateRequest.Scene,
					UpdateRequest.View,
					UpdateRequest.PrimitiveSceneProxy,
					UpdateRequest.UpdateParams,
					UpdateRequest.PrimitiveId,
					RWBuffer,
					VertexBufferOffset,
					*DispatchCommandsPerView[UpdateRequest.View->ViewUniformBuffer]);
			}

			PRAGMA_DISABLE_DEPRECATION_WARNINGS // TODO: Shouldn't directly modify FRayTracingGeometry initializer
			if (RWBuffer)
			{
				for (FRayTracingGeometrySegment& Segment : RayTracingGeometry.Initializer.Segments)
				{
					Segment.VertexBuffer = RWBuffer->Buffer;
					Segment.VertexBufferOffset = VertexBufferOffset;
				}
			}
#if DO_CHECK
			else
			{
				for (FRayTracingGeometrySegment& Segment : RayTracingGeometry.Initializer.Segments)
				{
					checkf(Segment.VertexBuffer != nullptr, TEXT("Dynamic ray tracing geometry '%s' has a segment without a valid VertexBuffer."), *RayTracingGeometry.Initializer.DebugName.ToString());
				}
			}
#endif
			PRAGMA_ENABLE_DEPRECATION_WARNINGS

			const FRayTracingGeometryInitializer& GeometryInitializer = RayTracingGeometry.GetInitializer();

			if (UpdateRequest.bRecreateGeometry)
			{
				checkf(RayTracingGeometry.RawData.IsEmpty() && GeometryInitializer.OfflineData == nullptr, TEXT("Dynamic ray tracing geometry '%s' is not expected to have offline acceleration structure data."), *GeometryInitializer.DebugName.ToString());
				RayTracingGeometry.CreateRayTracingGeometry(GraphBuilder.RHICmdList, ERTAccelerationStructureBuildPriority::Skip);
			}

			EnsureNotCompactable(RayTracingGeometry);

			if (bUseSharedVertexBuffer)
			{
				RayTracingGeometry.DynamicGeometrySharedBufferGenerationID = SharedBufferGenerationID;
			}
			else
			{
				RayTracingGeometry.DynamicGeometrySharedBufferGenerationID = FRayTracingGeometry::NonSharedVertexBuffers;
			}

			RayTracingGeometry.LastUpdatedFrame = GFrameCounterRenderThread;

			FRHIRayTracingGeometry* RayTracingGeometryRHI = RayTracingGeometry.GetRHI();

			uint64 ScratchSize = 0;
			if (BuildMode == EAccelerationStructureBuildMode::Build)
			{
				RayTracingGeometry.NumUpdatesSinceLastBuild = 0;
				RayTracingGeometry.SetRequiresBuild(false);
				RayTracingGeometry.SetRequiresUpdate(false);

				ScratchSize = RayTracingGeometry.GetSizeInfo().BuildScratchSize;

				NumBuildPrimitives += GeometryInitializer.TotalPrimitiveCount;
			}
			else
			{
				RayTracingGeometry.NumUpdatesSinceLastBuild++;
				RayTracingGeometry.SetRequiresUpdate(false);

				ScratchSize = RayTracingGeometry.GetSizeInfo().UpdateScratchSize;
			}

			BLASScratchSize = Align(BLASScratchSize + ScratchSize, GRHIRayTracingScratchBufferAlignment);

			// Make a copy of GeometryInitializer.Segments that can be passed to RDG pass
			TArray<FRayTracingGeometrySegment, SceneRenderingAllocator>& Segments = GraphBuilder.AllocArray<FRayTracingGeometrySegment>();
			Segments.Append(GeometryInitializer.Segments);

			FRayTracingGeometryBuildParams RTGeoBuildParams;
			RTGeoBuildParams.Geometry = RayTracingGeometryRHI;
			RTGeoBuildParams.BuildMode = BuildMode;
			RTGeoBuildParams.Segments = Segments;

			BuildParams->Add(MoveTemp(RTGeoBuildParams));
			BuildScratchSizes->Add(ScratchSize);
		};

	for (FUpdateRequest& BuildRequest : BuildRequests)
	{
		checkf(!BuildRequest.bSkipped, TEXT("Build requests can't be skipped."));
		AddRequestToBuildList(BuildRequest, EAccelerationStructureBuildMode::Build);
	}

	// Process scheduled UpdateRequests (decisions made in the classification loop above)
	for (FUpdateRequest& UpdateRequest : UpdateRequests)
	{
		if (!UpdateRequest.bSkipped)
		{
			AddRequestToBuildList(UpdateRequest, UpdateRequest.ScheduledBuildMode);
		}
	}

	auto AddExternalRequestToBuildList = [this, &GraphBuilder, &BLASScratchSize, &NumBuildPrimitives, &EnsureNotCompactable](const FRayTracingExternalUpdateRequest& Request, EAccelerationStructureBuildMode BuildMode)
	{
		FRayTracingGeometry& RayTracingGeometry = *Request.Geometry;
		EnsureNotCompactable(RayTracingGeometry);
		RayTracingGeometry.LastUpdatedFrame = GFrameCounterRenderThread;

		uint64 ScratchSize = 0;
		if (BuildMode == EAccelerationStructureBuildMode::Build)
		{
			RayTracingGeometry.NumUpdatesSinceLastBuild = 0;
			RayTracingGeometry.SetRequiresBuild(false);
			RayTracingGeometry.SetRequiresUpdate(false);

			ScratchSize = RayTracingGeometry.GetSizeInfo().BuildScratchSize;

			NumBuildPrimitives += RayTracingGeometry.GetInitializer().TotalPrimitiveCount;
		}
		else
		{
			RayTracingGeometry.NumUpdatesSinceLastBuild++;
			RayTracingGeometry.SetRequiresUpdate(false);

			ScratchSize = RayTracingGeometry.GetSizeInfo().UpdateScratchSize;
		}

		BLASScratchSize = Align(BLASScratchSize + ScratchSize, GRHIRayTracingScratchBufferAlignment);

		TArray<FRayTracingGeometrySegment, SceneRenderingAllocator>& Segments = GraphBuilder.AllocArray<FRayTracingGeometrySegment>();
		Segments.Append(RayTracingGeometry.GetInitializer().Segments);

		if (Request.VertexBufferOffset.IsSet())
		{
			for (FRayTracingGeometrySegment& Segment : Segments)
			{
				Segment.VertexBufferOffset = Request.VertexBufferOffset.GetValue();
			}
		}

		FRayTracingGeometryBuildParams RTGeoBuildParams;
		RTGeoBuildParams.Geometry = RayTracingGeometry.GetRHI();
		RTGeoBuildParams.BuildMode = BuildMode;
		RTGeoBuildParams.Segments = Segments;

		BuildParams->Add(MoveTemp(RTGeoBuildParams));
		BuildScratchSizes->Add(ScratchSize);
	};

	for (FExternalUpdater& External : ExternalUpdaters)
	{
		for (const FRayTracingExternalUpdateRequest& Build : External.Builds)
		{
			AddExternalRequestToBuildList(Build, EAccelerationStructureBuildMode::Build);
		}

		for (int32 Index = 0; Index < External.GrantedRefits.Num(); ++Index)
		{
			AddExternalRequestToBuildList(External.GrantedRefits[Index], External.GrantedRefitModes[Index]);
		}
	}

	ScratchBufferSize = BLASScratchSize;

	INC_DWORD_STAT_BY(STAT_RayTracingDynamicBuildPrimitives, NumBuildPrimitives);
}

void FRayTracingDynamicGeometryUpdateManager::ScheduleUpdates(FRDGBuilder& GraphBuilder, const TSet<RayTracing::FGeometryHandle>* VisibleGeometries, bool bInRecordDebugUpdateOutcomes)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRayTracingDynamicGeometryUpdateManager::ScheduleUpdates);

	// Reset before the early out, so a frame without requests reports none.
	bRecordDebugUpdateOutcomes = bInRecordDebugUpdateOutcomes;
	DebugUpdateOutcomes.Reset();

	GatherExternalRequests();

	// Early out of nothing to do
	if (BuildRequests.IsEmpty() && UpdateRequests.IsEmpty() && !HasExternalRequests())
	{
		return;
	}

	// Vertex buffers only need to be kept alive after BLAS build when the SBT references them.
	const bool bVertexBufferRequired = UE::RHI::RayTracing::AreGeometryBuffersRequiredAfterBuild();

	if (bVertexBufferRequired)
	{
		// Clear previous frame's pins
		for (FSharedBuffer* Buffer : VertexPositionBuffers)
		{
			Buffer->bPinned = false;
		}
	}

	ClassifyRequests(VisibleGeometries, bVertexBufferRequired);

	if (bVertexBufferRequired)
	{
		// Reset UsedSize on buffers that are not pinned
		for (FSharedBuffer* Buffer : VertexPositionBuffers)
		{
			if (!Buffer->bPinned)
			{
				Buffer->UsedSize = 0;
			}
		}
	}
	else
	{
		// When vertex buffers don't need to survive past the BLAS build,
		// no pinning is needed so just reset all shared buffers for reuse.
		for (FSharedBuffer* Buffer : VertexPositionBuffers)
		{
			Buffer->bPinned = false;
			Buffer->UsedSize = 0;
		}
	}

	AddRequestsToBuildList(GraphBuilder);

	// Track total shared vertex buffer memory (after all allocations are complete)
	{
		int64 TotalSharedVertexBufferMemory = 0;
		for (const FSharedBuffer* Buffer : VertexPositionBuffers)
		{
			TotalSharedVertexBufferMemory += Buffer->RWBuffer.NumBytes;
		}

		SET_MEMORY_STAT(STAT_RayTracingDynamicSharedVertexBufferMemory, TotalSharedVertexBufferMemory);
		CSV_CUSTOM_STAT(RayTracing, DynamicGeometrySharedVertexBufferMB, float(TotalSharedVertexBufferMemory) / (1024.0f * 1024.0f), ECsvCustomStatOp::Set);
	}
}

BEGIN_SHADER_PARAMETER_STRUCT(FRayTracingDynamicGeometryUpdatePassParams, )
	RDG_BUFFER_ACCESS(DynamicGeometryScratchBuffer, ERHIAccess::UAVCompute)
	RDG_BUFFER_ACCESS_ARRAY(ExternalBuildInputs)

	SHADER_PARAMETER_STRUCT_INCLUDE(FViewShaderParameters, View)
	SHADER_PARAMETER_RDG_UNIFORM_BUFFER(FSceneUniformParameters, Scene)
END_SHADER_PARAMETER_STRUCT()

void FRayTracingDynamicGeometryUpdateManager::AddDynamicGeometryUpdatePass(FRDGBuilder& GraphBuilder, ERDGPassFlags ComputePassFlags, const TRDGUniformBufferRef<FSceneUniformParameters>& SceneUB, ERHIPipeline ResourceAccessPipelines, FRDGBufferRef& OutDynamicGeometryScratchBuffer)
{
	RDG_GPU_MASK_SCOPE(GraphBuilder, FRHIGPUMask::All());
	RDG_EVENT_SCOPE_STAT(GraphBuilder, RayTracingDynamicGeometry, "RayTracingDynamicGeometry");

	// Slow path when scratch buffer exceeds 2GBs
	const uint32 MaxBLASScratchSize = 2147483647u;
	const bool bSlowPath = ScratchBufferSize >= MaxBLASScratchSize;

	if (bSlowPath)
	{
		UE_LOGF(LogRayTracingDynamicGeometryManager, Warning, "Required scratch buffer size (%llu) is larger than 2GB. Consider reducing dynamic geometry complexity or number of primitives updated per frame.", ScratchBufferSize);
	}

	if (ScratchBufferSize > 0)
	{
		FRDGBufferDesc ScratchBufferDesc;
		ScratchBufferDesc.Usage = EBufferUsageFlags::RayTracingScratch | EBufferUsageFlags::StructuredBuffer;
		ScratchBufferDesc.BytesPerElement = GRHIRayTracingScratchBufferAlignment;

		// Even when using the slow path we need to allocate scratch buffer in RDG to get correct pass order.
		ScratchBufferDesc.NumElements = bSlowPath ? 1 : FMath::DivideAndRoundUp<uint32>(ScratchBufferSize, GRHIRayTracingScratchBufferAlignment);

		OutDynamicGeometryScratchBuffer = GraphBuilder.CreateBuffer(ScratchBufferDesc, TEXT("DynamicGeometry.BLASSharedScratchBuffer"));
	}

	const bool bIsBuildAsync = EnumHasAnyFlags(ComputePassFlags, ERDGPassFlags::AsyncCompute);
	const ERHIPipeline ConverterOutputPipelines = bIsBuildAsync ? ResourceAccessPipelines | ERHIPipeline::AsyncCompute : ResourceAccessPipelines;

	for (TPair<FRHIUniformBuffer*, TArray<FMeshComputeDispatchCommand, SceneRenderingAllocator>*>& ViewDispatchCommands : DispatchCommandsPerView)
	{
		if (ViewDispatchCommands.Value == nullptr || ViewDispatchCommands.Value->IsEmpty())
		{
			continue;
		}

		FRayTracingDynamicGeometryUpdatePassParams* PassParams = GraphBuilder.AllocParameters<FRayTracingDynamicGeometryUpdatePassParams>();
		PassParams->View.View = TUniformBufferRef<FViewUniformShaderParameters>(ViewDispatchCommands.Key);
		PassParams->View.InstancedView = TUniformBufferRef<FInstancedViewUniformShaderParameters>(InstancedViewUniformBuffers[ViewDispatchCommands.Key]);
		PassParams->Scene = SceneUB;

		// DynamicGeometryScratchBuffer is not directly used in this pass but set so RDG orders passes correctly
		// (TODO: this might also prevent dispatches for different views from overlapping, so investigate better solution)
		PassParams->DynamicGeometryScratchBuffer = OutDynamicGeometryScratchBuffer; 

		// Converter dispatches stay on graphics: they bind view/scene uniform buffers and write raw outputs read by graphics passes.
		GraphBuilder.AddPass(RDG_EVENT_NAME("RayTracingDynamicUpdate"), PassParams, ERDGPassFlags::Compute | ERDGPassFlags::NeverCull,
			[ConverterOutputPipelines, DispatchCommands = MakeArrayView(*ViewDispatchCommands.Value)](FRDGAsyncTask, FRHICommandList& RHICmdList)
			{
				DispatchUpdates(RHICmdList, DispatchCommands, RHICmdList.GetPipeline(), ConverterOutputPipelines);
			});
	}

	// Also when all refits were skipped, so the updater can count them.
	TArray<FRDGBufferRef, SceneRenderingAllocator> ExternalBuildInputs;

	for (FExternalUpdater& External : ExternalUpdaters)
	{
		if (!External.Builds.IsEmpty() || !External.Refits.IsEmpty())
		{
			External.PinnedUpdater->AddDispatchPasses(GraphBuilder, ComputePassFlags, SceneUB, External.Builds, External.GrantedRefits, ExternalBuildInputs);
		}
	}

	if (BuildParams != nullptr && BuildParams->Num() > 0)
	{
		FRayTracingDynamicGeometryUpdatePassParams* PassParams = GraphBuilder.AllocParameters<FRayTracingDynamicGeometryUpdatePassParams>();
		PassParams->View = {};
		PassParams->Scene = nullptr;
		PassParams->DynamicGeometryScratchBuffer = OutDynamicGeometryScratchBuffer;

		TSet<FRDGBufferRef, DefaultKeyFuncs<FRDGBufferRef>, SceneRenderingSetAllocator> UniqueExternalBuildInputs;
		UniqueExternalBuildInputs.Reserve(ExternalBuildInputs.Num());

		for (FRDGBufferRef Buffer : ExternalBuildInputs)
		{
			bool bAlreadyAdded = false;
			UniqueExternalBuildInputs.Add(Buffer, &bAlreadyAdded);

			if (!bAlreadyAdded)
			{
				PassParams->ExternalBuildInputs.Emplace(Buffer, ERHIAccess::SRVCompute);
			}
		}

		GraphBuilder.AddPass(RDG_EVENT_NAME("RayTracingDynamicUpdateBuild"), PassParams, ComputePassFlags | ERDGPassFlags::NeverCull,
			[PassParams, BuildParams = MakeConstArrayView(*BuildParams), BuildScratchSizes = MakeConstArrayView(*BuildScratchSizes), bSlowPath](FRDGAsyncTask, FRHICommandList& RHICmdList)
			{
				// Can't use parallel command list because we have to make sure we are not building BVH data
				// on the same RTGeometry on multiple threads at the same time. Ideally move the build
				// requests over to the RaytracingGeometry manager so they can be correctly scheduled
				// with other build requests in the engine (see UE-106982)
				SCOPED_DRAW_EVENT(RHICmdList, Build);

				if (!bSlowPath)
				{
					FRHIBufferRange ScratchBufferRange;
					ScratchBufferRange.Buffer = PassParams->DynamicGeometryScratchBuffer ? PassParams->DynamicGeometryScratchBuffer->GetRHI() : nullptr;
					ScratchBufferRange.Offset = 0;
					RHICmdList.BuildAccelerationStructures(BuildParams, ScratchBufferRange);
				}
				else
				{
					RayTracing::BuildAccelerationStructures(RHICmdList, BuildParams, BuildScratchSizes);
				}
			});
	}

	Clear();

	GraphBuilder.AddPostExecuteCallback([this]
		{
			EndUpdate();
		});
}

void FRayTracingDynamicGeometryUpdateManager::DispatchUpdates(FRHICommandList& RHICmdList, TArrayView<FMeshComputeDispatchCommand> DispatchCommands, ERHIPipeline SrcResourceAccessPipelines, ERHIPipeline DstResourceAccessPipelines)
{
	if (DispatchCommands.Num() > 0)
	{
		SCOPED_DRAW_EVENT(RHICmdList, RayTracingDynamicGeometryUpdate);

		{
			TRACE_CPUPROFILER_EVENT_SCOPE(SortDispatchCommands);

			// This can be optimized by using sorted insert or using map on shaders
			// There are only a handful of unique shaders and a few target buffers so we want to swap state as little as possible
			// to reduce RHI thread overhead
			DispatchCommands.Sort([](const FMeshComputeDispatchCommand& InLHS, const FMeshComputeDispatchCommand& InRHS)
			                      {
									  if (InLHS.MaterialShader.GetComputeShader() != InRHS.MaterialShader.GetComputeShader())
										  return InLHS.MaterialShader.GetComputeShader() < InRHS.MaterialShader.GetComputeShader();

									  return InLHS.TargetBuffer < InRHS.TargetBuffer;
								  });
		}

		FMemMark Mark(FMemStack::Get());

		TArray<FRHITransitionInfo, TMemStackAllocator<>> TransitionsBefore, TransitionsAfter;
		TArray<FRHIUnorderedAccessView*, TMemStackAllocator<>> OverlapUAVs;
		TransitionsBefore.Reserve(DispatchCommands.Num());
		TransitionsAfter.Reserve(DispatchCommands.Num());
		OverlapUAVs.Reserve(DispatchCommands.Num());
		TSet<const FRWBuffer*> TransitionedBuffers;
		for (const FMeshComputeDispatchCommand& Cmd : DispatchCommands)
		{
			if (Cmd.TargetBuffer == nullptr)
			{
				continue;
			}

			bool bAlreadyInSet = false;
			TransitionedBuffers.FindOrAdd(Cmd.TargetBuffer, &bAlreadyInSet);
			if (bAlreadyInSet)
			{
				continue;
			}

			FRHIUnorderedAccessView* UAV = Cmd.TargetUAV.GetReference();

			// Looks like the resource can get here in either UAVCompute or SRVMask mode, so we'll have to use Unknown until we can have better tracking.
			TransitionsBefore.Add(FRHITransitionInfo(UAV, ERHIAccess::Unknown, ERHIAccess::UAVCompute));
			TransitionsAfter.Add(FRHITransitionInfo(UAV, ERHIAccess::UAVCompute, ERHIAccess::SRVMask));
			OverlapUAVs.Add(UAV);
		}

		{
			FRHIComputeShader* CurrentShader = nullptr;
			FRWBuffer* CurrentBuffer = nullptr;

			// Transition to writeable for each cmd list and enable UAV overlap, because several dispatches can update non-overlapping portions of the same buffer.
			// Mark as no fence because these resources have been fenced already at the beginning of the frame by RDG
			RHICmdList.Transition(TransitionsBefore, ERHITransitionCreateFlags::AllowDecayPipelines);
			RHICmdList.BeginUAVOverlap(OverlapUAVs);

			// Cache the bound uniform buffers because a lot are the same between dispatches
			FShaderBindingState ShaderBindingState;

			for (const FMeshComputeDispatchCommand& Cmd : DispatchCommands)
			{
				const TShaderRef<FRayTracingDynamicGeometryConverterCS>& Shader = Cmd.MaterialShader;
				FRHIComputeShader* ComputeShader = Shader.GetComputeShader();
				if (CurrentShader != ComputeShader)
				{
					SetComputePipelineState(RHICmdList, ComputeShader);
					CurrentBuffer = nullptr;
					CurrentShader = ComputeShader;

					// Reset binding state
					ShaderBindingState = FShaderBindingState();
				}

#if WANTS_DRAW_MESH_EVENTS				
				SCOPED_CONDITIONAL_DRAW_EVENTF(RHICmdList, RayTracingDynamicGeometryDispatch, GShowMaterialDrawEvents != 0, 
					TEXT("%s - NumVertices:%d MinVertexIndex:%d WPO:%d")
					, Cmd.GeometryDebugName
					, Cmd.NumCPUVertices
					, Cmd.MinVertexIndex
					, (Cmd.bApplyWorldPositionOffset ? 1 : 0)
				);
#endif

				FRHIBatchedShaderParameters& BatchedParameters = RHICmdList.GetScratchShaderParameters();

				FRWBuffer* TargetBuffer = Cmd.TargetBuffer;

				// Always rebind the target buffer because we have to make sure that the bindless index is always written
				// otherwise it might miss in the cbuffer data
				//if (CurrentBuffer != TargetBuffer)
				{
					CurrentBuffer = TargetBuffer;

					SetUAVParameter(BatchedParameters, Shader->RWVertexPositions, Cmd.TargetUAV);
				}

				Cmd.ShaderBindings.SetParameters(BatchedParameters, &ShaderBindingState);
				RHICmdList.SetBatchedShaderParameters(CurrentShader, BatchedParameters);

				const FIntVector NumWrappedThreadGroups = FComputeShaderUtils::GetGroupCountWrapped(Cmd.NumThreads, 64);
				RHICmdList.DispatchComputeShader(NumWrappedThreadGroups.X, NumWrappedThreadGroups.Y, NumWrappedThreadGroups.Z);
			}

			// Make sure buffers are readable again and disable UAV overlap.
			RHICmdList.EndUAVOverlap(OverlapUAVs);

			// Transition to SRV state and mark readable on requested pipelines
			RHICmdList.Transition(TransitionsAfter, SrcResourceAccessPipelines, DstResourceAccessPipelines);
		}
	}
}

void FRayTracingDynamicGeometryUpdateManager::EndUpdate()
{
	ReferencedUniformBuffers.Reset();

	for (FExternalUpdater& External : ExternalUpdaters)
	{
		External.PinnedUpdater.Reset();
	}
}

#undef USE_RAY_TRACING_DYNAMIC_GEOMETRY_PARALLEL_COMMAND_LISTS

#endif // RHI_RAYTRACING
