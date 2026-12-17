// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RayTracingScene.h"

#if RHI_RAYTRACING

#include "RayTracingInstanceBufferUtil.h"
#include "RayTracingInstanceBuffer.h"
#include "RenderCore.h"
#include "RenderUtils.h"
#include "RayTracingDefinitions.h"
#include "RaytracingDebugDefinitions.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RaytracingOptions.h"
#include "PrimitiveSceneProxy.h"
#include "SceneUniformBuffer.h"
#include "SceneRendering.h"
#include "RayTracingInstanceCulling.h"
#include "RayTracing/RayTracingGeometryManager.h"
#include "Nanite/NaniteRayTracing.h"
#include "ProfilingDebugging/CountersTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "Misc/CoreDelegates.h"
#include "RayTracing.h"
#include "LogRenderer.h"

static TAutoConsoleVariable<int32> CVarRayTracingSceneBuildMode(
	TEXT("r.RayTracing.Scene.BuildMode"),
	1,
	TEXT("Controls the mode in which ray tracing scene is built:\n")
	TEXT(" 0: Fast build\n")
	TEXT(" 1: Fast trace (default)\n"),
	ECVF_RenderThreadSafe | ECVF_Scalability
);

static TAutoConsoleVariable<bool> CVarRayTracingSceneUseTracingFeedback(
	TEXT("r.RayTracing.Scene.UseTracingFeedback"),
	false,
	TEXT("When set to true, will only schedule updates of dynamic geometry instances that were hit in the previous frame."),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<bool> CVarRayTracingSceneTracingFeedbackFreeze(
	TEXT("r.RayTracing.Scene.TracingFeedback.Freeze"),
	false,
	TEXT("Freeze the set of dynamic geometries hit by rays for debugging."),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<bool> CVarRayTracingSceneBatchedBuild(
	TEXT("r.RayTracing.Scene.BatchedBuild"),
	true,
	TEXT("Whether to batch TLAS builds. Should be kept enabled since batched builds reduce barriers on GPU."),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<bool> CVarRayTracingSceneCompactInstances(
	TEXT("r.RayTracing.Scene.CompactInstances"),
	false,
	TEXT("Whether to compact the instance buffer so it only contains active instances.\n")
	TEXT("On platforms that don't support indirect TLAS build this requires doing a GPU->CPU readback, ")
	TEXT("which lead so instances missing from TLAS due to the extra latency.\n")
	TEXT("r.RayTracing.Scene.CompactInstances.Min and r.RayTracing.Scene.CompactInstances.Margin can be used to avoid those issues."),
	ECVF_RenderThreadSafe | ECVF_Scalability
);

static TAutoConsoleVariable<int32> CVarRayTracingSceneCompactInstancesMin(
	TEXT("r.RayTracing.Scene.CompactInstances.Min"),
	0,
	TEXT("Minimum of instances in the instance buffer when using compaction.\n")
	TEXT("Should be set to the expected high water mark to avoid issues on platforms that don't support indirect TLAS build."),
	ECVF_RenderThreadSafe
);

static TAutoConsoleVariable<int32> CVarRayTracingSceneCompactInstancesMargin(
	TEXT("r.RayTracing.Scene.CompactInstances.Margin"),
	5000,
	TEXT("Margin applied on top of lastest number of active instances readback from GPU to avoid issues when number instances increases from frame to frame."),
	ECVF_RenderThreadSafe
);

#if !UE_BUILD_SHIPPING

static bool GRayTracingSerializeSceneNextFrame = false;

static FAutoConsoleCommand RayTracingSerializeSceneCmd(
	TEXT("r.RayTracing.Scene.SerializeOnce"),
	TEXT("Serialize Ray Tracing Scene to disk."),
	FConsoleCommandDelegate::CreateStatic([] { GRayTracingSerializeSceneNextFrame = true; }));

#endif

bool CanUseRayTracingFeedback(EShaderPlatform ShaderPlatform)
{
	// TODO: For now Feedback is limited to inline passes
	return CVarRayTracingSceneUseTracingFeedback.GetValueOnAnyThread() && CanUseInlineRayTracing(ShaderPlatform);
}

bool IsRayTracingFeedbackEnabled(const FSceneViewFamily& ViewFamily)
{
	// Ray traced overlays (path tracer, debug view modes) don't mark hits, so feedback would skip updates of geometry they trace.
	return !HasRayTracedOverlay(ViewFamily) && CanUseRayTracingFeedback(ViewFamily.GetShaderPlatform());
}

bool IsRayTracingSceneCompactInstancesEnabled()
{
	return CVarRayTracingSceneCompactInstances.GetValueOnRenderThread();
}

static TAutoConsoleVariable<int32> CVarRayTracingSceneInstanceStats(
	TEXT("r.RayTracing.Scene.InstanceStats"),
	0,
	TEXT("Ray tracing scene counters, shown by 'stat RayTracingScene' and reported to trace (RayTracingScene/*) and CSV (RayTracing category).\n")
	TEXT(" 0: basic counters, which cost no per-instance work (default)\n")
	TEXT(" 1: also counters that scan visible instances"),
	ECVF_RenderThreadSafe
);

// Sorted by stat name, so the two-digit number in each name sets the display order.
DECLARE_STATS_GROUP_SORTBYNAME(TEXT("RayTracingScene"), STATGROUP_RayTracingScene, STATCAT_Advanced);

CSV_DECLARE_CATEGORY_EXTERN(RayTracing);

// Each counter is a stat in STATGROUP_RayTracingScene plus a trace counter and a CSV stat named without the order number,
// so it is visible in every build that has one of them.
// The trace counters are unchecked so every frame emits a sample: a checked counter skips unchanged values,
// so a trace started while a value is steady would not show that counter until the value changes.
#define UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(Order, Name, Description) \
	DECLARE_DWORD_COUNTER_STAT(TEXT(Description), STAT_RayTracingScene##Order##_##Name, STATGROUP_RayTracingScene); \
	TRACE_DECLARE_UNCHECKED_INT_COUNTER(RayTracingScene_##Name, TEXT("RayTracingScene/" #Name))

#define UE_RAYTRACING_SCENE_DECLARE_FLOAT_STAT(Order, Name, Description) \
	DECLARE_FLOAT_COUNTER_STAT(TEXT(Description), STAT_RayTracingScene##Order##_##Name, STATGROUP_RayTracingScene); \
	TRACE_DECLARE_UNCHECKED_FLOAT_COUNTER(RayTracingScene_##Name, TEXT("RayTracingScene/" #Name))

#define UE_RAYTRACING_SCENE_SET_DWORD_STAT(Order, Name, Value) \
	SET_DWORD_STAT(STAT_RayTracingScene##Order##_##Name, uint32(Value)); \
	TRACE_COUNTER_SET(RayTracingScene_##Name, int64(Value)); \
	CSV_CUSTOM_STAT(RayTracing, RayTracingScene_##Name, int32(Value), ECsvCustomStatOp::Set)

#define UE_RAYTRACING_SCENE_SET_FLOAT_STAT(Order, Name, Value) \
	SET_FLOAT_STAT(STAT_RayTracingScene##Order##_##Name, float(Value)); \
	TRACE_COUNTER_SET(RayTracingScene_##Name, double(Value)); \
	CSV_CUSTOM_STAT(RayTracing, RayTracingScene_##Name, float(Value), ECsvCustomStatOp::Set)

// Counts are totals over every scene, scene renderer, layer and view of the frame; a TLAS instance is one transform.
// Stats marked (1) need r.RayTracing.Scene.InstanceStats >= 1, and are 0 otherwise. The sub-items of TLAS Instances only add up with them.

// Sent to the build command: Cached + Transient + Nanite + Nanite Append (Reserved), including inactive (culled) instances.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(00, TLASInstances,                   "TLAS Instances");
// Survived per-instance culling, including the Nanite assembly part instances actually appended on the GPU.
// Read back from the GPU, so a few frames late; views without view state never get a readback and count as 0.
// Without STATS, only reported when r.RayTracing.Scene.CompactInstances is on.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(01, ActiveTLASInstances,             "   Active");
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(02, CachedTLASInstances,             "   Cached (1)");
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(03, TransientTLASInstances,          "   Transient (1)");
// Nanite ray tracing instances known on the CPU. Assembly part instances are appended on the GPU and not counted here.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(04, NaniteTLASInstances,             "   Nanite");
// Slots reserved for the assembly part instances appended on the GPU
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(05, NaniteAppendTLASInstances,       "   Nanite Append (Reserved)");

// Primitives that passed ray tracing culling, counted once per view.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(10, VisiblePrimitives,               "Visible Primitives");
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(11, VisibleStaticPrimitives,         "   Static");
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(12, VisibleDynamicPrimitives,        "   Dynamic");

// Instances the static gather produced from the visible static primitives, before transient instances are built.
// Primitives with no usable instance this frame (Nanite not ready, LOD not resident, no SBT allocation) produce none.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(15, VisibleStaticInstances,          "Visible Static Instances");
// Main and decal instances count separately.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(16, VisibleCachedStaticInstances,    "   Cached");
// Instances of the LOD each uncached primitive selected.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(17, VisibleUncachedStaticInstances,  "   Uncached");

UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(20, CachedInstances,                 "Cached Instances");
// Live records plus free slots: the size of the persistent record buffer.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(21, CachedInstanceRecords,           "   Records (incl. Free)");
// Changes since the scene's previous ray tracing frame. Additions and geometry updates dirty a persistent record before the next upload.
// Frames without ray tracing carry their changes over, so the first ray tracing frame after a load can show a large count.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(24, CachedInstancesAdded,            "   Added");
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(25, CachedInstancesFreed,            "   Freed");
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(26, CachedInstanceGeometryUpdates,   "   Geometry Updates");
// Persistent records scattered to the GPU this frame.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(28, PersistentRecordsUploaded,       "   Persistent Records Uploaded");

UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(30, TransientInstances,              "Transient Instances");
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(31, TransientStaticInstances,        "   Static");
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(32, TransientDynamicInstances,       "   Dynamic");

// Unique geometries of the visible instances of each layer/view's regular instance stream (what the TLAS build references).
// Nanite ray tracing BLASes are resolved on the GPU and are not counted.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(40, ReferencedGeometries,            "Referenced Geometries");
// Geometry table slots, including free ones. Each geometry referenced by a cached instance has a slot; Nanite ray tracing instances hold none.
// Each layer/view writes a BLAS address for every slot per frame.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(41, GeometryTableSize,               "Geometry Table Size");
// Slots in use: unique geometries of all cached instances, visible or not.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(42, GeometryTableUsedSlots,          "   Used");

// Instance descriptors, instance groups, CPU transforms, persistent instance groups and records, excluding BLAS addresses
// (8 bytes per address list entry: every geometry slot, plus the geometries without one).
UE_RAYTRACING_SCENE_DECLARE_FLOAT_STAT(50, InstanceUploadKB,                "Instance Upload (KB)");
// Visibility groups of persistent records, one dispatched thread group each.
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(51, PersistentInstanceGroups,        "Persistent Instance Groups");
// TLAS instances written from persistent records (regular and Nanite streams) over the threads their groups dispatch.
// Lowered by sparse visibility within the 64-record windows of the cached section (including free entries, which are never visible),
// by multi-transform records with few transforms (each takes a whole group), and by multi-transform records splitting a window
// into separate groups. Culled instances still count, as they still take a thread. 0 when there are no persistent groups.
UE_RAYTRACING_SCENE_DECLARE_FLOAT_STAT(52, PersistentLaneUtilization,       "   Lane Utilization (%)");

UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(60, FeedbackVisibleGeometries,       "Feedback Visible Geometries");
UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT(61, FeedbackAge,                     "   Age (Frames)");

#undef UE_RAYTRACING_SCENE_DECLARE_DWORD_STAT
#undef UE_RAYTRACING_SCENE_DECLARE_FLOAT_STAT

#if STATS || COUNTERSTRACE_ENABLED || CSV_PROFILER_STATS

namespace UE::RayTracingScene::Private
{
	// Totals of every FRayTracingScene::SubmitStats() since the last publish. Render thread only.
	struct FFrameStats
	{
		uint64 NumTLASInstances = 0;
		uint64 NumActiveTLASInstances = 0;
		uint64 NumCachedTLASInstances = 0;
		uint64 NumTransientTLASInstances = 0;
		uint64 NumNaniteTLASInstances = 0;
		uint64 NumNaniteAppendTLASInstances = 0;

		uint64 NumStaticPrimitives = 0;
		uint64 NumDynamicPrimitives = 0;
		uint64 NumCachedStaticInstances = 0;
		uint64 NumUncachedStaticInstances = 0;

		uint64 NumCachedInstances = 0;
		uint64 NumCachedInstanceRecords = 0;
		uint64 NumCachedInstancesAdded = 0;
		uint64 NumCachedInstancesFreed = 0;
		uint64 NumCachedInstanceGeometryUpdates = 0;
		uint64 NumPersistentRecordsUploaded = 0;
		uint64 NumPersistentInstanceGroups = 0;
		uint64 NumPersistentTLASInstances = 0;

		uint64 NumTransientStaticInstances = 0;
		uint64 NumTransientDynamicInstances = 0;

		uint64 NumReferencedGeometries = 0;
		uint64 NumGeometryTableSlots = 0;
		uint64 NumUsedGeometryTableSlots = 0;
		uint64 InstanceUploadBytes = 0;

		uint64 NumFeedbackVisibleGeometries = 0;
		uint64 MaxFeedbackAge = 0;
	};

	static FFrameStats GFrameStats;

	// Advanced by every publish, starting above the initial FRayTracingScene::StatsFrame so a new scene counts its cached instances.
	static uint32 GStatsFrame = 1;

	static FDelegateHandle GPublishFrameStatsHandle;

	// Publishes once per render thread frame, so the counters hold the whole frame whatever the number of scenes and renderers,
	// and drop to 0 in frames that don't render ray tracing.
	static void PublishFrameStats()
	{
		check(IsInRenderingThread());

		const FFrameStats& Stats = GFrameStats;

		// The instance builders only write the active count in STATS builds or when compacting (see FRayTracingScene::Update()), so otherwise the readback holds 0.
#if STATS
		const bool bActiveCountValid = true;
#else
		const bool bActiveCountValid = IsRayTracingSceneCompactInstancesEnabled();
#endif

		UE_RAYTRACING_SCENE_SET_DWORD_STAT(00, TLASInstances, Stats.NumTLASInstances);

		if (bActiveCountValid)
		{
			UE_RAYTRACING_SCENE_SET_DWORD_STAT(01, ActiveTLASInstances, Stats.NumActiveTLASInstances);
		}

		UE_RAYTRACING_SCENE_SET_DWORD_STAT(02, CachedTLASInstances, Stats.NumCachedTLASInstances);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(03, TransientTLASInstances, Stats.NumTransientTLASInstances);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(04, NaniteTLASInstances, Stats.NumNaniteTLASInstances);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(05, NaniteAppendTLASInstances, Stats.NumNaniteAppendTLASInstances);

		UE_RAYTRACING_SCENE_SET_DWORD_STAT(10, VisiblePrimitives, Stats.NumStaticPrimitives + Stats.NumDynamicPrimitives);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(11, VisibleStaticPrimitives, Stats.NumStaticPrimitives);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(12, VisibleDynamicPrimitives, Stats.NumDynamicPrimitives);

		UE_RAYTRACING_SCENE_SET_DWORD_STAT(15, VisibleStaticInstances, Stats.NumCachedStaticInstances + Stats.NumUncachedStaticInstances);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(16, VisibleCachedStaticInstances, Stats.NumCachedStaticInstances);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(17, VisibleUncachedStaticInstances, Stats.NumUncachedStaticInstances);

		UE_RAYTRACING_SCENE_SET_DWORD_STAT(20, CachedInstances, Stats.NumCachedInstances);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(21, CachedInstanceRecords, Stats.NumCachedInstanceRecords);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(24, CachedInstancesAdded, Stats.NumCachedInstancesAdded);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(25, CachedInstancesFreed, Stats.NumCachedInstancesFreed);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(26, CachedInstanceGeometryUpdates, Stats.NumCachedInstanceGeometryUpdates);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(28, PersistentRecordsUploaded, Stats.NumPersistentRecordsUploaded);

		UE_RAYTRACING_SCENE_SET_DWORD_STAT(30, TransientInstances, Stats.NumTransientStaticInstances + Stats.NumTransientDynamicInstances);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(31, TransientStaticInstances, Stats.NumTransientStaticInstances);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(32, TransientDynamicInstances, Stats.NumTransientDynamicInstances);

		UE_RAYTRACING_SCENE_SET_DWORD_STAT(40, ReferencedGeometries, Stats.NumReferencedGeometries);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(41, GeometryTableSize, Stats.NumGeometryTableSlots);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(42, GeometryTableUsedSlots, Stats.NumUsedGeometryTableSlots);

		UE_RAYTRACING_SCENE_SET_FLOAT_STAT(50, InstanceUploadKB, double(Stats.InstanceUploadBytes) / 1024.0);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(51, PersistentInstanceGroups, Stats.NumPersistentInstanceGroups);

		const uint64 NumPersistentThreads = Stats.NumPersistentInstanceGroups * GRayTracingInstanceGroupSize;
		UE_RAYTRACING_SCENE_SET_FLOAT_STAT(52, PersistentLaneUtilization, NumPersistentThreads > 0 ? 100.0 * double(Stats.NumPersistentTLASInstances) / double(NumPersistentThreads) : 0.0);

		UE_RAYTRACING_SCENE_SET_DWORD_STAT(60, FeedbackVisibleGeometries, Stats.NumFeedbackVisibleGeometries);
		UE_RAYTRACING_SCENE_SET_DWORD_STAT(61, FeedbackAge, Stats.MaxFeedbackAge);

		GFrameStats = {};
		++GStatsFrame;
	}
}

#endif // STATS || COUNTERSTRACE_ENABLED || CSV_PROFILER_STATS

#undef UE_RAYTRACING_SCENE_SET_DWORD_STAT
#undef UE_RAYTRACING_SCENE_SET_FLOAT_STAT

const FRayTracingScene::FInstanceHandle FRayTracingScene::INVALID_INSTANCE_HANDLE = FInstanceHandle();
const FRayTracingScene::FViewHandle FRayTracingScene::INVALID_VIEW_HANDLE = FViewHandle();

using FInstanceBufferStats = uint32;

FRayTracingScene::FRayTracingScene()
{
	const uint8 NumLayers = uint8(ERayTracingSceneLayer::NUM);
	Layers.AddDefaulted(NumLayers);

	for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
	{
		FLayer& Layer = Layers[LayerIndex];
		Layer.Name = FName(FString::Printf(TEXT("RayTracingScene_Layer%u"), LayerIndex));
	}
}

FRayTracingScene::~FRayTracingScene()
{
	ReleaseFeedbackReadbackBuffers();
	ReleaseReadbackBuffers();
}

void FRayTracingScene::BuildInitializationData(bool bUseLightingChannels, bool bForceOpaque, bool bDisableTriangleCull)
{
	const uint8 NumLayers = uint8(ERayTracingSceneLayer::NUM);

	InstanceFlagModifiers = ERayTracingInstanceFlagModifiers::None;
	InstanceFlagModifiers |= bUseLightingChannels ? ERayTracingInstanceFlagModifiers::LightingChannels : ERayTracingInstanceFlagModifiers::None;
	InstanceFlagModifiers |= bForceOpaque ? ERayTracingInstanceFlagModifiers::ForceOpaque : ERayTracingInstanceFlagModifiers::None;
	InstanceFlagModifiers |= bDisableTriangleCull ? ERayTracingInstanceFlagModifiers::DisableTriangleCull : ERayTracingInstanceFlagModifiers::None;

	for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
	{
		FLayer& Layer = Layers[LayerIndex];

		for (int32 ViewIndex : CurrentRendererViewIndices)
		{
			FLayerView& LayerView = Layer.Views[ViewIndex];

			FRayTracingInstanceStreamInitializer Initializer;
			Initializer.Instances = Layer.Instances;
			Initializer.PreViewTranslation = ViewParameters[ViewIndex].PreViewTranslation;
			Initializer.bUseLightingChannels = bUseLightingChannels;
			Initializer.bForceOpaque = bForceOpaque;
			Initializer.bDisableTriangleCull = bDisableTriangleCull;

			// Regular instances
			{
				FRayTracingInstanceStreamInitializer RegularInitializer = Initializer;
				RegularInitializer.VisibleInstances = LayerView.VisibleInstances;

				FRayTracingInstanceStreamRecords& PersistentRecords = RegularInitializer.PersistentRecords.Emplace();
				PersistentRecords.MultiTransformMask = &Layer.MultiTransformMask;
				PersistentRecords.GeometryTable = &GeometryTable;
				PersistentRecords.CachedGeometrySlots = Layer.CachedGeometrySlots;
				PersistentRecords.bWriteRecordGeometryIndices = bTracingFeedbackEnabled;

				LayerView.InstanceStream.Init(MoveTemp(RegularInitializer));
			}

			// NaniteRT instances
			if (LayerView.VisibleNaniteInstances.Find(true) != INDEX_NONE)
			{
				LayerView.NaniteInstanceStreamData = {};

				if (bTracingFeedbackEnabled)
				{
					// Nanite RT instances resolve their geometry on the GPU, so they have no ReferencedGeometries entry.
					// RayTracingFeedback.usf keys off this sentinel to skip them.
					TArray<uint32>& InstanceGeometryIndices = LayerView.InstanceStream.GetData().InstanceGeometryIndices;
					for (TConstSetBitIterator BitIt(LayerView.VisibleNaniteInstances); BitIt; ++BitIt)
					{
						InstanceGeometryIndices[BitIt.GetIndex()] = UINT32_MAX;
					}
				}

				Initializer.VisibleInstances = LayerView.VisibleNaniteInstances;

				BuildRayTracingNaniteInstanceStreamData(MoveTemp(Initializer), Layer.MultiTransformMask, LayerView.NaniteInstanceStreamData);
			}
		}
	}

	bInitializationDataBuilt = true;
}

#if STATS || COUNTERSTRACE_ENABLED || CSV_PROFILER_STATS
// Instance data uploaded every frame for one instance stream: descriptors, instance groups, CPU transforms and persistent instance groups.
static uint64 GetInstanceStreamUploadBytes(const FRayTracingInstanceStreamData& Data)
{
	const uint64 NumInstanceDescriptors = uint64(Data.NumGPUInstanceDescriptors) + Data.NumCPUInstanceDescriptors;
	const uint64 NumInstanceGroups = uint64(Data.NumGPUInstanceGroups) + Data.NumCPUInstanceGroups;

	return NumInstanceDescriptors * sizeof(FRayTracingInstanceDescriptor)
		+ NumInstanceGroups * sizeof(FRayTracingInstanceGroup)
		+ uint64(Data.NumTransformsToUpload) * 3 * sizeof(FVector4f)
		+ uint64(Data.PersistentInstanceGroups.Num()) * sizeof(FRayTracingPersistentInstanceGroup);
}
#endif // STATS || COUNTERSTRACE_ENABLED || CSV_PROFILER_STATS

void FRayTracingScene::SubmitStats(const RayTracing::FGatherStats& GatherStats)
{
#if STATS || COUNTERSTRACE_ENABLED || CSV_PROFILER_STATS
	using namespace UE::RayTracingScene::Private;

	TRACE_CPUPROFILER_EVENT_SCOPE(FRayTracingScene::SubmitStats);

	check(IsInRenderingThread());

	if (!GPublishFrameStatsHandle.IsValid())
	{
		GPublishFrameStatsHandle = FCoreDelegates::OnEndFrameRT.AddStatic(&PublishFrameStats);
	}

	const bool bScanVisibleInstances = CVarRayTracingSceneInstanceStats.GetValueOnRenderThread() >= 1;

	FFrameStats& Stats = GFrameStats;

	Stats.NumStaticPrimitives += GatherStats.NumStaticPrimitives;
	Stats.NumDynamicPrimitives += GatherStats.NumDynamicPrimitives;
	Stats.NumCachedStaticInstances += GatherStats.NumCachedStaticInstances;
	Stats.NumUncachedStaticInstances += GatherStats.NumUncachedStaticInstances;

	Stats.NumCachedInstancesAdded += NumCachedInstancesAdded;
	Stats.NumCachedInstancesFreed += NumCachedInstancesFreed;
	Stats.NumCachedInstanceGeometryUpdates += NumCachedInstanceGeometryUpdates;
	NumCachedInstancesAdded = 0;
	NumCachedInstancesFreed = 0;
	NumCachedInstanceGeometryUpdates = 0;

	// Dirty records are uploaded by the first Update() of the frame and later renderers find nothing dirty,
	// unless the instance flag modifiers changed in between, which re-uploads every record.
	Stats.InstanceUploadBytes += uint64(NumPersistentRecordsUploaded) * sizeof(FRayTracingPersistentInstanceRecord);
	Stats.NumPersistentRecordsUploaded += NumPersistentRecordsUploaded;
	NumPersistentRecordsUploaded = 0;

	const bool bCountCachedInstances = StatsFrame != GStatsFrame;
	StatsFrame = GStatsFrame;

	if (bCountCachedInstances)
	{
		Stats.NumGeometryTableSlots += GeometryTable.GetNumSlots();
		Stats.NumUsedGeometryTableSlots += GeometryTable.GetNumLiveSlots();

		// The set is per scene, so it's counted once per scene, from the status of the scene's first renderer this frame.
		if (TracingFeedbackStatus.bEnabled)
		{
			Stats.NumFeedbackVisibleGeometries += TracingFeedbackStatus.NumVisibleGeometries;
			Stats.MaxFeedbackAge = FMath::Max(Stats.MaxFeedbackAge, TracingFeedbackStatus.Age);
		}
	}

	for (const FLayer& Layer : Layers)
	{
		const int32 CachedSectionSize = int32(Layer.GetCachedInstanceSectionSize());

		if (bCountCachedInstances)
		{
			Stats.NumCachedInstances += Layer.NumCachedInstances;
			Stats.NumCachedInstanceRecords += CachedSectionSize;
		}

		Stats.NumTransientStaticInstances += Layer.NumTransientStaticInstances;
		Stats.NumTransientDynamicInstances += Layer.NumTransientDynamicInstances;

		for (int32 ViewIndex : CurrentRendererViewIndices)
		{
			const FLayerView& LayerView = Layer.Views[ViewIndex];
			const FRayTracingInstanceStreamData& StreamData = LayerView.InstanceStream.GetData();
			const uint32 NumNaniteInstances = GetNumNaniteInstances(LayerView);

			Stats.NumTLASInstances += LayerView.MaxNumInstances;
			// NumActiveInstances is from a readback of an earlier frame, which could have had more instances.
			Stats.NumActiveTLASInstances += FMath::Min(LayerView.NumActiveInstances, LayerView.MaxNumInstances);
			Stats.NumNaniteTLASInstances += NumNaniteInstances;
			// Update() sizes the TLAS as the regular stream plus the Nanite instances plus the append slots.
			Stats.NumNaniteAppendTLASInstances += LayerView.MaxNumInstances - LayerView.InstanceStream.GetNumTLASInstances() - NumNaniteInstances;
			Stats.NumReferencedGeometries += StreamData.ReferencedGeometries.Num();
			Stats.InstanceUploadBytes += GetInstanceStreamUploadBytes(StreamData);
			Stats.NumPersistentInstanceGroups += StreamData.PersistentInstanceGroups.Num() + LayerView.NaniteInstanceStreamData.PersistentInstanceGroups.Num();
			Stats.NumPersistentTLASInstances += StreamData.NumPersistentTLASInstances + LayerView.NaniteInstanceStreamData.NumPersistentTLASInstances;
			Stats.InstanceUploadBytes += GetInstanceStreamUploadBytes(LayerView.NaniteInstanceStreamData);

			if (bScanVisibleInstances)
			{
				// Cached and transient instances share the regular stream, so its TLAS instances are split by scanning the visible cached section.
				uint64 NumViewCachedTLASInstances = 0;

				for (TConstSetBitIterator BitIt(LayerView.VisibleInstances); BitIt && BitIt.GetIndex() < CachedSectionSize; ++BitIt)
				{
					NumViewCachedTLASInstances += Layer.Instances[BitIt.GetIndex()].NumTransforms;
				}

				Stats.NumCachedTLASInstances += NumViewCachedTLASInstances;
				Stats.NumTransientTLASInstances += StreamData.NumTLASInstances - NumViewCachedTLASInstances;
			}
		}
	}
#endif // STATS || COUNTERSTRACE_ENABLED || CSV_PROFILER_STATS
}

FRayTracingScene::FViewHandle FRayTracingScene::AddView(uint32 ViewKey)
{
	if (ViewIndexMap.Contains(ViewKey))
	{
		const int32 ViewIndex = ViewIndexMap[ViewKey];
		check(ActiveViews.IsValidIndex(ViewIndex) && ActiveViews[ViewIndex] == ViewIndex && ViewParameters[ViewIndex].ViewKey == ViewKey);
		CurrentRendererViewIndices.AddUnique(ViewIndex);
		return FViewHandle(ViewIndex);
	}

	const int32 ViewIndex = ActiveViews.Add(0);
	ActiveViews[ViewIndex] = ViewIndex;
	CurrentRendererViewIndices.Add(ViewIndex);

	if (ViewKey == 0)
	{
		// Transient View (eg: no ViewState) are removed at the end of the frame
		TransientViewIndices.Add(ViewIndex);
	}
	else
	{
		ViewIndexMap.Add(ViewKey, ViewIndex);
	}

	if (ViewParameters.Num() < ViewIndex + 1)
	{
		ViewParameters.SetNum(ViewIndex + 1);
	}

	ViewParameters[ViewIndex].ViewKey = ViewKey;

	const uint8 NumLayers = uint8(ERayTracingSceneLayer::NUM);
	for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
	{
		FLayer& Layer = Layers[LayerIndex];

		if (Layer.Views.Num() < ViewIndex + 1)
		{
			Layer.Views.SetNum(ViewIndex + 1);
		}
	}

	return FViewHandle(ViewIndex);
}

void FRayTracingScene::RemoveView(uint32 ViewKey)
{
	if (!ViewIndexMap.Contains(ViewKey))
	{
		return;
	}

	const int32 ViewIndex = ViewIndexMap[ViewKey];
	check(ActiveViews.IsValidIndex(ViewIndex) && ActiveViews[ViewIndex] == ViewIndex);

	// clear ViewIndex in Layers Views
	const uint8 NumLayers = uint8(ERayTracingSceneLayer::NUM);
	for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
	{
		FLayer& Layer = Layers[LayerIndex];
		Layer.Views[ViewIndex] = {};
	}

	ViewParameters[ViewIndex] = {};

	ActiveViews.RemoveAt(ViewIndex);
	ViewIndexMap.Remove(ViewKey);
	CurrentRendererViewIndices.Remove(ViewIndex);
}

void FRayTracingScene::SetViewParams(FViewHandle ViewHandle, const FViewMatrices& ViewMatrices, const FRayTracingCullingParameters& CullingParameters)
{
	ViewParameters[ViewHandle].CullingParameters = &CullingParameters;
	ViewParameters[ViewHandle].PreViewTranslation = ViewMatrices.GetPreViewTranslation();
}

void FRayTracingScene::Update(FRDGBuilder& GraphBuilder, FSceneUniformBuffer& SceneUniformBuffer, const FGPUScene* GPUScene, ERDGPassFlags ComputePassFlags)
{
	// Round up buffer sizes to some multiple to avoid pathological growth reallocations.
	static constexpr uint32 AllocationGranularity = 8 * 1024;
	static constexpr uint64 BufferAllocationGranularity = 16 * 1024 * 1024;

	TRACE_CPUPROFILER_EVENT_SCOPE(FRayTracingScene::Update);
	QUICK_SCOPE_CYCLE_COUNTER(STAT_RayTracingScene_Update);

	const ERayTracingAccelerationStructureFlags BuildFlags = CVarRayTracingSceneBuildMode.GetValueOnRenderThread()
		? ERayTracingAccelerationStructureFlags::FastTrace
		: ERayTracingAccelerationStructureFlags::FastBuild;

	checkf(bInitializationDataBuilt, TEXT("BuildInitializationData(...) must be called before Update(...)."));

	bCreatedThisRender = true;
	bUsedThisFrame = true;

	// Before Build() and SubmitStats() read NumActiveInstances.
	ProcessStatsReadbacks();

	FRHICommandListBase& RHICmdList = GraphBuilder.RHICmdList;

	const uint8 NumLayers = uint8(ERayTracingSceneLayer::NUM);
	const uint32 MaxNumViews = ActiveViews.GetMaxIndex();

	FRDGBufferUAVRef InstanceStatsBufferUAV = nullptr;
	{
		// one counter per layer in the stats buffer
		FRDGBufferDesc InstanceStatsBufferDesc = FRDGBufferDesc::CreateStructuredDesc(sizeof(FInstanceBufferStats), NumLayers * MaxNumViews);
		InstanceStatsBufferDesc.Usage |= EBufferUsageFlags::SourceCopy | EBufferUsageFlags::DrawIndirect;

		InstanceStatsBuffer = GraphBuilder.CreateBuffer(InstanceStatsBufferDesc, TEXT("FRayTracingScene::InstanceStatsBuffer"));
		InstanceStatsBufferUAV = GraphBuilder.CreateUAV(InstanceStatsBuffer);

		AddClearUAVPass(GraphBuilder, InstanceStatsBufferUAV, 0, ComputePassFlags);
	}

	const bool bCompactInstanceBuffer = IsRayTracingSceneCompactInstancesEnabled();
	const bool bNaniteRayTracingCLAS = Nanite::GetRayTracingMode() == Nanite::ERayTracingMode::CLAS;

	if (PersistentRecordFlagModifiers != InstanceFlagModifiers)
	{
		// Records bake the flag modifiers, so every one of them is rebuilt. Renderers that disagree on the modifiers within a frame pay this each time.
		// Only live records that weren't already dirty are extra work (new records are dirty from AddCachedInstance, so a new scene logs nothing).
		int32 NumRebuiltRecords = 0;

		for (FLayer& Layer : Layers)
		{
			// Freed entries are never dirty, so the set bits are all live records.
			NumRebuiltRecords += int32(Layer.NumCachedInstances) - Layer.DirtyRecords.CountSetBits();
			Layer.DirtyRecords.SetRange(0, Layer.DirtyRecords.Num(), true);
		}

		if (NumRebuiltRecords > 0)
		{
			UE_LOGF(LogRenderer, Log, "Rebuilding %d persistent ray tracing instance records due to instance flag modifier changes (0x%x -> 0x%x).",
				NumRebuiltRecords, uint32(PersistentRecordFlagModifiers), uint32(InstanceFlagModifiers));
		}

		PersistentRecordFlagModifiers = InstanceFlagModifiers;
	}

	for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
	{
		FLayer& Layer = Layers[LayerIndex];

		FRDGBufferRef PersistentRecordsBuffer = UploadPersistentInstanceRecords(GraphBuilder, Layer);

		for (int32 ViewIndex : CurrentRendererViewIndices)
		{
			FLayerView& LayerView = Layer.Views[ViewIndex];

			const uint32 NumNaniteInstances = GetNumNaniteInstances(LayerView);
			checkf(NumNaniteInstances == 0 || bNaniteRayTracingCLAS, TEXT("Nanite instances are only expected when using CLAS mode."));

			const uint32 NumAppendInstances = NumNaniteInstances > 0 ? Nanite::GRayTracingManager.GetNumAppendInstances() : 0;
			
			const uint32 NumTLASInstances = LayerView.InstanceStream.GetNumTLASInstances() + NumNaniteInstances + NumAppendInstances;

			LayerView.MaxNumInstances = NumTLASInstances;

			const uint32 NumTLASInstancesAligned = FMath::DivideAndRoundUp(FMath::Max(NumTLASInstances, 1U), AllocationGranularity) * AllocationGranularity;

			// Allocate RHI object if current one is too small or significantly larger than what we need.
			if(LayerView.RayTracingSceneRHI == nullptr
				|| NumTLASInstancesAligned > LayerView.RayTracingSceneRHI->GetInitializer().MaxNumInstances
				|| NumTLASInstancesAligned < LayerView.RayTracingSceneRHI->GetInitializer().MaxNumInstances / 2)
			{
				FRayTracingSceneInitializer Initializer;
				Initializer.DebugName = Layer.Name; // TODO: also include ViewIndex in the name
				Initializer.MaxNumInstances = NumTLASInstancesAligned;
				Initializer.BuildFlags = BuildFlags;
				LayerView.RayTracingSceneRHI = RHICreateRayTracingScene(MoveTemp(Initializer));
			}

			FRayTracingAccelerationStructureSize SizeInfo = LayerView.RayTracingSceneRHI->GetSizeInfo();
			SizeInfo.ResultSize = FMath::DivideAndRoundUp(FMath::Max(SizeInfo.ResultSize, 1ull), BufferAllocationGranularity) * BufferAllocationGranularity;

			// Allocate GPU buffer if current one is too small or significantly larger than what we need.
			if (!LayerView.RayTracingScenePooledBuffer.IsValid()
				|| SizeInfo.ResultSize > LayerView.RayTracingScenePooledBuffer->GetSize()
				|| SizeInfo.ResultSize < LayerView.RayTracingScenePooledBuffer->GetSize() / 2)
			{
				FRDGBufferDesc Desc = FRDGBufferDesc::CreateBufferDesc(1, uint32(SizeInfo.ResultSize));
				Desc.Usage = EBufferUsageFlags::AccelerationStructure;

				LayerView.RayTracingScenePooledBuffer = AllocatePooledBuffer(Desc, TEXT("FRayTracingScene::SceneBuffer"));
			}

			LayerView.RayTracingSceneBufferRDG = GraphBuilder.RegisterExternalBuffer(LayerView.RayTracingScenePooledBuffer);
			LayerView.RayTracingSceneBufferSRV = GraphBuilder.CreateSRV(FRDGBufferSRVDesc(LayerView.RayTracingSceneBufferRDG, LayerView.RayTracingSceneRHI, 0));

			{
				const uint64 ScratchAlignment = GRHIRayTracingScratchBufferAlignment;
				FRDGBufferDesc ScratchBufferDesc;
				ScratchBufferDesc.Usage = EBufferUsageFlags::RayTracingScratch | EBufferUsageFlags::StructuredBuffer;
				ScratchBufferDesc.BytesPerElement = uint32(ScratchAlignment);
				ScratchBufferDesc.NumElements = uint32(FMath::DivideAndRoundUp(SizeInfo.BuildScratchSize, ScratchAlignment));

				LayerView.BuildScratchBuffer = GraphBuilder.CreateBuffer(ScratchBufferDesc, TEXT("FRayTracingScene::ScratchBuffer"));
			}

			{
				FRDGBufferDesc InstanceBufferDesc;
				InstanceBufferDesc.Usage = EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource | EBufferUsageFlags::StructuredBuffer;
				InstanceBufferDesc.BytesPerElement = GRHIRayTracingInstanceDescriptorSize;
				InstanceBufferDesc.NumElements = NumTLASInstancesAligned;

				LayerView.InstanceBuffer = GraphBuilder.CreateBuffer(InstanceBufferDesc, TEXT("FRayTracingScene::InstanceBuffer"));

				// Two cases leave slots of the built range unwritten and so require a clear:
				// - compaction without indirect build support, where only active instances are written;
				// - an append range, of which only the instances the GPU produced this frame are written.
				// A non-compacted build covers the whole allocated range, so stale descriptors would otherwise end up in the TLAS.
				const bool bClearInstanceBuffer = bCompactInstanceBuffer
					? !GRHIGlobals.RayTracing.SupportsBuildTopLevelAccelerationStructureIndirect
					: NumAppendInstances > 0;

				if (bClearInstanceBuffer)
				{
					AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(LayerView.InstanceBuffer), 0, ComputePassFlags);
				}
			}
			
			if(GRHIGlobals.RayTracing.RequiresSeparateHitGroupContributionsBuffer)
			{
				FRDGBufferDesc HitGroupContributionsDesc;
				HitGroupContributionsDesc.Usage = EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource | EBufferUsageFlags::StructuredBuffer;
				HitGroupContributionsDesc.BytesPerElement = 4;
				HitGroupContributionsDesc.NumElements = NumTLASInstancesAligned;
				
				LayerView.HitGroupContributionsBuffer = GraphBuilder.CreateBuffer(HitGroupContributionsDesc, TEXT("FRayTracingScene::HitGroupContributionsBuffer"));

				// The acceleration structure header stores this buffer's raw GPU address and dereferences it
				// during traversal, long after the build pass RDG sees. Transient aliasing would hand the
				// range to another resource while the TLAS still points at it.
				GraphBuilder.ConvertToExternalBuffer(LayerView.HitGroupContributionsBuffer);
			}

			// Feedback
			if (bTracingFeedbackEnabled)
			{
				{
					FRDGBufferDesc InstanceHitCountBufferDesc;
					InstanceHitCountBufferDesc.Usage = EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource | EBufferUsageFlags::StructuredBuffer;
					InstanceHitCountBufferDesc.BytesPerElement = sizeof(uint32);
					InstanceHitCountBufferDesc.NumElements = NumTLASInstancesAligned;

					LayerView.InstanceHitCountBuffer = GraphBuilder.CreateBuffer(InstanceHitCountBufferDesc, TEXT("FRayTracingScene::InstanceHitCount"));
					LayerView.InstanceHitCountBufferUAV = GraphBuilder.CreateUAV(LayerView.InstanceHitCountBuffer, ERDGUnorderedAccessViewFlags::SkipBarrier);
					AddClearUAVPass(GraphBuilder, LayerView.InstanceHitCountBufferUAV, 0, ComputePassFlags);
				}

				{
					TConstArrayView<uint32> InstanceGeometryIndices = LayerView.InstanceStream.GetData().InstanceGeometryIndices;

					FRDGBufferDesc AccelerationStructureIndexBufferDesc;
					AccelerationStructureIndexBufferDesc.Usage = EBufferUsageFlags::ShaderResource | EBufferUsageFlags::StructuredBuffer;
					AccelerationStructureIndexBufferDesc.BytesPerElement = sizeof(uint32);
					AccelerationStructureIndexBufferDesc.NumElements = FMath::Max(InstanceGeometryIndices.Num(), 1);

					LayerView.AccelerationStructureIndexBuffer = GraphBuilder.CreateBuffer(AccelerationStructureIndexBufferDesc, TEXT("FRayTracingScene::AccelerationStructureIndexBuffer"));

					GraphBuilder.QueueBufferUpload(LayerView.AccelerationStructureIndexBuffer, InstanceGeometryIndices.GetData(), InstanceGeometryIndices.GetTypeSize() * InstanceGeometryIndices.Num());
				}
			}

			if (bInstanceExtraDataBufferEnabled || bTracingFeedbackEnabled || bInstanceDebugDataEnabled)
			{
				FRDGBufferDesc InstanceExtraDataBufferDesc;
				InstanceExtraDataBufferDesc.Usage = EBufferUsageFlags::UnorderedAccess | EBufferUsageFlags::ShaderResource | EBufferUsageFlags::StructuredBuffer;
				InstanceExtraDataBufferDesc.BytesPerElement = sizeof(FRayTracingInstanceExtraData);
				InstanceExtraDataBufferDesc.NumElements = FMath::Max(NumTLASInstances, 1u);

				LayerView.InstanceExtraDataBuffer = GraphBuilder.CreateBuffer(InstanceExtraDataBufferDesc, TEXT("FRayTracingScene::InstanceExtraDataBuffer"));

				AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(LayerView.InstanceExtraDataBuffer), 0xFFFFFFFF, ComputePassFlags);
			}

			if (NumTLASInstances > 0)
			{
	#if STATS
				const bool bStatsEnabled = true;
	#else
				const bool bStatsEnabled = false;
	#endif

				const uint32 OutputStatsOffset = LayerIndex * MaxNumViews + ViewIndex;

				// Both streams allocate from the same counter when compacting, so their output stays contiguous and the count can drive an indirect TLAS build.
				FRayTracingInstanceStreamBuildParams BuildParams;
				BuildParams.GPUScene = GPUScene;
				BuildParams.CullingParameters = ViewParameters[ViewIndex].CullingParameters;
				BuildParams.InstancesUAV = GraphBuilder.CreateUAV(LayerView.InstanceBuffer, ERDGUnorderedAccessViewFlags::SkipBarrier);
				BuildParams.HitGroupContributionsUAV = LayerView.HitGroupContributionsBuffer ? GraphBuilder.CreateUAV(LayerView.HitGroupContributionsBuffer, ERDGUnorderedAccessViewFlags::SkipBarrier) : nullptr;
				BuildParams.InstanceExtraDataUAV = LayerView.InstanceExtraDataBuffer ? GraphBuilder.CreateUAV(LayerView.InstanceExtraDataBuffer, ERDGUnorderedAccessViewFlags::SkipBarrier) : nullptr;
				BuildParams.MaxNumInstances = NumTLASInstances;
				BuildParams.bCompactOutput = bCompactInstanceBuffer;
				BuildParams.OutputStatsUAV = (bCompactInstanceBuffer || bStatsEnabled) ? InstanceStatsBufferUAV : nullptr;
				BuildParams.OutputStatsOffset = OutputStatsOffset;
				BuildParams.ComputePassFlags = ComputePassFlags;
				BuildParams.PersistentRecordsBuffer = PersistentRecordsBuffer;

				if (NumAppendInstances > 0)
				{
					FRDGBufferRef AppendInstanceAllocator = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), 1), TEXT("FRayTracingScene::AppendInstanceAllocator"));

					BuildParams.AppendInstanceAllocatorUAV = GraphBuilder.CreateUAV(AppendInstanceAllocator);
					BuildParams.MaxAppendInstances = NumAppendInstances;

					// The append range starts where the deterministic range of every stream ends.
					BuildParams.AppendBaseOutputInstanceIndex = LayerView.InstanceStream.GetNumTLASInstances() + NumNaniteInstances;

					AddClearUAVPass(GraphBuilder, BuildParams.AppendInstanceAllocatorUAV, 0, ComputePassFlags);
				}

				if (LayerView.InstanceStream.GetNumTLASInstances() > 0)
				{
					LayerView.InstanceStream.FillUploadBuffer(GraphBuilder);
					LayerView.InstanceStream.FillAccelerationStructureAddressesBuffer(GraphBuilder);

					LayerView.InstanceStream.Build(GraphBuilder, BuildParams);
				}

				if (NumNaniteInstances > 0)
				{
					// The Nanite stream writes the output range immediately after the one owned by the stream above.
					BuildParams.BaseOutputInstanceIndex = LayerView.InstanceStream.GetNumTLASInstances();

					Nanite::GRayTracingManager.AddInstancesToScene(
						GraphBuilder,
						LayerView.NaniteInstanceStreamData,
						BuildParams,
						SceneUniformBuffer);
				}
			}
			else
			{
				// when RayTracingBuildInstanceBuffer pass is skipped need to clear buffers so RDG doesn't complain they have never been written to
				AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(LayerView.InstanceBuffer), 0, ComputePassFlags);
				
				if (GRHIGlobals.RayTracing.RequiresSeparateHitGroupContributionsBuffer)
				{
					AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(LayerView.HitGroupContributionsBuffer), 0, ComputePassFlags);
				}
			}
		}

		// Indexed by SceneInstanceIndex, so shared by every view of the layer.
		if (bTracingFeedbackEnabled)
		{
			static_assert(sizeof(typename decltype(Layer.InstanceGeometryHandles)::ElementType) == sizeof(uint32));

			FRDGBufferDesc InstanceGeometryHandleBufferDesc;
			InstanceGeometryHandleBufferDesc.Usage = EBufferUsageFlags::ShaderResource | EBufferUsageFlags::StructuredBuffer;
			InstanceGeometryHandleBufferDesc.BytesPerElement = sizeof(uint32);
			InstanceGeometryHandleBufferDesc.NumElements = FMath::Max(Layer.InstanceGeometryHandles.Num(), 1);

			Layer.InstanceGeometryHandleBuffer = GraphBuilder.CreateBuffer(InstanceGeometryHandleBufferDesc, TEXT("FRayTracingScene::InstanceGeometryHandleBuffer"));
			GraphBuilder.QueueBufferUpload(Layer.InstanceGeometryHandleBuffer, Layer.InstanceGeometryHandles.GetData(), Layer.InstanceGeometryHandles.GetTypeSize() * Layer.InstanceGeometryHandles.Num());
		}

		if (Layer.InstancesDebugData.Num() > 0)
		{
			check(Layer.InstancesDebugData.Num() == Layer.Instances.Num());

			Layer.InstanceDebugBuffer = CreateStructuredBuffer(GraphBuilder, TEXT("FRayTracingScene::InstanceDebugData"), Layer.InstancesDebugData);
		}
	}
}

BEGIN_SHADER_PARAMETER_STRUCT(FRayTracingSceneBuildPassParams, )
	RDG_BUFFER_ACCESS_ARRAY(TLASBuildBuffers)
	RDG_BUFFER_ACCESS_ARRAY(NaniteDependencies)
	RDG_BUFFER_ACCESS(DynamicGeometryScratchBuffer, ERHIAccess::UAVCompute)
	RDG_BUFFER_ACCESS(InstanceCountBuffer, ERHIAccess::IndirectArgs)
END_SHADER_PARAMETER_STRUCT()

BEGIN_SHADER_PARAMETER_STRUCT(FRayTracingSceneSerializePassParams, )
	RDG_BUFFER_ACCESS(TLASBuffer, ERHIAccess::BVHRead)
END_SHADER_PARAMETER_STRUCT()

void FRayTracingScene::Build(FRDGBuilder& GraphBuilder, ERDGPassFlags ComputePassFlags, FRDGBufferRef DynamicGeometryScratchBuffer)
{
	const uint8 NumLayers = uint8(ERayTracingSceneLayer::NUM);
	const bool bCompactInstanceBuffer = IsRayTracingSceneCompactInstancesEnabled();

	FRayTracingSceneBuildPassParams* PassParams = GraphBuilder.AllocParameters<FRayTracingSceneBuildPassParams>();
	PassParams->DynamicGeometryScratchBuffer = DynamicGeometryScratchBuffer; // TODO: Is this necessary?
	if (bCompactInstanceBuffer && GRHIGlobals.RayTracing.SupportsBuildTopLevelAccelerationStructureIndirect)
	{
		PassParams->InstanceCountBuffer = InstanceStatsBuffer;
	}

	for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
	{
		FLayer& Layer = Layers[LayerIndex];

		for (int32 ViewIndex : CurrentRendererViewIndices)
		{
			FLayerView& LayerView = Layer.Views[ViewIndex];

			PassParams->TLASBuildBuffers.Emplace(LayerView.BuildScratchBuffer, ERHIAccess::UAVCompute);
			PassParams->TLASBuildBuffers.Emplace(LayerView.InstanceBuffer, ERHIAccess::SRVCompute);
			
			if(GRHIGlobals.RayTracing.RequiresSeparateHitGroupContributionsBuffer)
			{
				PassParams->TLASBuildBuffers.Emplace(LayerView.HitGroupContributionsBuffer, ERHIAccess::SRVCompute);
			}
			
			PassParams->TLASBuildBuffers.Emplace(LayerView.RayTracingSceneBufferRDG, ERHIAccess::BVHWrite);
		}
	}

	// Add Nanite acceleration structure buffers as dependencies so RDG inserts proper
	// BVHWrite->BVHRead barriers between BLAS/CLAS builds/moves and the TLAS build.
	Nanite::GRayTracingManager.GetTLASBuildDependencies(GraphBuilder, PassParams->NaniteDependencies);

	GraphBuilder.AddPass(RDG_EVENT_NAME("RayTracingBuildScene"), PassParams, ComputePassFlags,
		[PassParams, this, bCompactInstanceBuffer](FRHICommandList& RHICmdList)
		{
			const bool bUseBatchedBuild = CVarRayTracingSceneBatchedBuild.GetValueOnRenderThread();
			const uint32 CompactInstancesMin = FMath::Max(0, CVarRayTracingSceneCompactInstancesMin.GetValueOnRenderThread());
			const uint32 CompactInstancesMargin = FMath::Max(0, CVarRayTracingSceneCompactInstancesMargin.GetValueOnRenderThread());
			const uint32 MaxNumViews = ActiveViews.GetMaxIndex();

			TArray<FRHIResource*> ReferencedResources;
			ReferencedResources.Reserve(PassParams->NaniteDependencies.Num());

			for (const FRDGBufferAccess& BufferAccess : PassParams->NaniteDependencies)
			{
				ReferencedResources.Add(BufferAccess->GetRHI());
			}

			TArray<FRayTracingSceneBuildParams> BatchedBuildParams;
			BatchedBuildParams.Reserve(NumLayers); // TODO: should also take num views into account

			for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
			{
				FLayer& Layer = Layers[LayerIndex];

				for (int32 ViewIndex : CurrentRendererViewIndices)
				{
					FLayerView& LayerView = Layer.Views[ViewIndex];

					FRayTracingSceneBuildParams BuildParams;
					BuildParams.Scene = LayerView.RayTracingSceneRHI;
					BuildParams.ScratchBuffer = LayerView.BuildScratchBuffer->GetRHI();
					BuildParams.ScratchBufferOffset = 0;
					BuildParams.InstanceBuffer = LayerView.InstanceBuffer->GetRHI();
					BuildParams.InstanceBufferOffset = 0;
					BuildParams.NumInstances = LayerView.MaxNumInstances;
					
					if(GRHIGlobals.RayTracing.RequiresSeparateHitGroupContributionsBuffer)
					{
						check(LayerView.HitGroupContributionsBuffer);
						BuildParams.HitGroupContributionsBuffer = LayerView.HitGroupContributionsBuffer->GetRHI();
						BuildParams.HitGroupContributionsBufferOffset = 0;
					}

					if (bCompactInstanceBuffer)
					{
						if (GRHIGlobals.RayTracing.SupportsBuildTopLevelAccelerationStructureIndirect)
						{
							check(InstanceStatsBuffer);
							BuildParams.InstanceCountBuffer = InstanceStatsBuffer->GetRHI();
							BuildParams.InstanceCountBufferOffset = (LayerIndex * MaxNumViews + ViewIndex) * sizeof(FInstanceBufferStats);
						}
						else
						{
							// Without indirect build support the instance count must come from the CPU, and the only number available is a readback that is several frames old.
							// Pad it and clamp to the allocated size - instances beyond this count are dropped from the TLAS for a frame, which is why the instance buffer is still cleared above.
							BuildParams.NumInstances = FMath::Max<uint32>(CompactInstancesMin, LayerView.NumActiveInstances + CompactInstancesMargin);
							BuildParams.NumInstances = FMath::Min(BuildParams.NumInstances, LayerView.MaxNumInstances);
						}
					}
					
					BuildParams.ReferencedGeometries = LayerView.InstanceStream.GetData().ReferencedGeometries;
					BuildParams.ReferencedResources = ReferencedResources;

					RHICmdList.BindAccelerationStructureMemory(LayerView.RayTracingSceneRHI, LayerView.RayTracingSceneBufferRDG->GetRHI(), 0);

					if (bUseBatchedBuild)
					{
						BatchedBuildParams.Add(BuildParams);
					}
					else
					{
						RHICmdList.BuildAccelerationStructure(BuildParams);
					}
				}
			}

			if (bUseBatchedBuild)
			{
				RHICmdList.BuildAccelerationStructures(BatchedBuildParams);
			}
		});

#if !UE_BUILD_SHIPPING
	if (GRayTracingSerializeSceneNextFrame && GRHIGlobals.RayTracing.SupportsSerializeAccelerationStructure)
	{
		for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
		{
			FLayer& Layer = Layers[LayerIndex];

			for (int32 ViewIndex : CurrentRendererViewIndices)
			{
				FLayerView& LayerView = Layer.Views[ViewIndex];

				FRayTracingSceneSerializePassParams* SerializePassParams = GraphBuilder.AllocParameters<FRayTracingSceneSerializePassParams>();
				SerializePassParams->TLASBuffer = LayerView.RayTracingSceneBufferRDG;

				GraphBuilder.AddPass(RDG_EVENT_NAME("RayTracingSerializeScene"), SerializePassParams, ERDGPassFlags::Readback,
					[SerializePassParams, &Layer, &LayerView, ViewIndex](FRHICommandListImmediate& RHICmdList)
					{
						FString Filename = FString::Printf(TEXT("%s_%d_(%s)"), *Layer.Name.ToString(), ViewIndex, *FDateTime::Now().ToString(TEXT("%Y%m%d_%H%M%S")));
						FString RootPath = FPaths::ScreenShotDir() + TEXT("BVH/"); // Save BVH dumps to ScreenShot directory
						FString OutputFilename = RootPath + Filename + TEXT(".bvh");

						RHICmdList.SerializeAccelerationStructure(LayerView.RayTracingSceneRHI, *OutputFilename);
					});
			}
		}
	}

	GRayTracingSerializeSceneNextFrame = false;
#endif // !UE_BUILD_SHIPPING
}

struct FRayTracingUpdateGeometryHitCountCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FRayTracingUpdateGeometryHitCountCS);
	SHADER_USE_PARAMETER_STRUCT(FRayTracingUpdateGeometryHitCountCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer, InstanceGeometryHandleBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer, InstanceHitCountBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer, AccelerationStructureIndexBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer, InstanceExtraDataBuffer)

		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer, RWGeometryHitCountBuffer)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer, RWGeometryHandleBuffer)

		SHADER_PARAMETER(uint32, NumInstances)
		SHADER_PARAMETER(uint32, NumGeometrySlots)
		SHADER_PARAMETER(uint32, TailOffset)
	END_SHADER_PARAMETER_STRUCT()

	static constexpr uint32 ThreadGroupSize = 64;

	static inline void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);

		OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE"), ThreadGroupSize);

		// Force DXC to avoid shader reflection issues.
		OutEnvironment.CompilerFlags.Add(CFLAG_ForceDXC);
	}

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsRayTracingEnabledForProject(Parameters.Platform);
	}
};

IMPLEMENT_GLOBAL_SHADER(FRayTracingUpdateGeometryHitCountCS, "/Engine/Private/RayTracing/RayTracingFeedback.usf", "RayTracingUpdateGeometryHitCountCS", SF_Compute);

struct FRayTracingProcessFeedbackCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FRayTracingProcessFeedbackCS);
	SHADER_USE_PARAMETER_STRUCT(FRayTracingProcessFeedbackCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer, GeometryHitCountBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer, GeometryHandleBuffer)

		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer, RWVisibleGeometryHandleBuffer)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer, RWVisibleGeometryHandleAllocator)

		SHADER_PARAMETER(uint32, NumGeometries)
	END_SHADER_PARAMETER_STRUCT()

	static constexpr uint32 ThreadGroupSize = 64;

	static inline void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);

		OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE"), ThreadGroupSize);

		// Force DXC to avoid shader reflection issues.
		OutEnvironment.CompilerFlags.Add(CFLAG_ForceDXC);
	}

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsRayTracingEnabledForProject(Parameters.Platform);
	}
};

IMPLEMENT_GLOBAL_SHADER(FRayTracingProcessFeedbackCS, "/Engine/Private/RayTracing/RayTracingFeedback.usf", "RayTracingProcessFeedbackCS", SF_Compute);

BEGIN_SHADER_PARAMETER_STRUCT(FFeedbackReadbackPassParameters, )
	RDG_BUFFER_ACCESS(HandleBuffer, ERHIAccess::CopySrc)
	RDG_BUFFER_ACCESS(CountBuffer, ERHIAccess::CopySrc)	
END_SHADER_PARAMETER_STRUCT()

void FRayTracingScene::FinishTracingFeedback(FRDGBuilder& GraphBuilder, ERDGPassFlags ComputePassFlags)
{
	if (!bTracingFeedbackEnabled)
	{
		return;
	}

	RDG_EVENT_SCOPE(GraphBuilder, "RayTracingScene::FinishTracingFeedback");

	const FLayer& Layer = Layers[0];

	if (Layer.InstanceGeometryHandleBuffer == nullptr)
	{
		return;
	}

	struct FFeedbackView
	{
		const FLayerView* LayerView;
		uint32 TailOffset;
	};

	// Cached instances are locked while the scene is rendered, so the geometry table still has the slot count every stream was built with.
	const uint32 NumGeometrySlots = GeometryTable.GetNumSlots();

	// The slot range is shared by all views, so views that hit the same geometry write the same entry and the hits are deduplicated before the readback.
	// The geometries without a slot differ per view and get a range each, after the slots.
	uint32 NumGeometries = NumGeometrySlots;
	TArray<FFeedbackView, TInlineAllocator<4>> FeedbackViews;

	for (int32 ViewIndex : CurrentRendererViewIndices)
	{
		const FLayerView& LayerView = Layer.Views[ViewIndex];
		const FRayTracingInstanceStreamData& StreamData = LayerView.InstanceStream.GetData();

		if (StreamData.GetAccelerationStructureAddressGeometries().IsEmpty()
			|| LayerView.MaxNumInstances == 0
			|| LayerView.InstanceHitCountBuffer == nullptr
			|| LayerView.AccelerationStructureIndexBuffer == nullptr
			|| LayerView.InstanceExtraDataBuffer == nullptr)
		{
			continue;
		}

		const uint32 NumViewGeometries = (uint32)StreamData.GetAccelerationStructureAddressGeometries().Num();

		checkf(NumViewGeometries >= NumGeometrySlots,
			TEXT("Ray tracing view stream has %u geometries but the geometry table has %u slots; the stream is expected to be built with the scene's geometry table."), NumViewGeometries, NumGeometrySlots);

		FeedbackViews.Add({ &LayerView, NumGeometries - NumGeometrySlots });
		NumGeometries += NumViewGeometries - NumGeometrySlots;
	}

	if (FeedbackViews.IsEmpty())
	{
		return;
	}

	FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(GMaxRHIShaderPlatform);

	// One handle per geometry, scattered by RayTracingUpdateGeometryHitCountCS, then compacted into VisibleGeometryHandleBuffer by RayTracingProcessFeedbackCS.
	FRDGBufferRef GeometryHandleBuffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), NumGeometries), TEXT("FRayTracingScene::GeometryHandleBuffer"));

	FRDGBufferRef GeometryHitCountBuffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), NumGeometries), TEXT("FRayTracingScene::GeometryHitCountBuffer"));
	AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(GeometryHitCountBuffer), 0, ComputePassFlags);

	// Update geometry hit count
	{
		FRDGBufferUAVRef GeometryHitCountUAV = GraphBuilder.CreateUAV(GeometryHitCountBuffer, ERDGUnorderedAccessViewFlags::SkipBarrier);
		FRDGBufferUAVRef GeometryHandleUAV = GraphBuilder.CreateUAV(GeometryHandleBuffer, ERDGUnorderedAccessViewFlags::SkipBarrier);
		FRDGBufferSRVRef InstanceGeometryHandleSRV = GraphBuilder.CreateSRV(Layer.InstanceGeometryHandleBuffer);

		auto ComputeShader = ShaderMap->GetShader<FRayTracingUpdateGeometryHitCountCS>();

		for (const FFeedbackView& FeedbackView : FeedbackViews)
		{
			const FLayerView& LayerView = *FeedbackView.LayerView;
			const uint32 NumInstances = LayerView.MaxNumInstances;

			FRayTracingUpdateGeometryHitCountCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FRayTracingUpdateGeometryHitCountCS::FParameters>();

			PassParameters->InstanceGeometryHandleBuffer = InstanceGeometryHandleSRV;
			PassParameters->AccelerationStructureIndexBuffer = GraphBuilder.CreateSRV(LayerView.AccelerationStructureIndexBuffer);
			PassParameters->InstanceHitCountBuffer = GraphBuilder.CreateSRV(LayerView.InstanceHitCountBuffer);
			PassParameters->RWGeometryHitCountBuffer = GeometryHitCountUAV;
			PassParameters->RWGeometryHandleBuffer = GeometryHandleUAV;
			PassParameters->InstanceExtraDataBuffer = GraphBuilder.CreateSRV(LayerView.InstanceExtraDataBuffer);
			PassParameters->NumInstances = NumInstances;
			PassParameters->NumGeometrySlots = NumGeometrySlots;
			PassParameters->TailOffset = FeedbackView.TailOffset;

			const FIntVector GroupSize = FComputeShaderUtils::GetGroupCountWrapped(NumInstances, FRayTracingUpdateGeometryHitCountCS::ThreadGroupSize);

			FComputeShaderUtils::AddPass(
				GraphBuilder,
				RDG_EVENT_NAME("FRayTracingScene::RayTracingUpdateGeometryHitCount"),
				ComputePassFlags,
				ComputeShader,
				PassParameters,
				GroupSize);
		}
	}

	// Compact into geometry handle buffer

	FRDGBufferRef VisibleGeometryHandleBuffer;
	FRDGBufferRef VisibleGeometryHandleAllocatorBuffer;
	{
		FRDGBufferDesc VisibleGeometryHandleBufferDesc = FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), NumGeometries);
		VisibleGeometryHandleBufferDesc.Usage |= EBufferUsageFlags::SourceCopy;

		VisibleGeometryHandleBuffer = GraphBuilder.CreateBuffer(VisibleGeometryHandleBufferDesc, TEXT("FRayTracingScene::VisibleGeometryHandleBuffer"));

		FRDGBufferDesc VisibleGeometryHandleAllocatorBufferDesc = FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), 1);
		VisibleGeometryHandleAllocatorBufferDesc.Usage |= EBufferUsageFlags::SourceCopy;

		VisibleGeometryHandleAllocatorBuffer = GraphBuilder.CreateBuffer(VisibleGeometryHandleAllocatorBufferDesc, TEXT("FRayTracingScene::VisibleGeometryHandleAllocator"));
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(VisibleGeometryHandleAllocatorBuffer), 0, ComputePassFlags);
	}

	{
		FRayTracingProcessFeedbackCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FRayTracingProcessFeedbackCS::FParameters>();
		PassParameters->GeometryHitCountBuffer = GraphBuilder.CreateSRV(GeometryHitCountBuffer);
		PassParameters->GeometryHandleBuffer = GraphBuilder.CreateSRV(GeometryHandleBuffer);
		PassParameters->RWVisibleGeometryHandleBuffer = GraphBuilder.CreateUAV(VisibleGeometryHandleBuffer);
		PassParameters->RWVisibleGeometryHandleAllocator = GraphBuilder.CreateUAV(VisibleGeometryHandleAllocatorBuffer);
		PassParameters->NumGeometries = NumGeometries;

		const FIntVector GroupSize = FComputeShaderUtils::GetGroupCountWrapped(NumGeometries, FRayTracingProcessFeedbackCS::ThreadGroupSize);

		auto ComputeShader = ShaderMap->GetShader<FRayTracingProcessFeedbackCS>();

		FComputeShaderUtils::AddPass(
			GraphBuilder,
			RDG_EVENT_NAME("FRayTracingScene::FinishTracingFeedback"),			
			ComputePassFlags,
			ComputeShader,
			PassParameters,
			GroupSize);
	}	

	// Readback
	//  if necessary create readback buffers
	if (FeedbackReadback.IsEmpty())
	{
		FeedbackReadback.SetNum(MaxReadbackBuffers);

		for (uint32 Index = 0; Index < MaxReadbackBuffers; ++Index)
		{
			FeedbackReadback[Index].GeometryHandleReadbackBuffer = new FRHIGPUBufferReadback(TEXT("FRayTracingScene::FeedbackReadbackBuffer::GeometryHandles"));
			FeedbackReadback[Index].GeometryCountReadbackBuffer = new FRHIGPUBufferReadback(TEXT("FRayTracingScene::FeedbackReadbackBuffer::GeometryCount"));			
		}
	}

	if (FeedbackReadbackNumPending < MaxReadbackBuffers)
	{
		// copy feedback to readback buffer

		FFeedbackReadbackPassParameters* PassParameters = GraphBuilder.AllocParameters<FFeedbackReadbackPassParameters>();
		PassParameters->HandleBuffer = VisibleGeometryHandleBuffer;
		PassParameters->CountBuffer = VisibleGeometryHandleAllocatorBuffer;

		GraphBuilder.AddPass(RDG_EVENT_NAME("FRayTracingScene::FeedbackReadback"), PassParameters, ERDGPassFlags::Readback,
			[HandleReadbackBuffer = FeedbackReadback[FeedbackReadbackWriteIndex].GeometryHandleReadbackBuffer,
			CountReadbackBuffer = FeedbackReadback[FeedbackReadbackWriteIndex].GeometryCountReadbackBuffer,
			PassParameters]
			(FRDGAsyncTask, FRHICommandList& RHICmdList)
			{
				HandleReadbackBuffer->EnqueueCopy(RHICmdList, PassParameters->HandleBuffer->GetRHI(), 0u);
				CountReadbackBuffer->EnqueueCopy(RHICmdList, PassParameters->CountBuffer->GetRHI(), 0u);
			});

		FeedbackReadbackWriteIndex = (FeedbackReadbackWriteIndex + 1u) % MaxReadbackBuffers;
		FeedbackReadbackNumPending = FMath::Min(FeedbackReadbackNumPending + 1u, MaxReadbackBuffers);
	}
}

void FRayTracingScene::ProcessFeedbackReadbacks()
{
	// Readbacks are still consumed while frozen, so the ring keeps moving. Without results there's nothing to freeze yet.
	const bool bFrozen = bHasVisibleGeometries && IsTracingFeedbackFrozen();
	bool bReceivedResults = false;

	while (FeedbackReadbackNumPending > 0)
	{
		uint32 ReadbackIndex = (FeedbackReadbackWriteIndex + MaxReadbackBuffers - FeedbackReadbackNumPending) % MaxReadbackBuffers;
		FRHIGPUBufferReadback* GeometryHandleReadbackBuffer = FeedbackReadback[ReadbackIndex].GeometryHandleReadbackBuffer;
		FRHIGPUBufferReadback* GeometryCountReadbackBuffer = FeedbackReadback[ReadbackIndex].GeometryCountReadbackBuffer;

		if (GeometryHandleReadbackBuffer->IsReady() && GeometryCountReadbackBuffer->IsReady())
		{
			FeedbackReadbackNumPending--;

			// A frozen set still drains the ready readbacks, so the ring keeps cycling, but adds nothing from them.
			if (!bFrozen)
			{
				// Several readbacks can complete at once; their union replaces the previous results.
				if (!bReceivedResults)
				{
					VisibleGeometries.Reset();
					VisibleGeometriesFrame = GFrameCounterRenderThread;
					bHasVisibleGeometries = true;
					bReceivedResults = true;
				}

				const uint32* GeometryCountPtr = (const uint32*)GeometryCountReadbackBuffer->Lock(sizeof(uint32));
				const uint32 GeometryCount = GeometryCountPtr[0];
				GeometryCountReadbackBuffer->Unlock();

				const uint32* GeometryHandlesPtr = (const uint32*)GeometryHandleReadbackBuffer->Lock(sizeof(uint32) * GeometryCount);

				for (uint32 Index = 0; Index < GeometryCount; Index++)
				{
					const RayTracing::FGeometryHandle GeometryHandle = RayTracing::FGeometryHandle(GeometryHandlesPtr[Index]);
					if (ensure(!GeometryHandle.IsNull()))
					{
						VisibleGeometries.Add(GeometryHandle);
					}
				}

				GeometryHandleReadbackBuffer->Unlock();
			}

			GeometryHandleReadbackBuffer->ResetReady();
			GeometryCountReadbackBuffer->ResetReady();
		}
		else
		{
			break;
		}
	}
}

void FRayTracingScene::ResetVisibleGeometries()
{
	if (!IsTracingFeedbackFrozen())
	{
		VisibleGeometries.Empty();
		bHasVisibleGeometries = false;
	}
}

bool FRayTracingScene::IsTracingFeedbackFrozen()
{
	return CVarRayTracingSceneTracingFeedbackFreeze.GetValueOnAnyThread();
}

void FRayTracingScene::CaptureTracingFeedbackStatus()
{
	TracingFeedbackStatus = {};
	TracingFeedbackStatus.bEnabled = bTracingFeedbackEnabled;
	TracingFeedbackStatus.bFrozen = IsTracingFeedbackFrozen();

	if (bTracingFeedbackEnabled && bHasVisibleGeometries)
	{
		TracingFeedbackStatus.bHasResults = true;
		TracingFeedbackStatus.NumVisibleGeometries = VisibleGeometries.Num();
		TracingFeedbackStatus.Age = GFrameCounterRenderThread - VisibleGeometriesFrame;
	}
}

void FRayTracingScene::ProcessStatsReadbacks()
{
	const uint8 NumLayers = uint8(ERayTracingSceneLayer::NUM);

	while (StatsReadbackNumPending > 0)
	{
		uint32 Index = (StatsReadbackWriteIndex + MaxReadbackBuffers - StatsReadbackNumPending) % MaxReadbackBuffers;
		FStatsReadbackData& ReadbackData = StatsReadback[Index];
		if (ReadbackData.ReadbackBuffer->IsReady())
		{
			StatsReadbackNumPending--;

			auto ReadbackBufferPtr = (const FInstanceBufferStats*)ReadbackData.ReadbackBuffer->Lock(sizeof(FInstanceBufferStats) * NumLayers * ReadbackData.MaxNumViews);

			for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
			{
				FLayer& Layer = Layers[LayerIndex];

				for (const FStatsReadbackView& RecordedView : ReadbackData.RecordedViews)
				{
					const int32* CurrentViewIndex = ViewIndexMap.Find(RecordedView.ViewKey);
					if (CurrentViewIndex == nullptr)
					{
						// View was removed since this readback was enqueued.
						continue;
					}

					FLayerView& LayerView = Layer.Views[*CurrentViewIndex];

					// Offset must use the slot recorded at enqueue time (RecordedView.ViewIndex) 
					// since view slots are recycled and this view may sit somewhere else now.
					const uint32 StatsOffset = LayerIndex * ReadbackData.MaxNumViews + uint32(RecordedView.ViewIndex);
					
					LayerView.NumActiveInstances = ReadbackBufferPtr[StatsOffset];
				}
			}

			ReadbackData.ReadbackBuffer->Unlock();
		}
		else
		{
			break;
		}
	}
}

void FRayTracingScene::FinishStats(FRDGBuilder& GraphBuilder, ERDGPassFlags ComputePassFlags)
{
	//  if necessary create readback buffers
	if (StatsReadback.IsEmpty())
	{
		StatsReadback.SetNum(MaxReadbackBuffers);

		for (uint32 Index = 0; Index < MaxReadbackBuffers; ++Index)
		{
			StatsReadback[Index].ReadbackBuffer = new FRHIGPUBufferReadback(TEXT("FRayTracingScene::StatsReadbackBuffer"));
		}
	}

	// Ready readbacks are applied by ProcessStatsReadbacks() in Update(), before TLAS compaction and SubmitStats() read them.

	// copy stats to readback buffer
	if (InstanceStatsBuffer != nullptr && StatsReadbackNumPending < MaxReadbackBuffers)
	{
		FStatsReadbackData& ReadbackData = StatsReadback[StatsReadbackWriteIndex];

		AddReadbackBufferPass(GraphBuilder, RDG_EVENT_NAME("FRayTracingScene::StatsReadback"), InstanceStatsBuffer,
			[&ReadbackData, InstanceStatsBuffer = InstanceStatsBuffer](FRDGAsyncTask, FRHICommandList& RHICmdList)
			{
				ReadbackData.ReadbackBuffer->EnqueueCopy(RHICmdList, InstanceStatsBuffer->GetRHI(), 0u);
			});

		ReadbackData.MaxNumViews = ActiveViews.GetMaxIndex();
		ReadbackData.RecordedViews.Reset(ActiveViews.GetMaxIndex());

		for (int32 ViewIndex : CurrentRendererViewIndices)
		{
			const uint32 ViewKey = ViewParameters[ViewIndex].ViewKey;

			// Transient views are destroyed in Reset() before this readback can ever complete,
			// so their stats can never be applied to a live FLayerView.
			if (ViewKey == 0)
			{
				continue;
			}

			ReadbackData.RecordedViews.Add({ ViewKey, ViewIndex });
		}

		StatsReadbackWriteIndex = (StatsReadbackWriteIndex + 1u) % MaxReadbackBuffers;
		StatsReadbackNumPending = FMath::Min(StatsReadbackNumPending + 1u, MaxReadbackBuffers);
	}
}

void FRayTracingScene::PostRender(FRDGBuilder& GraphBuilder, ERDGPassFlags ComputePassFlags)
{
	FinishTracingFeedback(GraphBuilder, ComputePassFlags);
	FinishStats(GraphBuilder, ComputePassFlags);
}

bool FRayTracingScene::IsCreated() const
{
	return bCreatedThisRender;
}

FRHIRayTracingScene* FRayTracingScene::GetRHIRayTracingScene(ERayTracingSceneLayer InLayer, FViewHandle InViewHandle) const
{
	return Layers[uint8(InLayer)].Views[InViewHandle].RayTracingSceneRHI.GetReference();
}

FRHIRayTracingScene* FRayTracingScene::GetRHIRayTracingSceneChecked(ERayTracingSceneLayer InLayer, FViewHandle InViewHandle) const
{
	FRHIRayTracingScene* Result = GetRHIRayTracingScene(InLayer, InViewHandle);
	checkf(Result, TEXT("Ray tracing scene was not created. Perhaps Update() was not called."));
	return Result;
}

FShaderResourceViewRHIRef FRayTracingScene::CreateLayerViewRHI(FRHICommandListBase& RHICmdList, ERayTracingSceneLayer InLayer, FViewHandle InViewHandle) const
{
	const FLayerView& LayerView = Layers[uint8(InLayer)].Views[InViewHandle];
	checkf(LayerView.RayTracingScenePooledBuffer, TEXT("Ray tracing scene was not created. Perhaps Update() was not called."));
	return RHICmdList.CreateShaderResourceView(FShaderResourceViewInitializer(LayerView.RayTracingScenePooledBuffer->GetRHI(), LayerView.RayTracingSceneRHI, 0));
}

FRDGBufferSRVRef FRayTracingScene::GetLayerView(ERayTracingSceneLayer InLayer, FViewHandle InViewHandle) const
{
	// Only the renderer that added a view builds its TLAS, so another renderer's view must not be used here.
	checkf(CurrentRendererViewIndices.Contains(int32(InViewHandle.Index)), TEXT("View %u was not added by the scene renderer currently using the ray tracing scene."), InViewHandle.Index);

	const FLayerView& LayerView = Layers[uint8(InLayer)].Views[InViewHandle];
	checkf(LayerView.RayTracingSceneBufferSRV, TEXT("Ray tracing scene SRV was not created. Perhaps Update() was not called."));
	return LayerView.RayTracingSceneBufferSRV;
}

FRDGBufferUAVRef FRayTracingScene::GetInstanceHitCountBufferUAV(ERayTracingSceneLayer InLayer, FViewHandle InViewHandle) const
{
	return bTracingFeedbackEnabled ? Layers[uint8(InLayer)].Views[InViewHandle].InstanceHitCountBufferUAV : nullptr;
}

uint32 FRayTracingScene::GetNumTLASInstances(ERayTracingSceneLayer InLayer, FViewHandle InViewHandle) const
{
	const FLayerView& LayerView = Layers[uint8(InLayer)].Views[InViewHandle];
	checkf(bInitializationDataBuilt, TEXT("Must call BuildInitializationData() or Update() before using GetNumTLASInstances()."));
	return LayerView.InstanceStream.GetNumTLASInstances() + GetNumNaniteInstances(LayerView);
}

FRayTracingScene::FInstanceHandle FRayTracingScene::AddCachedInstance(FRayTracingGeometryInstance Instance, ERayTracingSceneLayer InLayer, const FPrimitiveSceneProxy* Proxy, bool bDynamic, RayTracing::FGeometryHandle InGeometryHandle)
{
	UE_MT_SCOPED_WRITE_ACCESS(InstancesAccessDetector);

	ensure(!bCachedInstancesLocked);

	FLayer& Layer = Layers[uint8(InLayer)];

	// Read before the moves below, which leave Instance in a moved-from state.
	FRHIRayTracingGeometry* GeometryRHI = Instance.GeometryRHI;
	const bool bNaniteRayTracing = EnumHasAnyFlags(Instance.Flags, ERayTracingInstanceFlags::NaniteRayTracing);
	const bool bMultiTransform = Instance.NumTransforms != 1;

	// Every cached instance is written from a persistent record, so it must be a range of GPUScene instances with default user data incremented per transform.
	// A primitive without instances has no GPUScene range, but no TLAS instance either.
	check(Instance.UserData.IsEmpty() && Instance.InstanceSceneDataOffsets.IsEmpty() && (Instance.bIncrementUserDataPerInstance || Instance.NumTransforms <= 1));
	check(Instance.BaseInstanceSceneDataOffset != -1 || Instance.NumTransforms == 0);

	uint32 InstanceIndex = UINT32_MAX;

	// Nanite ray tracing instances resolve their geometry on the GPU, so they don't hold a slot.
	const uint32 GeometrySlot = bNaniteRayTracing ? FRayTracingGeometryTable::InvalidSlot : GeometryTable.Acquire(GeometryRHI);

	if (Layer.CachedInstancesFreeList.IsEmpty())
	{
		InstanceIndex = Layer.Instances.Add(MoveTemp(Instance));
		Layer.NaniteInstanceMask.Add(bNaniteRayTracing);

		// Fails if transient instances were added first, which would also misplace this instance.
		check(InstanceIndex == uint32(Layer.CachedGeometrySlots.Num()));
		Layer.CachedGeometrySlots.Add(GeometrySlot);

		Layer.MultiTransformMask.Add(bMultiTransform);
		Layer.DirtyRecords.Add(true);
	}
	else
	{
		InstanceIndex = Layer.CachedInstancesFreeList.Pop(EAllowShrinking::No);
		Layer.Instances[InstanceIndex] = MoveTemp(Instance);

		// The slot is being reused, so the previous occupant's flag is overwritten rather than accumulated.
		check(Layer.NaniteInstanceMask.IsValidIndex(InstanceIndex));
		Layer.NaniteInstanceMask[InstanceIndex] = bNaniteRayTracing;

		check(Layer.CachedGeometrySlots[InstanceIndex] == FRayTracingGeometryTable::InvalidSlot);
		Layer.CachedGeometrySlots[InstanceIndex] = GeometrySlot;

		Layer.MultiTransformMask[InstanceIndex] = bMultiTransform;
		Layer.DirtyRecords[InstanceIndex] = true;
	}

	check(Layer.Instances.Num() == Layer.NaniteInstanceMask.Num());

	++Layer.NumCachedInstances;

	if (bTracingFeedbackEnabled)
	{
		RayTracing::FGeometryHandle& InstanceGeometryHandle = Layer.InstanceGeometryHandles.IsValidIndex(InstanceIndex) ? Layer.InstanceGeometryHandles[InstanceIndex] : Layer.InstanceGeometryHandles.AddDefaulted_GetRef();
		InstanceGeometryHandle = InGeometryHandle;
		check(Layer.Instances.Num() == Layer.InstanceGeometryHandles.Num());
	}

	if (bInstanceDebugDataEnabled)
	{
		FRayTracingInstanceDebugData& InstanceDebugData = Layer.InstancesDebugData.IsValidIndex(InstanceIndex) ? Layer.InstancesDebugData[InstanceIndex] : Layer.InstancesDebugData.AddDefaulted_GetRef();
		InstanceDebugData.Flags = bDynamic ? RAY_TRACING_INSTANCE_DEBUG_FLAG_DYNAMIC : 0;
		InstanceDebugData.GeometryAddress = uint64(GeometryRHI);
		InstanceDebugData.ProxyHash = Proxy ? Proxy->GetTypeHash() : 0;
		InstanceDebugData.RayTracingGroupId = Proxy ? uint32(Proxy->GetRayTracingGroupId()) : UINT32_MAX;

		check(Layer.Instances.Num() == Layer.InstancesDebugData.Num());
	}

	++NumCachedInstancesAdded;

	return { InLayer, InstanceIndex };
}

void FRayTracingScene::FreeCachedInstance(FInstanceHandle Handle)
{
	UE_MT_SCOPED_WRITE_ACCESS(InstancesAccessDetector);

	ensure(!bCachedInstancesLocked);

	if (!Handle.IsValid())
	{
		return;
	}

	FLayer& Layer = Layers[uint8(Handle.Layer)];

	Layer.Instances[Handle.Index] = {};
	Layer.NaniteInstanceMask[Handle.Index] = false;

	// A freed record is never visible, so it needs no upload.
	Layer.MultiTransformMask[Handle.Index] = false;
	Layer.DirtyRecords[Handle.Index] = false;

	GeometryTable.Release(Layer.CachedGeometrySlots[Handle.Index]);
	Layer.CachedGeometrySlots[Handle.Index] = FRayTracingGeometryTable::InvalidSlot;

	Layer.CachedInstancesFreeList.Push(Handle.Index);
	--Layer.NumCachedInstances;

	++NumCachedInstancesFreed;
}

void FRayTracingScene::FreeCachedInstance(uint32 PackedHandle)
{
	if (PackedHandle == UINT32_MAX)
	{
		return;
	}

	FreeCachedInstance(FInstanceHandle(PackedHandle));
}

void FRayTracingScene::UpdateCachedInstanceGeometry(FInstanceHandle Handle, FRHIRayTracingGeometry* GeometryRHI, int32 InstanceContributionToHitGroupIndex)
{
	UE_MT_SCOPED_WRITE_ACCESS(InstancesAccessDetector);

	ensure(!bCachedInstancesLocked);

	FLayer& Layer = Layers[uint8(Handle.Layer)];

	Layer.Instances[Handle.Index].GeometryRHI = GeometryRHI;
	Layer.Instances[Handle.Index].InstanceContributionToHitGroupIndex = InstanceContributionToHitGroupIndex;

	if (!Layer.NaniteInstanceMask[Handle.Index])
	{
		// Acquire before releasing, so updating to the same geometry keeps its slot.
		uint32& GeometrySlot = Layer.CachedGeometrySlots[Handle.Index];
		const uint32 PreviousGeometrySlot = GeometrySlot;
		GeometrySlot = GeometryTable.Acquire(GeometryRHI);
		GeometryTable.Release(PreviousGeometrySlot);
	}

	Layer.DirtyRecords[Handle.Index] = true;

	if (bInstanceDebugDataEnabled)
	{
		FRayTracingInstanceDebugData& InstanceDebugData = Layer.InstancesDebugData[Handle.Index];
		InstanceDebugData.GeometryAddress = uint64(GeometryRHI);
	}

	++NumCachedInstanceGeometryUpdates;
}

void FRayTracingScene::UpdateCachedInstanceGeometry(uint32 PackedHandle, FRHIRayTracingGeometry* GeometryRHI, int32 InstanceContributionToHitGroupIndex)
{
	UpdateCachedInstanceGeometry(FInstanceHandle(PackedHandle), GeometryRHI, InstanceContributionToHitGroupIndex);
}

FRHIRayTracingGeometry* FRayTracingScene::GetCachedInstanceGeometry(FInstanceHandle Handle) const
{
	UE_MT_SCOPED_READ_ACCESS(InstancesAccessDetector);

	const FLayer& Layer = Layers[uint8(Handle.Layer)];
	return Layer.Instances[Handle.Index].GeometryRHI;
}

FRHIRayTracingGeometry* FRayTracingScene::GetCachedInstanceGeometry(uint32 PackedHandle) const
{
	return GetCachedInstanceGeometry(FInstanceHandle(PackedHandle));
}

FRayTracingScene::FInstanceHandle FRayTracingScene::AddTransientInstance(FRayTracingGeometryInstance Instance, ERayTracingSceneLayer InLayer, FViewHandle InViewHandle, const FPrimitiveSceneProxy* Proxy, bool bDynamic, RayTracing::FGeometryHandle GeometryHandle, uint32 ExtraDebugFlags)
{
	UE_MT_SCOPED_WRITE_ACCESS(InstancesAccessDetector);

	ensure(bCachedInstancesLocked);

	FLayer& Layer = Layers[uint8(InLayer)];

	// Read before the move below, which leaves Instance in a moved-from state.
	FRHIRayTracingGeometry* GeometryRHI = Instance.GeometryRHI;
	const bool bNaniteRayTracing = EnumHasAnyFlags(Instance.Flags, ERayTracingInstanceFlags::NaniteRayTracing);

	checkf(!bNaniteRayTracing, TEXT("Nanite ray tracing instances are not currently supported in the transient instances code path."));

	const uint32 InstanceIndex = Layer.Instances.Add(MoveTemp(Instance));
	Layer.NaniteInstanceMask.Add(bNaniteRayTracing);

	check(Layer.Instances.Num() == Layer.NaniteInstanceMask.Num());

	if (bTracingFeedbackEnabled)
	{
		Layer.InstanceGeometryHandles.Add(GeometryHandle);
		check(Layer.Instances.Num() == Layer.InstanceGeometryHandles.Num());
	}

	if (bInstanceDebugDataEnabled)
	{
		FRayTracingInstanceDebugData& InstanceDebugData = Layer.InstancesDebugData.AddDefaulted_GetRef();
		InstanceDebugData.Flags = (bDynamic ? RAY_TRACING_INSTANCE_DEBUG_FLAG_DYNAMIC : 0) | ExtraDebugFlags;
		InstanceDebugData.GeometryAddress = uint64(GeometryRHI);
		InstanceDebugData.ProxyHash = Proxy ? Proxy->GetTypeHash() : 0;
		InstanceDebugData.RayTracingGroupId = Proxy ? uint32(Proxy->GetRayTracingGroupId()) : UINT32_MAX;

		check(Layer.Instances.Num() == Layer.InstancesDebugData.Num());
	}

	if (bDynamic)
	{
		++Layer.NumTransientDynamicInstances;
	}
	else
	{
		++Layer.NumTransientStaticInstances;
	}

	FLayerView& LayerView = Layer.Views[InViewHandle];

	MarkInstanceVisibleInStream(Layer, LayerView, InstanceIndex);

	return { InLayer, InstanceIndex };
}

void FRayTracingScene::MarkInstanceVisible(FInstanceHandle Handle, FViewHandle InViewHandle)
{
	UE_MT_SCOPED_READ_ACCESS(InstancesAccessDetector);

	FLayer& Layer = Layers[uint8(Handle.Layer)];

	FLayerView& LayerView = Layer.Views[InViewHandle];

	MarkInstanceVisibleInStream(Layer, LayerView, Handle.Index);
}

void FRayTracingScene::MarkInstanceVisibleInStream(const FLayer& Layer, FLayerView& LayerView, int32 InstanceIndex)
{
	// Nanite ray tracing instances are managed by Nanite::FRayTracingManager, so they are tracked in their own visibility set.
	const bool bNaniteRayTracing = Layer.NaniteInstanceMask[InstanceIndex];

	// We expect visible non-NaniteRT instances to have a valid ray tracing geometry
	check(bNaniteRayTracing || Layer.Instances[InstanceIndex].GeometryRHI != nullptr);

	TBitArray<>& VisibleInstances = bNaniteRayTracing ? LayerView.VisibleNaniteInstances : LayerView.VisibleInstances;

	const int32 MinNumInstances = InstanceIndex + 1;
	if (VisibleInstances.Num() < MinNumInstances)
	{
		VisibleInstances.SetNum(MinNumInstances, false);
	}

	VisibleInstances[InstanceIndex] = true;
}

uint32 FRayTracingScene::GetNumNaniteInstances(const FLayerView& LayerView)
{
	return LayerView.NaniteInstanceStreamData.NumTLASInstances;
}

void FRayTracingScene::MarkInstanceVisible(uint32 Handle, FViewHandle InViewHandle)
{
	MarkInstanceVisible(FInstanceHandle(ERayTracingSceneLayer(Handle >> 24), Handle & 0xFFFFFF), InViewHandle);
}

FRDGBufferRef FRayTracingScene::UploadPersistentInstanceRecords(FRDGBuilder& GraphBuilder, FLayer& Layer)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FRayTracingScene::UploadPersistentInstanceRecords);

	if (Layer.GetCachedInstanceSectionSize() == 0)
	{
		return nullptr;
	}

	// The dirty bits are scene-wide, so every GPU must receive the records (and keep its copy on resize), even when
	// Update() runs under a view GPU mask (r.RayTracing.MultiGpuMaskTLAS). Otherwise renderers on other GPUs read stale records.
	RDG_GPU_MASK_SCOPE(GraphBuilder, FRHIGPUMask::All());

	TStructuredBufferScatterUploader<FRayTracingPersistentInstanceRecord> Uploader;

	for (TConstSetBitIterator BitIt(Layer.DirtyRecords); BitIt; ++BitIt)
	{
		const int32 RecordIndex = BitIt.GetIndex();
		const FRayTracingGeometryInstance& Instance = Layer.Instances[RecordIndex];

		// Free entries and primitives without instances have no GPUScene range and are never read.
		if (Instance.BaseInstanceSceneDataOffset != -1)
		{
			Uploader.Add(MakeRayTracingPersistentInstanceRecord(Instance, Layer.CachedGeometrySlots[RecordIndex], PersistentRecordFlagModifiers), RecordIndex);
		}
	}

	NumPersistentRecordsUploaded += Uploader.GetNumScatters();

	Layer.DirtyRecords.SetRange(0, Layer.DirtyRecords.Num(), false);

	return Uploader.ResizeAndUploadTo(GraphBuilder, Layer.PersistentRecordBuffer, int32(Layer.GetCachedInstanceSectionSize()));
}

uint32 FRayTracingScene::FLayer::GetCachedInstanceSectionSize() const
{
	return NumCachedInstances + CachedInstancesFreeList.Num();
}

void FRayTracingScene::Reset()
{
	UE_MT_SCOPED_WRITE_ACCESS(InstancesAccessDetector);

	const uint8 NumLayers = uint8(ERayTracingSceneLayer::NUM);

	for (int32 ViewIndex : CurrentRendererViewIndices)
	{
		ViewParameters[ViewIndex].CullingParameters = nullptr;
	}

	CurrentRendererViewIndices.Reset();

	for (int32 ViewIndex : TransientViewIndices)
	{
		check(ActiveViews.IsValidIndex(ViewIndex) && ActiveViews[ViewIndex] == ViewIndex);

		// clear ViewIndex in Layers Views
		for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
		{
			FLayer& Layer = Layers[LayerIndex];
			Layer.Views[ViewIndex] = {};
		}

		ActiveViews.RemoveAt(ViewIndex);
		ViewParameters[ViewIndex] = {};
	}

	TransientViewIndices.Empty();

	const bool bNaniteRayTracingCLAS = Nanite::GetRayTracingMode() == Nanite::ERayTracingMode::CLAS;

	for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
	{
		FLayer& Layer = Layers[LayerIndex];

		const uint32 CachedInstanceSectionSize = Layer.GetCachedInstanceSectionSize();

		Layer.Instances.SetNum(CachedInstanceSectionSize);
		Layer.NaniteInstanceMask.SetNum(CachedInstanceSectionSize, false);
		check(Layer.CachedGeometrySlots.Num() == int32(CachedInstanceSectionSize));
		check(Layer.MultiTransformMask.Num() == int32(CachedInstanceSectionSize));
		check(Layer.DirtyRecords.Num() == int32(CachedInstanceSectionSize));
		Layer.NumTransientStaticInstances = 0;
		Layer.NumTransientDynamicInstances = 0;
		Layer.InstancesDebugData.SetNum(bInstanceDebugDataEnabled ? CachedInstanceSectionSize : 0);

		Layer.InstanceGeometryHandleBuffer = nullptr;
		Layer.InstanceGeometryHandles.SetNum(bTracingFeedbackEnabled ? CachedInstanceSectionSize : 0);

		Layer.InstanceDebugBuffer = nullptr;

		for (int32 ViewIndex = 0; ViewIndex < Layer.Views.Num(); ++ViewIndex)
		{
			FLayerView& LayerView = Layer.Views[ViewIndex];

			LayerView.VisibleInstances.Reset();
			LayerView.VisibleInstances.SetNum(CachedInstanceSectionSize, false);

			LayerView.VisibleNaniteInstances.Reset();
			LayerView.VisibleNaniteInstances.SetNum(bNaniteRayTracingCLAS ? CachedInstanceSectionSize : 0, false);

			LayerView.InstanceStream = {};
			LayerView.NaniteInstanceStreamData = {};

			LayerView.RayTracingSceneBufferRDG = nullptr;
			LayerView.RayTracingSceneBufferSRV = nullptr;

			LayerView.InstanceBuffer = nullptr;
			LayerView.HitGroupContributionsBuffer = nullptr;
			LayerView.BuildScratchBuffer = nullptr;
			LayerView.InstanceExtraDataBuffer = nullptr;

			LayerView.InstanceHitCountBuffer = nullptr;
			LayerView.InstanceHitCountBufferUAV = nullptr;
			LayerView.AccelerationStructureIndexBuffer = nullptr;
		}
	}

	InstanceStatsBuffer = nullptr;

	Allocator.Flush();

	LightingChannelAndMask = 0xFF;

	check(InitTask.IsCompleted());
	InitTask = {};

	bCachedInstancesLocked = false;
	bInitializationDataBuilt = false;
	bCreatedThisRender = false;
}

void FRayTracingScene::EndFrame()
{
	checkf(!bCreatedThisRender && !bCachedInstancesLocked && TransientViewIndices.IsEmpty(),
		TEXT("FRayTracingScene was not Reset() after a render."));

	// Release the resources if ray tracing wasn't used
	if (!bUsedThisFrame)
	{
		const uint8 NumLayers = uint8(ERayTracingSceneLayer::NUM);

		for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
		{
			FLayer& Layer = Layers[LayerIndex];

			for (int32 ViewIndex = 0; ViewIndex < Layer.Views.Num(); ++ViewIndex)
			{
				FLayerView& LayerView = Layer.Views[ViewIndex];
				LayerView.RayTracingSceneRHI = nullptr;
				LayerView.RayTracingScenePooledBuffer = nullptr;
			}
		}

		ReleaseFeedbackReadbackBuffers();
		ReleaseReadbackBuffers();
	}

	bUsedThisFrame = false;
}

bool FRayTracingScene::SetInstanceExtraDataBufferEnabled(bool bInEnabled)
{
	bInstanceExtraDataBufferEnabled = bInEnabled;

	return false;
}

bool FRayTracingScene::SetTracingFeedbackEnabled(bool bInEnabled)
{
	bool bChanged = (bTracingFeedbackEnabled != bInEnabled);

	bTracingFeedbackEnabled = bInEnabled;

	if (bChanged)
	{
		ResetVisibleGeometries();

		const uint8 NumLayers = uint8(ERayTracingSceneLayer::NUM);

		if (bTracingFeedbackEnabled)
		{
			for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
			{
				FLayer& Layer = Layers[LayerIndex];
				Layer.InstanceGeometryHandles.SetNum(Layer.Instances.Num());
			}
		}
		else
		{
			for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
			{
				FLayer& Layer = Layers[LayerIndex];
				Layer.InstanceGeometryHandles.Empty();
			}
		}
	}

	return bChanged;
}

bool FRayTracingScene::SetInstanceDebugDataEnabled(bool bInEnabled)
{
	bool bChanged = (bInstanceDebugDataEnabled != bInEnabled);

	bInstanceDebugDataEnabled = bInEnabled;

	if (bChanged)
	{
		const uint8 NumLayers = uint8(ERayTracingSceneLayer::NUM);

		if (bInstanceDebugDataEnabled)
		{
			for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
			{
				FLayer& Layer = Layers[LayerIndex];
				Layer.InstancesDebugData.SetNum(Layer.Instances.Num());
			}
		}
		else
		{
			for (uint32 LayerIndex = 0; LayerIndex < NumLayers; ++LayerIndex)
			{
				FLayer& Layer = Layers[LayerIndex];
				Layer.InstancesDebugData.Empty();
			}
		}
	}

	return bChanged;
}

void FRayTracingScene::ReleaseReadbackBuffers()
{
	for (auto& ReadbackData : StatsReadback)
	{
		delete ReadbackData.ReadbackBuffer;
	}

	StatsReadback.Empty();

	StatsReadbackWriteIndex = 0;
	StatsReadbackNumPending = 0;
}

void FRayTracingScene::ReleaseFeedbackReadbackBuffers()
{
	for (auto& ReadbackBuffer : FeedbackReadback)
	{
		delete ReadbackBuffer.GeometryHandleReadbackBuffer;
		delete ReadbackBuffer.GeometryCountReadbackBuffer;
	}
	FeedbackReadback.Empty();

	FeedbackReadbackWriteIndex = 0;
	FeedbackReadbackNumPending = 0;

	ResetVisibleGeometries();
}

#endif // RHI_RAYTRACING
