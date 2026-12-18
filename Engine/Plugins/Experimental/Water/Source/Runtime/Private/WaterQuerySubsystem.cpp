// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterQuerySubsystem.h"

#include "CollisionQueryParams.h"
#include "GlobalShader.h"
#include "RenderCaptureInterface.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIGlobals.h"
#include "RHIGPUReadback.h"
#include "RHIStaticStates.h"
#include "WaterBodyActor.h"
#include "WaterBodyComponent.h"
#include "WaterBodyManager.h"
#include "WaterBodyTypes.h"
#include "WaterQueryProxy.h"
#include "WaterRuntimeSettings.h"
#include "WaterViewDataDefinitions.h"
#include "WaterZoneActor.h"
#include "WorldSizeDefines.h"
#include "Async/Future.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Ticker.h"
#include "DynamicData/WaterRenderData.h"
#include "Engine/HitResult.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/UnrealMemory.h"
#include "Math/Box2D.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"

namespace WaterQuery
{
	// Shared by WaterQuery.usf and WaterPopulatePagesForPositions.usf.
	static constexpr int32 PointsPerGroup = 64;

	static bool bTriggerRenderCapture = false;
	static FAutoConsoleVariableRef CVarTriggerRenderCapture(
		TEXT("r.Water.Query.TriggerRenderCapture"),
		bTriggerRenderCapture,
		TEXT("Trigger a render capture of the next water query passes."),
		ECVF_RenderThreadSafe);

	/** Select by footprint even if the winning zone's texture is still streaming. The caller can then retry on CPU. */
	static int32 FindZone(TConstArrayView<FWaterZoneStaticInfo> Zones, const FVector2D& Position)
	{
		int32 Best = INDEX_NONE;
		FWaterZoneSelection Selection(Position);
		for (int32 Index = 0; Index < Zones.Num(); ++Index)
		{
			const FWaterZoneStaticInfo& Zone = Zones[Index];
			if (!Zone.SurfaceBounds.IsValid)
			{
				continue;
			}

			const FBox2D Bounds(FVector2D(Zone.SurfaceBounds.Min), FVector2D(Zone.SurfaceBounds.Max));
			if (Selection.TryUpdate(Bounds, Zone.OverlapPriority))
			{
				Best = Index;
			}
		}

		return Best;
	}
}

UWaterQuerySubsystem::UWaterQuerySubsystem()
	: Proxy(MakeShared<FWaterQueryProxy, ESPMode::ThreadSafe>())
{
}

bool UWaterQuerySubsystem::QueryWaterHeight(const FWaterQueryRequest& Request, FWaterQueryCompleteCallback Callback)
{
	check(IsInGameThread());
	if (!Callback)
	{
		return false;
	}

	Submit(Request, [Callback = MoveTemp(Callback)](FWaterQueryResponse Response) mutable
	{
		// An inline CPU result must still let the caller finish submitting before its callback runs.
		ExecuteOnGameThread(TEXT("WaterQueryCallback"), [Callback = MoveTemp(Callback), Response = MoveTemp(Response)]() mutable
		{
			Callback(MoveTemp(Response));
		});
	});

	return true;
}

TFuture<FWaterQueryResponse> UWaterQuerySubsystem::QueryWaterHeight_AnyThread(const FWaterQueryRequest& Request)
{
	FWaterQueryPromise Promise;
	TFuture<FWaterQueryResponse> Future = Promise.GetFuture();
	Submit(Request, MoveTemp(Promise));
	return Future;
}

double UWaterQuerySubsystem::GetFallbackWaterHeight(const UWorld* InWorld, const FVector2D& InLocationXY)
{
	check(IsInGameThread());
	if (InWorld == nullptr)
	{
		return 0.0;
	}

	double BestDistSquared = DBL_MAX;
	double BestSurfaceZ = 0.0;
	FWaterBodyManager::ForEachWaterBodyComponent(InWorld, [&InLocationXY, &BestDistSquared, &BestSurfaceZ](UWaterBodyComponent* WaterBodyComponent)
	{
		if (WaterBodyComponent != nullptr)
		{
			const FVector2D BodyXY = FVector2D(WaterBodyComponent->GetComponentLocation());
			const double DistSquared = FVector2D::DistSquared(BodyXY, InLocationXY);
			if (DistSquared < BestDistSquared)
			{
				BestDistSquared = DistSquared;
				BestSurfaceZ = WaterBodyComponent->GetConstantSurfaceZ();
			}
		}

		return true;
	});

	return BestSurfaceZ;
}

void UWaterQuerySubsystem::Deinitialize()
{
	// Workers may still hold the subsystem until their submission finishes.
	Proxy->StopAcceptingQueries();
	ENQUEUE_RENDER_COMMAND(ShutdownWaterQueries)([Queries = Proxy](FRHICommandListImmediate&)
	{
		Queries->Shutdown();
	});

	Super::Deinitialize();
}

void UWaterQuerySubsystem::Submit(const FWaterQueryRequest& Request, FWaterQueryCompleteCallback Complete)
{
	if (Proxy->IsClosed() || (Request.Mode != EWaterQueryMode::SurfaceHeight && Request.Mode != EWaterQueryMode::WaterLevel))
	{
		Complete({});
		return;
	}

	if (Request.Points.IsEmpty())
	{
		FWaterQueryResponse Response;
		Response.Status = EWaterQueryStatus::Success;
		Complete(MoveTemp(Response));
		return;
	}

	// On the game thread we can sample CPU-only worlds inline while the caller's point array is still valid.
	const bool bCanUseAtlas = FApp::CanEverRender() && !GUsingNullRHI && WaterAtlasLayout::IsAtlasEnabled();
	if (IsInGameThread() && (!bCanUseAtlas || !GetWorld() || GetWorld()->IsNetMode(NM_DedicatedServer)))
	{
		Complete(SampleCPU(Request));
		return;
	}

	// Deferred work owns its points, including worker submissions that need to run collision queries on the game thread.
	FWaterQuery Query{ TArray<FWaterQueryPoint>(Request.Points), Request.Mode, Request.ZoneIndex, MoveTemp(Complete), this };
	if (!bCanUseAtlas)
	{
		Query.FallbackToCPU();
		return;
	}

	ENQUEUE_RENDER_COMMAND(SubmitWaterHeightQuery)([Queries = Proxy, Query = MoveTemp(Query)](FRHICommandListImmediate&) mutable
	{
		// The atlas can be switched off between submission and execution of this render command.
		if (!WaterAtlasLayout::IsAtlasEnabled())
		{
			Query.FallbackToCPU();
			return;
		}

		Queries->Enqueue(MoveTemp(Query));
	});
}

void FWaterQuery::FallbackToCPU()
{
	if (Owner.IsExplicitlyNull())
	{
		Complete({});
		return;
	}

	ExecuteOnGameThread(TEXT("WaterQueryCPU"), [Query = MoveTemp(*this)]() mutable
	{
		const UWaterQuerySubsystem* Subsystem = Query.Owner.Get();
		const FWaterQueryRequest Request{ Query.Points, Query.Mode, Query.ZoneIndex };
		Query.Complete(Subsystem ? Subsystem->SampleCPU(Request) : FWaterQueryResponse{});
	});
}

FWaterQueryResponse UWaterQuerySubsystem::SampleCPU(const FWaterQueryRequest& Request) const
{
	check(IsInGameThread());
	const UWorld* World = GetWorld();
	if (!World || Proxy->IsClosed() || !World->GetPhysicsScene())
	{
		return {};
	}

	const ECollisionChannel Channel = GetDefault<UWaterRuntimeSettings>()->CollisionChannelForWaterTraces;
	const FCollisionQueryParams Params(SCENE_QUERY_STAT(WaterHeightQuery), false);

	// Collect every water volume at this XY. A blocking hit above the water must not hide it or another stacked zone.
	const FCollisionResponseParams Responses(ECR_Overlap);
	const FVector Vertical(0, 0, HALF_WORLD_MAX);
	TArray<FHitResult> Hits;
	TSharedRef<TArray<FWaterQueryResult>> Results = MakeShared<TArray<FWaterQueryResult>>();
	Results->Reserve(Request.Points.Num());

	// The trace hit may be far below the surface. Delay the exclusion check until we know the actual water plane.
	EWaterBodyQueryFlags Flags = EWaterBodyQueryFlags::ComputeLocation | EWaterBodyQueryFlags::IgnoreExclusionVolumes;
	if (Request.Mode == EWaterQueryMode::SurfaceHeight)
	{
		Flags |= EWaterBodyQueryFlags::IncludeWaves;
	}

	for (const FWaterQueryPoint& Point : Request.Points)
	{
		if (!FMath::IsFinite(Point.X) || !FMath::IsFinite(Point.Y))
		{
			return {};
		}

		const FVector Position(Point.X, Point.Y, 0.0);
		Hits.Reset();
		World->LineTraceMultiByChannel(Hits, Position + Vertical, Position - Vertical, Channel, Params, Responses);

		// Collision identifies candidates. Choose by zone and material priority before asking one body for the actual surface height.
		const UWaterBodyComponent* Best = nullptr;
		double HitHeight = 0.0;
		int32 BestPriority = MIN_int32;
		for (const FHitResult& Hit : Hits)
		{
			const AWaterBody* Actor = Cast<AWaterBody>(Hit.GetActor());
			const UWaterBodyComponent* Body = Actor ? Actor->GetWaterBodyComponent() : nullptr;
			if (!Body || Body == Best || !Body->IsRegistered())
			{
				continue;
			}

			const AWaterZone* Zone = Body->GetWaterZone();
			if (Request.ZoneIndex != INDEX_NONE && (!Zone || Zone->GetWaterZoneIndex() != Request.ZoneIndex))
			{
				continue;
			}

			const int32 Priority = Zone ? Zone->GetOverlapPriority() : MIN_int32;
			if (!Best || Priority > BestPriority || (Priority == BestPriority && Body->GetOverlapMaterialPriority() > Best->GetOverlapMaterialPriority()))
			{
				Best = Body;
				HitHeight = Hit.ImpactPoint.Z;
				BestPriority = Priority;
			}
		}

		if (!Best)
		{
			return {};
		}

		// A river's closest spline key depends on Z. Seed it from the collision surface. Baked simulations also need depth to reject dry cells.
		const bool bBaked = Best->UseBakedSimulationForQueriesAndPhysics();
		const EWaterBodyQueryFlags BodyFlags = bBaked ? Flags | EWaterBodyQueryFlags::ComputeDepth : Flags;
		const FVector Seed(Point.X, Point.Y, HitHeight);
		const TValueOrError<FWaterBodyQueryResult, EWaterBodyQueryError> Sample = Best->TryQueryWaterInfoClosestToWorldLocation(Seed, BodyFlags);
		if (!Sample.HasValue())
		{
			return {};
		}

		const FWaterBodyQueryResult& Info = Sample.GetValue();
		if ((bBaked && Info.GetWaterSurfaceDepth() <= 0.0f) || Best->IsWorldLocationInExclusionVolume(Info.GetWaterPlaneLocation()))
		{
			return {};
		}

		Results->Add(static_cast<float>(Info.GetWaterSurfaceLocation().Z));
	}

	FWaterQueryResponse Response;
	Response.Status = EWaterQueryStatus::Success;
	Response.Source = EWaterQuerySource::CPU;
	Response.Storage = MoveTemp(Results);
	Response.Num = Request.Points.Num();
	return Response;
}

void FWaterQueryProxy::Enqueue(FWaterQuery&& Query)
{
	check(IsInRenderingThread());

	if (bClosed)
	{
		Query.Complete({});
		return;
	}

	if (!EndFrameHandle.IsValid())
	{
		EndFrameHandle = FCoreDelegates::OnEndFrameRT.AddRaw(this, &FWaterQueryProxy::EndFrame);
	}

	Pending.Add(MoveTemp(Query));
}

void FWaterQueryProxy::Shutdown()
{
	check(IsInRenderingThread());
	StopAcceptingQueries();

	if (EndFrameHandle.IsValid())
	{
		FCoreDelegates::OnEndFrameRT.Remove(EndFrameHandle);
		EndFrameHandle.Reset();
	}

	for (FWaterQuery& Query : Pending)
	{
		Query.Complete({});
	}

	for (FReadback& Readback : Active)
	{
		for (FWaterQueryBatch::FSlice& Slice : Readback.Slices)
		{
			Slice.Complete({});
		}
	}

	Pending.Reset();
	Active.Reset();
}

void FWaterQueryProxy::EndFrame()
{
	check(IsInRenderingThread());

	// Allow a full frame for a writer. Reader-only captures, an atlas toggle or no views must not strand requests.
	// Move completions out first because a future continuation can submit another request inline.
	if (NumWaitingLastFrame > 0)
	{
		TArray<FWaterQuery> Expired;
		Expired.Reserve(NumWaitingLastFrame);
		for (int32 Index = 0; Index < NumWaitingLastFrame; ++Index)
		{
			Expired.Add(MoveTemp(Pending[Index]));
		}

		Pending.RemoveAt(0, NumWaitingLastFrame, EAllowShrinking::No);
		NumWaitingLastFrame = Pending.Num();

		for (FWaterQuery& Query : Expired)
		{
			Query.FallbackToCPU();
		}
	}
	else
	{
		NumWaitingLastFrame = Pending.Num();
	}

	while (!Active.IsEmpty() && Active[0].Buffer->IsReady())
	{
		FReadback Readback = MoveTemp(Active[0]);
		Active.RemoveAt(0, EAllowShrinking::No);
		CompleteReadback(Readback);
	}

	if (Pending.IsEmpty() && Active.IsEmpty())
	{
		FCoreDelegates::OnEndFrameRT.Remove(EndFrameHandle);
		EndFrameHandle.Reset();
	}
}

void FWaterQueryProxy::CompleteReadback(FReadback& Readback)
{
	// Copy once before unlocking the GPU buffer. Each response keeps its slice of the shared array alive.
	TSharedRef<TArray<FWaterQueryResult>, ESPMode::ThreadSafe> Results = MakeShared<TArray<FWaterQueryResult>, ESPMode::ThreadSafe>();
	Results->SetNumUninitialized(Readback.NumBytes / sizeof(FWaterQueryResult));
	const void* Data = Readback.Buffer->Lock(Readback.NumBytes);
	if (Data != nullptr)
	{
		FMemory::Memcpy(Results->GetData(), Data, Readback.NumBytes);
		Readback.Buffer->Unlock();
	}

	for (FWaterQueryBatch::FSlice& Slice : Readback.Slices)
	{
		FWaterQueryResponse Response;
		if (Data != nullptr)
		{
			Response.Status = EWaterQueryStatus::Success;
			Response.Source = EWaterQuerySource::GPU;
			Response.Storage = Results;
			Response.Offset = Slice.Offset;
			Response.Num = Slice.Num;
		}

		Slice.Complete(MoveTemp(Response));
	}
}

void FWaterQueryProxy::BeginBatch(FWaterQueryBatch& Batch)
{
	Batch.Requests = MoveTemp(Pending);
	NumWaitingLastFrame = 0;
}

void FWaterQueryBatch::Pack(const FVector3d& Translation, TArray<FVector4f>& OutPoints, FPageRequestData& OutPages)
{
	// Some RHIs report MAX_int32 groups. Also respect the typed view's element limit and RDG's uint32 buffer size in bytes.
	const uint64 MaxDispatchPoints = uint64(GRHIMaxDispatchThreadGroupsPerDimension.X) * WaterQuery::PointsPerGroup;
	const int32 MaxPoints = int32(FMath::Min3<uint64>(MaxDispatchPoints, GRHIGlobals.MaxViewDimensionForTypedBuffer, MAX_uint32 / sizeof(FVector4f)));

	int32 Capacity = 0;
	int32 SurfaceCapacity = 0;
	for (const FWaterQuery& Query : Requests)
	{
		const int32 Count = FMath::Min(Query.Points.Num(), MaxPoints - Capacity);
		Capacity += Count;
		if (Query.Mode == EWaterQueryMode::SurfaceHeight)
		{
			SurfaceCapacity += Count;
		}
	}

	OutPoints.Reserve(Capacity);
	OutPages.CullPositionsXY.Reserve(SurfaceCapacity);
	OutPages.CullPositionZones.Reserve(SurfaceCapacity);
	Slices.Reserve(Requests.Num());
	const bool bSingleZone = StaticInfo.Zones.Num() == 1 && StaticInfo.Zones[0].SurfaceBounds.IsValid;

	// Pack displaced points first so their indices also address the page culling arrays. Water levels need only the water info texture.
	for (EWaterQueryMode Mode : { EWaterQueryMode::SurfaceHeight, EWaterQueryMode::WaterLevel })
	{
		for (FWaterQuery& Query : Requests)
		{
			if (Query.Mode != Mode)
			{
				continue;
			}

			// Explicit zones and the common single-zone case avoid a zone search per point.
			const int32 Offset = OutPoints.Num();
			const int32 FixedZone = Query.ZoneIndex == INDEX_NONE && bSingleZone ? 0 : Query.ZoneIndex;
			if (Query.Points.Num() > MaxPoints - Offset)
			{
				Query.Complete({});
				continue;
			}

			if (FixedZone != INDEX_NONE && !StaticInfo.GetZone(FixedZone).IsReady())
			{
				Query.FallbackToCPU();
				continue;
			}

			uint32 RequestMask = 0;
			for (const FWaterQueryPoint& Point : Query.Points)
			{
				if (!FMath::IsFinite(Point.X) || !FMath::IsFinite(Point.Y))
				{
					break;
				}

				int32 ZoneIndex = FixedZone;
				if (ZoneIndex == INDEX_NONE)
				{
					ZoneIndex = WaterQuery::FindZone(StaticInfo.Zones, FVector2D(Point));

					if (!StaticInfo.GetZone(ZoneIndex).IsReady())
					{
						break;
					}
				}

				static_assert(WATER_MAX_ZONES <= 32);
				RequestMask |= 1u << ZoneIndex;
				OutPoints.Emplace(float(Point.X + Translation.X), float(Point.Y + Translation.Y), float(ZoneIndex), 0.0f);

				if (Mode == EWaterQueryMode::SurfaceHeight)
				{
					OutPages.CullPositionsXY.Emplace(Point);
					OutPages.CullPositionZones.Add(ZoneIndex);
				}
			}

			// A response has one source. If any point could not be packed, roll back the entire request before retrying on CPU.
			if (OutPoints.Num() - Offset != Query.Points.Num())
			{
				OutPoints.SetNum(Offset, EAllowShrinking::No);
				if (Mode == EWaterQueryMode::SurfaceHeight)
				{
					OutPages.CullPositionsXY.SetNum(Offset, EAllowShrinking::No);
					OutPages.CullPositionZones.SetNum(Offset, EAllowShrinking::No);
				}

				Query.FallbackToCPU();
				continue;
			}

			ZoneMask |= RequestMask;
			Slices.Add({ MoveTemp(Query.Complete), Offset, Query.Points.Num() });
		}

		if (Mode == EWaterQueryMode::SurfaceHeight)
		{
			NumSurfacePoints = OutPoints.Num();
		}
	}

	NumPoints = OutPoints.Num();
}

TOptional<IWaterDataAtlasPageRequestor::FPageRequestData> FWaterQueryBatch::GetPageRequestData_RT(FRDGBuilder& GraphBuilder, const FWaterDataAtlasData& Atlas)
{
	FPageRequestData Pages;

	// The graph owns the packed positions until the deferred NoCopy upload has consumed them.
	TArray<FVector4f>& Points = *GraphBuilder.AllocObject<TArray<FVector4f>>();
	Pack(Atlas.PreViewTranslation, Points, Pages);
	Requests.Reset();
	if (!NumPoints)
	{
		return {};
	}

	PointBuffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(FVector4f), NumPoints), TEXT("Water.QueryPoints"));
	GraphBuilder.QueueBufferUpload(PointBuffer, MakeArrayView(Points), ERDGInitialDataFlags::NoCopy);

	if (!NumSurfacePoints)
	{
		return {};
	}

	Pages.Buffer = PointBuffer;
	Pages.NumPositions = NumSurfacePoints;
	Pages.bCullPositionsValid = true;
	return Pages;
}

/** Samples one zone's water info and optional wave displacement. All zone dispatches write into the same batch result buffer. */
class FWaterQueryCS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FWaterQueryCS);
	SHADER_USE_PARAMETER_STRUCT(FWaterQueryCS, FGlobalShader);

	/** The primary view supplies the displacement atlas and each dispatch supplies its zone's water info. */
	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		/** Translated XY and zone index in Z. Points requiring displacement occupy the first InNumSurfacePoints entries. */
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<float4>, InQueryPoints)
		/** Total point count across all requests and zones in this dispatch. */
		SHADER_PARAMETER(uint32, InNumQueryPoints)
		/** Only points with an index below this count sample wave displacement. */
		SHADER_PARAMETER(uint32, InNumSurfacePoints)
		/** Compact view index used in the atlas page key for this frame. */
		SHADER_PARAMETER(uint32, InOwnerViewIndex)
		/** Only threads whose point belongs to this zone may write a height in this dispatch. */
		SHADER_PARAMETER(uint32, InZoneFilter)

		/** Use the same grid origins as the page allocation pass so both passes resolve the same atlas tiles. */
		SHADER_PARAMETER_STRUCT_INCLUDE(FWaterLadderGridAnchorParameters, LadderGridAnchors)
		SHADER_PARAMETER_STRUCT_INCLUDE(FWaterWaveInfoParameters, WaterInfo)
		/** Separate sampler bindings let platforms with combined texture samplers bind both textures correctly. */
		SHADER_PARAMETER_SAMPLER(SamplerState, InWaterInfoSampler)
		/** Midpoint of the zone's surface height range, used when the sampling footprint contains no wet texels. */
		SHADER_PARAMETER(float, InFallbackWaterHeight)

		/** Width of a page at the finest displacement LOD, in world cm. */
		SHADER_PARAMETER(float, InPageExtentLOD0)
		/** Physical atlas height in pages, used to convert page coordinates to texture UVs. */
		SHADER_PARAMETER(uint32, InAtlasNumRows)
		/** Number of hash slots available to look up a page by view, zone, LOD and tile. */
		SHADER_PARAMETER(uint32, InHashTableSize)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, InWaterDisplacementsHashTable)
		/** Maps a matching hash slot to a physical page. A full atlas can leave a slot without a page. */
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, InSlotToAtlasPage)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D<float4>, InWaterDisplacementsAtlas)
		SHADER_PARAMETER_SAMPLER(SamplerState, InWaterDisplacementsSampler)
		/** Absolute world Z in cm at the same index as the input point. */
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<float>, OutQueryResults)
		/** Page width in texels including the border used for filtering. */
		SHADER_PARAMETER(uint32, InPageResTotal)
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FWaterQueryCS, "/Plugin/Water/Private/WaterQuery.usf", "MainCS", SF_Compute);

void FWaterQueryProxy::EndBatch(FRDGBuilder& GraphBuilder, FWaterQueryBatch& Batch, const FWaterDataAtlasData& Atlas)
{
	// Generation can skip page requestors if the primary view is unavailable.
	for (FWaterQuery& Request : Batch.Requests)
	{
		Request.FallbackToCPU();
	}

	if (!Batch.PointBuffer)
	{
		return;
	}

	RDG_EVENT_SCOPE(GraphBuilder, "WaterQueries");
	RenderCaptureInterface::FScopedCapture Capture(WaterQuery::bTriggerRenderCapture, GraphBuilder, TEXT("WaterQuery"));
	WaterQuery::bTriggerRenderCapture = false;

	FRDGBufferDesc Desc = FRDGBufferDesc::CreateBufferDesc(sizeof(FWaterQueryResult), Batch.NumPoints);
	Desc.Usage |= BUF_SourceCopy;
	FRDGBufferRef Results = GraphBuilder.CreateBuffer(Desc, TEXT("Water.QueryResults"));
	const FRDGBufferSRVRef Points = GraphBuilder.CreateSRV(Batch.PointBuffer, PF_A32B32G32R32F);
	const FRDGBufferSRVRef HashTable = GraphBuilder.CreateSRV(Atlas.HashTableBuffer, PF_R32_UINT);
	const FRDGTextureSRVRef Displacements = GraphBuilder.CreateSRV(FRDGTextureSRVDesc(Atlas.AtlasRDGTexture));
	FRHISamplerState* const LinearClampSampler = TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
	const FRDGBufferUAVRef Output = GraphBuilder.CreateUAV(Results, PF_R32_FLOAT);
	const uint32 OwnerViewIndex = Atlas.GetOwnerViewIndex();
	const FIntVector GroupCount = FComputeShaderUtils::GetGroupCount(Batch.NumPoints, WaterQuery::PointsPerGroup);
	TShaderMapRef<FWaterQueryCS> Shader(GetGlobalShaderMap(GMaxRHIShaderPlatform));

	// Bind each referenced zone's water info texture in turn. The shader skips points from other zones so results stay in packed order.
	for (uint32 Mask = Batch.ZoneMask; Mask; Mask &= Mask - 1)
	{
		const uint32 ZoneIndex = FMath::CountTrailingZeros(Mask);
		const FWaterZoneStaticInfo& Zone = Batch.StaticInfo.GetZone(ZoneIndex);
		FWaterQueryCS::FParameters* Parameters = GraphBuilder.AllocParameters<FWaterQueryCS::FParameters>();
		Parameters->InQueryPoints = Points;
		Parameters->InNumQueryPoints = Batch.NumPoints;
		Parameters->InNumSurfacePoints = Batch.NumSurfacePoints;
		Parameters->InOwnerViewIndex = OwnerViewIndex;
		Parameters->InZoneFilter = ZoneIndex;
		SetWaterLadderGridAnchorParameters(Parameters->LadderGridAnchors, Atlas.LadderGridAnchors);
		Parameters->WaterInfo = Zone.MakeWaterInfoParameters(Atlas.PreViewTranslation);
		Parameters->InWaterInfoSampler = LinearClampSampler;
		Parameters->InFallbackWaterHeight = Zone.SurfaceBounds.IsValid ? float(Zone.SurfaceBounds.GetCenter().Z) : 0.0f;
		Parameters->InPageExtentLOD0 = Atlas.Ladder.AnchorPageExtent;
		Parameters->InAtlasNumRows = Atlas.AtlasNumRows;
		Parameters->InHashTableSize = Atlas.GetHashTableSize();
		Parameters->InPageResTotal = Atlas.PageResTotal;
		Parameters->InWaterDisplacementsHashTable = HashTable;
		Parameters->InSlotToAtlasPage = Atlas.SlotToAtlasPageSRV;
		Parameters->InWaterDisplacementsAtlas = Displacements;
		Parameters->InWaterDisplacementsSampler = LinearClampSampler;
		Parameters->OutQueryResults = Output;
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("WaterQueries(Zone %u)", ZoneIndex), Shader, Parameters, GroupCount);
	}

	FReadback& Readback = Active.AddDefaulted_GetRef();
	Readback.Slices = MoveTemp(Batch.Slices);
	Readback.NumBytes = Batch.NumPoints * sizeof(FWaterQueryResult);
	Readback.Buffer = MakeShared<FRHIGPUBufferReadback>(TEXT("WaterQueryReadback"));
	AddEnqueueCopyPass(GraphBuilder, Readback.Buffer.Get(), Results, Readback.NumBytes);
}
