// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IoStoreOnDemandStreamingVisualizer.h"

#if UE_IAX_DEBUG_EVENTS_ENABLED

#include "Algo/Reverse.h"
#include "Algo/Sort.h"
#include "Analytics/EngineStreamingAnalytics.h"
#include "Async/UniqueLock.h"
#include "CanvasItem.h"
#include "Containers/BitArray.h"
#include "Components/ComponentInterfaces.h"
#include "Components/PrimitiveComponent.h"
#include "ContentStreaming.h"
#include "CoreGlobals.h"
#include "Components/SkinnedMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Debug/DebugDrawService.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/SkinnedAsset.h"
#include "Engine/StaticMesh.h"
#include "Engine/StreamableRenderAsset.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "Engine/Texture2DArray.h"
#include "Engine/TextureCube.h"
#include "Engine/TextureCubeArray.h"
#include "Engine/VolumeTexture.h"
#include "GameFramework/Actor.h"
#include "Containers/StringConv.h"
#include "HAL/CriticalSection.h"
#include "HAL/FileManager.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformProperties.h"
#include "HAL/PlatformTime.h"
#include "Materials/Material.h"
#include "Math/RotationMatrix.h"
#include "Logging/LogMacros.h"
#include "Misc/App.h"
#include "Misc/DateTime.h"
#include "Misc/EngineVersion.h"
#include "Misc/PackageName.h"
#include "Misc/Paths.h"
#include "Misc/PersistentCVarSettings.h"
#include "Misc/ScopeRWLock.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "SceneInterface.h"
#include "SceneView.h"
#include "GlobalRenderResources.h"
#include "IO/IoDispatcherPriority.h"
#include "IO/IoStoreOnDemandDebugColors.h"
#include "Serialization/BulkData.h"
#include "Streaming/StreamableRenderResourceState.h"
#include "TextureResource.h"
#include "UObject/Package.h"
#include "UObject/UObjectArray.h"
#include "UObject/UObjectHash.h"

DEFINE_LOG_CATEGORY_STATIC(LogIasStreamingVisualizer, Log, All);

CSV_DEFINE_CATEGORY(IasVisualizer, true);

namespace UE::IoStore
{

////////////////////////////////////////////////////////////////////////////////
// Console variables, read by all the parts below.

static bool GIasStreamingVisualizer = false;
static FAutoConsoleVariableRef CVar_IasStreamingVisualizer(
	TEXT("ias.StreamingVisualizer"),
	GIasStreamingVisualizer,
	TEXT("Shows IAS (on-demand) streaming activity: a HUD table of in-flight and recently finished IAS requests, and optionally ")
	TEXT("labels on the meshes using the assets involved and a minimap of them (see .Labels.Show and .MiniMap.Show). ")
	TEXT("Colors: red queued for IAS, yellow downloading, green downloaded, blue served from the IAS cache, light gray canceled.")
);

static bool GIasStreamingVisualizerShowCacheHits = true;
static FAutoConsoleVariableRef CVar_IasStreamingVisualizerShowCacheHits(
	TEXT("ias.StreamingVisualizer.ShowCacheHits"),
	GIasStreamingVisualizerShowCacheHits,
	TEXT("1 = requests served from the local IAS cache show blue on the labels and minimap. 0 = only HTTP downloads show there ")
	TEXT("(cache hits are still listed on the HUD).")
);

static bool GIasStreamingVisualizerHudShow = true;
static FAutoConsoleVariableRef CVar_IasStreamingVisualizerHudShow(
	TEXT("ias.StreamingVisualizer.Hud.Show"),
	GIasStreamingVisualizerHudShow,
	TEXT("Shows the HUD table of in-flight and recently finished IAS requests.")
);

static bool GIasStreamingVisualizerHudShowMips = true;
static FAutoConsoleVariableRef CVar_IasStreamingVisualizerHudShowMips(
	TEXT("ias.StreamingVisualizer.Hud.ShowMips"),
	GIasStreamingVisualizerHudShowMips,
	TEXT("1 = under each in-flight HUD row covering several mips, list each mip on its own row with its size and state (queued, ")
	TEXT("downloading, or arrived and waiting for the rest of its stream-in). 0 = one row per asset.")
);

static bool GIasStreamingVisualizerHudShowStreamingQuality = true;
static FAutoConsoleVariableRef CVar_IasStreamingVisualizerHudShowStreamingQuality(
	TEXT("ias.StreamingVisualizer.Hud.ShowStreamingQuality"),
	GIasStreamingVisualizerHudShowStreamingQuality,
	TEXT("While Analytics.Streaming.Enabled is 1, shows a line on the HUD with the percentage of the streamed textures, static ")
	TEXT("meshes and skeletal meshes that are below the detail level (mip or LOD) the streamer wants: the streaming analytics' ")
	TEXT("wanting ratio, also in the TextureStreaming CSV stats as TextureWantingPct, StaticMeshWantingPct and SkeletalMeshWantingPct. ")
	TEXT("The analytics count time in bad while one is above Analytics.Streaming.BadThreshold; Analytics.Streaming.Debug 1 shows ")
	TEXT("that time.")
);

static bool GIasStreamingVisualizerLabelsShow = true;
static FAutoConsoleVariableRef CVar_IasStreamingVisualizerLabelsShow(
	TEXT("ias.StreamingVisualizer.Labels.Show"),
	GIasStreamingVisualizerLabelsShow,
	TEXT("Labels each streaming asset on a dark background, colored by IAS state, with a line to each of its meshes on screen. ")
	TEXT("Labels stay on screen: those for meshes off screen or behind the view are docked at the screen edge, towards the ")
	TEXT("meshes. Meshes behind the view are only known while the minimap is shown.")
);

static bool GIasStreamingVisualizerMiniMapShow = true;
static FAutoConsoleVariableRef CVar_IasStreamingVisualizerMiniMapShow(
	TEXT("ias.StreamingVisualizer.MiniMap.Show"),
	GIasStreamingVisualizerMiniMapShow,
	TEXT("Draws a top-down map of the footprints of the meshes around each view, colored by IAS state and rotated so the view ")
	TEXT("faces up, including meshes behind the camera. Assets being downloaded are numbered by download lane: the number on the ")
	TEXT("map matches the [n] in the HUD table and on the asset's label.")
);

static FString GIasStreamingVisualizerFilter;
static FAutoConsoleVariableRef CVar_IasStreamingVisualizerFilter(
	TEXT("ias.StreamingVisualizer.Filter"),
	GIasStreamingVisualizerFilter,
	TEXT("Parts of names to show, separated by +, ignoring case, e.g. Altar+BigBush. Empty shows everything. When set, the ")
	TEXT("labels and minimap only show meshes whose actor name or class path, or the path of one of whose textures or meshes, ")
	TEXT("contains one of them, and the HUD table only lists the textures and meshes of those meshes and assets whose path ")
	TEXT("contains one.")
);

static bool GIasStreamingVisualizerDump = false;
static FAutoConsoleVariableRef CVar_IasStreamingVisualizerDump(
	TEXT("ias.StreamingVisualizer.Dump"),
	GIasStreamingVisualizerDump,
	TEXT("Writes what the streaming visualizer tracks to IasStreamingDump-<date>.jsonl in the log folder, one JSON record per ")
	TEXT("line: IAS requests with their assets and streaming state, the components using those assets, and the views. Works ")
	TEXT("with ias.StreamingVisualizer on or off, and only writes what ias.StreamingVisualizer.Filter lets through.")
);

static float GIasStreamingVisualizerDumpCameraSeconds = 0.25f;
static FAutoConsoleVariableRef CVar_IasStreamingVisualizerDumpCameraSeconds(
	TEXT("ias.StreamingVisualizer.Dump.CameraSeconds"),
	GIasStreamingVisualizerDumpCameraSeconds,
	TEXT("Seconds between the dump's camera records, which are only written when a view has moved, turned or zoomed since. ")
	TEXT("0 checks every frame, and a negative value writes none. The streaming assets and the components near them are ")
	TEXT("written whenever they change, whatever this is.")
);

// Saved settings are always excluded from shipping builds, even if UE_IAX_DEBUG_EVENTS_ENABLED is turned on there.
#if !UE_BUILD_SHIPPING
/**
 * The display cvars kept across sessions, which double as their config keys. ias.StreamingVisualizer itself is left
 * out, as the HUD panel does with iax.ShowDebugHud, so a visualizer left on does not reappear next session. So is
 * .Filter, so a forgotten filter does not hide everything next session.
 */
static const TCHAR* const PersistentCVarNames[] =
{
	TEXT("ias.StreamingVisualizer.ShowCacheHits"),
	TEXT("ias.StreamingVisualizer.Hud.Show"),
	TEXT("ias.StreamingVisualizer.Hud.ShowMips"),
	TEXT("ias.StreamingVisualizer.Hud.ShowStreamingQuality"),
	TEXT("ias.StreamingVisualizer.Labels.Show"),
	TEXT("ias.StreamingVisualizer.MiniMap.Show"),
};
#endif

////////////////////////////////////////////////////////////////////////////////
// Common: request events, tracked assets, attribution and labels.

/** How long an asset flashes its arrival color after its IAS data lands. The flash also lasts at least MinFlashFrames. */
static constexpr double ArrivalFlashSeconds = 0.12;

/** Frames an arrival flashes for at least, so it is seen even when ArrivalFlashSeconds is shorter than a frame. */
static constexpr uint64 MinFlashFrames = 2;

/** How long the labels and minimap show an asset in the cancel color after one of its requests is canceled. */
static constexpr double CancelFlashSeconds = 0.3;

/** A mip that arrived but is still not resident this long after its asset has no stream-in pending was discarded, e.g. by a cancel. */
static constexpr double ArrivedMipDiscardSeconds = 1.0;

/** An abandoned stream-in is reported once this long passes without another cancel or dropped mip for the asset. */
static constexpr double AbandonedStreamInSettleSeconds = 1.0;

/** How long a request for a package the index has not seen waits for the package to be indexed before it is reported. */
static constexpr double DeferredEventSeconds = 2.0;

/** Events queued between ticks beyond this are dropped and counted. */
static constexpr int32 MaxPendingEvents = 1 << 16;

static constexpr int32 MaxRecentEvents = 64;

/** Assets whose path match against ias.StreamingVisualizer.Filter is cached, beyond which the cache is emptied. */
static constexpr int32 MaxAssetFilterMatches = 16384;

namespace StreamingVisualizer
{

static FPackageId GetPackageId(const FIoChunkId& ChunkId)
{
	uint64 Value = 0;
	FMemory::Memcpy(&Value, ChunkId.GetData(), sizeof(Value));
	return FPackageId::FromValue(Value);
}

static const TCHAR* LexToString(EOnDemandDebugStreamingStatus Status)
{
	switch (Status)
	{
	case EOnDemandDebugStreamingStatus::Issued:
		return TEXT("issue");
	case EOnDemandDebugStreamingStatus::SendingHttp:
		return TEXT("send");
	case EOnDemandDebugStreamingStatus::CompletedHttp:
		return TEXT("http");
	case EOnDemandDebugStreamingStatus::CompletedCache:
		return TEXT("cache");
	case EOnDemandDebugStreamingStatus::Failed:
		return TEXT("FAIL");
	case EOnDemandDebugStreamingStatus::Canceled:
		return TEXT("cancel");
	case EOnDemandDebugStreamingStatus::PriorityChanged:
		return TEXT("priority");
	default:
		return TEXT("?");
	}
}

static const TCHAR* LexToString(UE::Analytics::Streaming::EStreamingQualitySlot Slot)
{
	using UE::Analytics::Streaming::EStreamingQualitySlot;
	static_assert(int32(EStreamingQualitySlot::Num) == 3, "Name the new EStreamingQualitySlot value here, for the HUD");
	switch (Slot)
	{
	case EStreamingQualitySlot::RenderTextureAssets:
		return TEXT("Textures");
	case EStreamingQualitySlot::RenderStaticMeshAssets:
		return TEXT("Static meshes");
	case EStreamingQualitySlot::RenderSkeletalMeshAssets:
		return TEXT("Skeletal meshes");
	default:
		return TEXT("?");
	}
}

/** The mip layout of any streamable texture type (2D, array, cube, volume), or null for meshes and other assets. */
static const FTexturePlatformData* GetTexturePlatformData(const UStreamableRenderAsset* Asset)
{
	if (const UTexture2D* Texture2D = Cast<UTexture2D>(Asset))
	{
		return Texture2D->GetPlatformData();
	}
	if (const UTexture2DArray* TextureArray = Cast<UTexture2DArray>(Asset))
	{
		return TextureArray->GetPlatformData();
	}
	if (const UTextureCube* TextureCube = Cast<UTextureCube>(Asset))
	{
		return TextureCube->GetPlatformData();
	}
	if (const UTextureCubeArray* TextureCubeArray = Cast<UTextureCubeArray>(Asset))
	{
		return TextureCubeArray->GetPlatformData();
	}
	if (const UVolumeTexture* VolumeTexture = Cast<UVolumeTexture>(Asset))
	{
		return VolumeTexture->GetPlatformData();
	}
	return nullptr;
}

/** "2048x2048", or "256x256x64" for volume textures and texture arrays (depth or slice count). */
static FString FormatMipSize(const FTexture2DMipMap& Mip)
{
	return Mip.SizeZ > 1
		? FString::Printf(TEXT("%dx%dx%d"), int32(Mip.SizeX), int32(Mip.SizeY), int32(Mip.SizeZ))
		: FString::Printf(TEXT("%dx%d"), int32(Mip.SizeX), int32(Mip.SizeY));
}

/** Label for a HUD row covering several mips of one asset: the base label plus the mips and their sizes, e.g. "T_Rock_N mips 0-3 (2048x2048 to 256x256)". */
static FString FormatGroupLabel(const FString& BaseLabel, TArrayView<const int32> Mips, const UStreamableRenderAsset* Asset)
{
	TArray<int32, TInlineAllocator<16>> SortedMips(Mips);
	SortedMips.Sort();

	FString MipText;
	if (SortedMips.Num() == 1)
	{
		MipText = FString::Printf(TEXT(" mip %d"), SortedMips[0]);
	}
	else if (SortedMips.Num() > 1)
	{
		if (SortedMips.Last() - SortedMips[0] + 1 == SortedMips.Num())
		{
			MipText = FString::Printf(TEXT(" mips %d-%d"), SortedMips[0], SortedMips.Last());
		}
		else
		{
			MipText = TEXT(" mips ");
			for (int32 MipIndex = 0; MipIndex < SortedMips.Num(); ++MipIndex)
			{
				if (MipIndex > 0)
				{
					MipText += TEXT(",");
				}
				MipText.AppendInt(SortedMips[MipIndex]);
			}
		}
	}

	const FTexturePlatformData* PlatformData = GetTexturePlatformData(Asset);
	if (SortedMips.IsEmpty() || !PlatformData || !PlatformData->Mips.IsValidIndex(SortedMips[0]) || !PlatformData->Mips.IsValidIndex(SortedMips.Last()))
	{
		return BaseLabel + MipText;
	}

	const FString LargestSize = FormatMipSize(PlatformData->Mips[SortedMips[0]]);
	if (SortedMips.Num() == 1)
	{
		return FString::Printf(TEXT("%s%s (%s)"), *BaseLabel, *MipText, *LargestSize);
	}
	return FString::Printf(TEXT("%s%s (%s to %s)"), *BaseLabel, *MipText, *LargestSize, *FormatMipSize(PlatformData->Mips[SortedMips.Last()]));
}

/** Text over the scene needs the shadow to stay readable. Text on the HUD's own background does without, since the shadow doubles the glyphs drawn. */
static void DrawCanvasText(UCanvas* Canvas, const UFont* Font, const FString& Text, FVector2D Position, const FLinearColor& Color, bool bShadow = true)
{
	if (Text.IsEmpty())
	{
		return;
	}
	FCanvasTextItem TextItem(Position, FText::FromString(Text), Font, Color);
	if (bShadow)
	{
		TextItem.EnableShadow(FLinearColor(0.0f, 0.0f, 0.0f, Color.A));
	}
	Canvas->DrawItem(TextItem);
}

} // namespace StreamingVisualizer

FIoStoreOnDemandStreamingVisualizer::FIoStoreOnDemandStreamingVisualizer()
{
	EnabledCVarChangedHandle = CVar_IasStreamingVisualizer->OnChangedDelegate().AddRaw(this, &FIoStoreOnDemandStreamingVisualizer::OnEnabledChanged);
	DumpCVarChangedHandle = CVar_IasStreamingVisualizerDump->OnChangedDelegate().AddRaw(this, &FIoStoreOnDemandStreamingVisualizer::OnEnabledChanged);

	// Always excluded from shipping builds, even if UE_IAX_DEBUG_EVENTS_ENABLED is turned on there.
#if !UE_BUILD_SHIPPING
	PersistentSettings = MakeUnique<UE::FPersistentCVarSettings>(
		TEXT("IoStoreOnDemand.StreamingVisualizer"),
		PersistentCVarNames,
		TEXT("ias.StreamingVisualizer.ResetSettings"),
		TEXT("Clear the saved IAS streaming visualizer settings and restore the built-in defaults."));
#endif

	// The cvar may already have been set from the command line or an ini before this module loaded.
	OnEnabledChanged(nullptr);
}

FIoStoreOnDemandStreamingVisualizer::~FIoStoreOnDemandStreamingVisualizer()
{
	CVar_IasStreamingVisualizer->OnChangedDelegate().Remove(EnabledCVarChangedHandle);
	CVar_IasStreamingVisualizerDump->OnChangedDelegate().Remove(DumpCVarChangedHandle);
	SetEnabled(false);
}

void FIoStoreOnDemandStreamingVisualizer::OnEnabledChanged(IConsoleVariable* Variable)
{
	// The dump is written from the same tracking as the display, so either keeps it running.
	SetEnabled(GIasStreamingVisualizer || GIasStreamingVisualizerDump);
	SetDumping(bEnabled && GIasStreamingVisualizerDump);
}

void FIoStoreOnDemandStreamingVisualizer::SetEnabled(bool bInEnabled)
{
	using namespace StreamingVisualizer;

	if (bInEnabled == bEnabled)
	{
		return;
	}
	bEnabled = bInEnabled;

	if (bEnabled)
	{
		const double Now = FPlatformTime::Seconds();
		// Listen first, so objects created during the rebuild are not missed. Indexing an object twice is harmless.
		GUObjectArray.AddUObjectCreateListener(this);
		bCreateListenerRegistered = true;
		// Requests are queued until the first tick, so listening before the build misses none issued during it.
		RequestEventHandle = AddOnDemandDebugStreamingRequestListener(
			FOnDemandDebugStreamingRequestDelegate::FDelegate::CreateRaw(this, &FIoStoreOnDemandStreamingVisualizer::OnRequestEvent));
		BuildInitialAssetIndex(Now);

		TickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FIoStoreOnDemandStreamingVisualizer::Tick));

		// The callback only fires for views with this show flag, so match the existing IAS HUD panel.
#if WITH_EDITOR
		const TCHAR* ShowFlagName = TEXT("Editor");
#else
		const TCHAR* ShowFlagName = TEXT("Game");
#endif
		DebugDrawHandle = UDebugDrawService::Register(ShowFlagName, FDebugDrawDelegate::CreateRaw(this, &FIoStoreOnDemandStreamingVisualizer::OnDraw));

		UE_LOGF(LogIasStreamingVisualizer, Display, "IAS streaming visualizer enabled.");
	}
	else
	{
		// Before the totals are cleared, as the end record gives them.
		SetDumping(false);

		RemoveOnDemandDebugStreamingRequestListener(RequestEventHandle);
		RequestEventHandle.Reset();

		if (bCreateListenerRegistered)
		{
			GUObjectArray.RemoveUObjectCreateListener(this);
			bCreateListenerRegistered = false;
		}
		{
			TUniqueLock Lock(CreatedObjectsMutex);
			CreatedObjectIndices.Empty();
		}
		LoadingObjectIndices.Empty();
		PackagesWithLoadingAssets.Empty();
		bAssetsIndexedSinceReattribution = false;

		FTSTicker::RemoveTicker(TickerHandle);
		TickerHandle.Reset();

		UDebugDrawService::Unregister(DebugDrawHandle);
		DebugDrawHandle.Reset();

		{
			// Removing the listener above waited for any broadcast under way, so no more events can arrive.
			TUniqueLock Lock(PendingEventsMutex);
			PendingEvents.Empty();
			DroppedEvents = 0;
		}
		PackagesById.Empty();
		PackageIndexKeys.Empty();
		PackageIndexSweepCursor = 0;
		PackageIndexSweepStartTime = 0.0;

		ProcessingEvents.Empty();
		DeferredEvents.Empty();
		AssetsByPackage.Empty();
		InFlightRequests.Empty();
		InFlightByHttpRange.Empty();
		TrackedAssets.Empty();
		RecentEvents.Empty();
		OverlayComponents.Empty();
		ComponentsByAsset.Empty();
		ColoredComponents.Empty();
		ActiveOverlayComponents.Empty();
		OverlaySweepKeys.Empty();
		OverlaySweepCursor = 0;
		PendingAssetGather.Empty();
		AssetNumbers.Empty();
		HttpRequestLanes.Empty();
		MiniMapViews.Empty();
		MiniMapViewsThisFrame.Empty();
		AssetFilterMatches.Empty();
		HudFilterMatches.Empty();
		NumLabelsDrawn = 0;
		PendingIasRequests = 0;
		NumHttpCompleted = 0;
		NumCacheCompleted = 0;
		NumFailed = 0;
		NumCanceled = 0;
		HttpBytes = 0;
		CacheBytes = 0;
		DroppedEventsTotal = 0;
	}
}

void FIoStoreOnDemandStreamingVisualizer::OnRequestEvent(const FOnDemandDebugStreamingRequestParams& Event)
{
	TUniqueLock Lock(PendingEventsMutex);
	if (PendingEvents.Num() < MaxPendingEvents)
	{
		PendingEvents.Add(Event);
	}
	else
	{
		// A dropped completion leaves its request shown in flight until the visualizer is toggled. The HUD shows the count.
		++DroppedEvents;
	}
}

bool FIoStoreOnDemandStreamingVisualizer::Tick(float DeltaTime)
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, Tick);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_Tick);

	const double Now = FPlatformTime::Seconds();
	UpdateFilter();
	// Before any record of this tick, so the file shows the filter each record was decided by.
	UpdateDumpFilter(Now);
	IndexCreatedObjects();
	ReattributeInFlightRequests(Now);
	PruneAssetIndex(Now);
	ProcessEvents(Now);
	ResolveDeferredEvents(Now);
	UpdateTrackedAssets(Now);
	TickVisualizer(Now);
	TickDump(Now);

	CSV_CUSTOM_STAT(IasVisualizer, OverlayComponents, OverlayComponents.Num(), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(IasVisualizer, TrackedAssets, TrackedAssets.Num(), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(IasVisualizer, DeferredEvents, DeferredEvents.Num(), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(IasVisualizer, IndexedPackages, PackagesById.Num(), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(IasVisualizer, IndexedAssetPackages, AssetsByPackage.Num(), ECsvCustomStatOp::Set);
	CSV_CUSTOM_STAT(IasVisualizer, IndexedPackageKeys, PackageIndexKeys.Num(), ECsvCustomStatOp::Set);
	return true;
}

void FIoStoreOnDemandStreamingVisualizer::TickVisualizer(double Now)
{
	UpdateAssetNumbers();
	// The views drawn last frame decide what the minimap covers. Keep the previous ones if nothing was drawn.
	if (!MiniMapViewsThisFrame.IsEmpty())
	{
		Swap(MiniMapViews, MiniMapViewsThisFrame);
		MiniMapViewsThisFrame.Reset();
	}
	// The labels and minimap draw from the same set of rendered components, which the dump records too.
	if (GIasStreamingVisualizerLabelsShow || GIasStreamingVisualizerMiniMapShow || DumpFile)
	{
		// TODO: GetAssetComponents returns nothing when FSimpleStreamableAssetManager is enabled, so no labels or minimap shapes are drawn then.
		AddTrackedAssetComponents(Now);
		GatherComponentAssets();
		UpdateOverlayComponents(Now);
	}
}

void FIoStoreOnDemandStreamingVisualizer::OnDraw(UCanvas* Canvas, APlayerController* PlayerController)
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, OnDraw);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_OnDraw);

	if (!Canvas)
	{
		return;
	}

	if (DumpFile && Canvas->SceneView && DumpViewsThisFrame.Num() < 8)
	{
		// From the view matrix, as ViewRotation is not set for game views.
		const FSceneView& View = *Canvas->SceneView;
		const FRotator Rotation = FRotationMatrix::MakeFromXZ(View.GetViewDirection(), View.GetViewUp()).Rotator();
		DumpViewsThisFrame.Add({ View.ViewMatrices.GetViewOrigin(), Rotation, View.FOV });
	}
	// With only the dump on nothing is drawn, but the views still decide which components the minimap would cover.
	if (!GIasStreamingVisualizer)
	{
		if (GIasStreamingVisualizerMiniMapShow && Canvas->SceneView && MiniMapViewsThisFrame.Num() < 8)
		{
			MiniMapViewsThisFrame.Add(Canvas->SceneView->ViewMatrices.GetViewOrigin());
		}
		return;
	}

	const double Now = FPlatformTime::Seconds();
	DrawLabels(Canvas, Now);
	DrawMiniMap(Canvas, Now);
	DrawHud(Canvas, Now);
}

void FIoStoreOnDemandStreamingVisualizer::ProcessEvents(double Now)
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, ProcessEvents);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_ProcessEvents);

	{
		TUniqueLock Lock(PendingEventsMutex);
		Swap(PendingEvents, ProcessingEvents);
		DroppedEventsTotal += DroppedEvents;
		DroppedEvents = 0;
	}

	// Events are timed when the tick processes them, so durations are rounded to the tick.
	for (FOnDemandDebugStreamingRequestParams& Event : ProcessingEvents)
	{
		const FInFlightKey Key{ Event.ChunkId, Event.Offset, Event.Size };
		FAttribution Attribution;

		if (Event.Status == EOnDemandDebugStreamingStatus::Issued)
		{
			Attribution = Attribute(Event, Now);

			FInFlightRequest& InFlight = InFlightRequests.FindOrAdd(Key);
			InFlight.Asset = FObjectKey(Attribution.Asset);
			InFlight.MipIndex = Attribution.MipIndex;
			if (InFlight.Count == 0)
			{
				InFlight.IssueTime = Now;
				InFlight.HttpRangeMin = Event.HttpRangeMin;
				InFlight.HttpRangeMax = Event.HttpRangeMax;
				InFlightByHttpRange.FindOrAdd({ Event.ChunkId, Event.HttpRangeMin, Event.HttpRangeMax }).Add(Key);
			}
			InFlight.Size = Event.Size;
			InFlight.Priority = Event.Priority;
			++InFlight.Count;

			++PendingIasRequests;
			if (Attribution.Asset)
			{
				FTrackedAsset& Tracked = TrackedAssets.FindOrAdd(FObjectKey(Attribution.Asset));
				Tracked.Asset = Attribution.Asset;
				++Tracked.PendingIasRequests;
			}
			QueueDumpRequest(Event, Attribution, Now, 0, EDumpRequestKind::Live);
			continue;
		}

		if (Event.Status == EOnDemandDebugStreamingStatus::PriorityChanged)
		{
			if (FInFlightRequest* InFlight = InFlightRequests.Find(Key))
			{
				InFlight->Priority = Event.Priority;
				QueueDumpRequest(Event, { Cast<UStreamableRenderAsset>(InFlight->Asset.ResolveObjectPtr()), InFlight->MipIndex }, Now, 0, EDumpRequestKind::Live);
			}
			continue;
		}

		if (Event.Status == EOnDemandDebugStreamingStatus::SendingHttp)
		{
			// Requests issued before the visualizer was enabled are not in flight here. The first unsent read with this
			// range is taken, as the event does not say which one was sent.
			FInFlightRequest* InFlight = nullptr;
			if (const TArray<FInFlightKey, TInlineAllocator<1>>* Candidates = InFlightByHttpRange.Find({ Event.ChunkId, Event.HttpRangeMin, Event.HttpRangeMax }))
			{
				for (const FInFlightKey& Candidate : *Candidates)
				{
					FInFlightRequest* Request = InFlightRequests.Find(Candidate);
					if (Request && Request->NumSending < Request->Count)
					{
						InFlight = Request;
						break;
					}
				}
			}
			if (!InFlight)
			{
				continue;
			}

			++InFlight->NumSending;
			InFlight->HttpRequestId = Event.HttpRequestId;
			if (FTrackedAsset* SendingTracked = InFlight->Asset != FObjectKey() ? TrackedAssets.Find(InFlight->Asset) : nullptr)
			{
				++SendingTracked->SendingIasRequests;
			}
			QueueDumpRequest(Event, { Cast<UStreamableRenderAsset>(InFlight->Asset.ResolveObjectPtr()), InFlight->MipIndex }, Now, 0, EDumpRequestKind::Live);
			continue;
		}

		FTrackedAsset* Tracked = nullptr;
		uint32 DurationMs = 0;
		if (FInFlightRequest* InFlight = InFlightRequests.Find(Key))
		{
			DurationMs = uint32(FMath::Clamp((Now - InFlight->IssueTime) * 1000.0, 0.0, double(MAX_uint32)));
			Attribution.Asset = Cast<UStreamableRenderAsset>(InFlight->Asset.ResolveObjectPtr());
			Attribution.MipIndex = InFlight->MipIndex;
			const bool bWasAttributed = InFlight->Asset != FObjectKey();

			// Requests sharing a key are not told apart, so a completion takes the furthest along one.
			bool bWasSending = false;
			if (InFlight->NumSending > 0)
			{
				--InFlight->NumSending;
				bWasSending = true;
			}
			if (Event.Status == EOnDemandDebugStreamingStatus::CompletedHttp)
			{
				Event.HttpRequestId = InFlight->HttpRequestId;
			}

			if (--InFlight->Count <= 0)
			{
				const FHttpRangeKey RangeKey{ Event.ChunkId, InFlight->HttpRangeMin, InFlight->HttpRangeMax };
				if (TArray<FInFlightKey, TInlineAllocator<1>>* Keys = InFlightByHttpRange.Find(RangeKey))
				{
					Keys->RemoveSingleSwap(Key);
					if (Keys->IsEmpty())
					{
						InFlightByHttpRange.Remove(RangeKey);
					}
				}
				InFlightRequests.Remove(Key);
			}

			PendingIasRequests = FMath::Max(0, PendingIasRequests - 1);
			if (bWasAttributed)
			{
				Tracked = Attribution.Asset ? TrackedAssets.Find(FObjectKey(Attribution.Asset)) : nullptr;
				if (Tracked)
				{
					Tracked->PendingIasRequests = FMath::Max(0, Tracked->PendingIasRequests - 1);
					if (bWasSending)
					{
						Tracked->SendingIasRequests = FMath::Max(0, Tracked->SendingIasRequests - 1);
					}
				}
			}
			else
			{
				// The asset index may have been updated since the request was issued.
				Attribution = Attribute(Event, Now);
			}
		}
		else
		{
			// Issued before the visualizer was enabled.
			Attribution = Attribute(Event, Now);
		}

		switch (Event.Status)
		{
		case EOnDemandDebugStreamingStatus::CompletedHttp:
			++NumHttpCompleted;
			HttpBytes += Event.Size;
			break;
		case EOnDemandDebugStreamingStatus::CompletedCache:
			++NumCacheCompleted;
			CacheBytes += Event.Size;
			break;
		case EOnDemandDebugStreamingStatus::Failed:
			++NumFailed;
			break;
		case EOnDemandDebugStreamingStatus::Canceled:
			++NumCanceled;
			break;
		default:
			break;
		}

		// A package missing from the index, or with assets still loading, has not had its assets indexed yet. Hold the
		// request for a while rather than reporting it as unknown.
		const FPackageId PackageId = StreamingVisualizer::GetPackageId(Event.ChunkId);
		const bool bUnindexedPackage = !Attribution.Asset && IsBulkDataType(Event.ChunkId.GetChunkType())
			&& (!IsPackageIndexed(PackageId) || PackagesWithLoadingAssets.Contains(PackageId));
		if (bUnindexedPackage)
		{
			DeferredEvents.Add({ Event, DurationMs, Now });
			continue;
		}

		QueueDumpRequest(Event, Attribution, Now, DurationMs, EDumpRequestKind::Live);
		FinishEvent(Event, Attribution, Tracked, Now, DurationMs);
	}

	ProcessingEvents.Reset();
}

void FIoStoreOnDemandStreamingVisualizer::FinishEvent(const FOnDemandDebugStreamingRequestParams& Event, const FAttribution& Attribution, FTrackedAsset* Tracked, double Now, uint32 DurationMs)
{
	const bool bArrived = Event.Status == EOnDemandDebugStreamingStatus::CompletedHttp || Event.Status == EOnDemandDebugStreamingStatus::CompletedCache;
	if (bArrived && Attribution.Asset)
	{
		if (!Tracked)
		{
			Tracked = &TrackedAssets.FindOrAdd(FObjectKey(Attribution.Asset));
			Tracked->Asset = Attribution.Asset;
		}
		const bool bHttp = Event.Status == EOnDemandDebugStreamingStatus::CompletedHttp;
		if (bHttp || GIasStreamingVisualizerShowCacheHits)
		{
			Tracked->LastArrivalTime = Now;
			Tracked->LastArrivalFrame = GFrameCounter;
			Tracked->LastArrivalSource = bHttp ? EArrivalSource::IasHttp : EArrivalSource::IasCache;
		}

		if (Attribution.MipIndex != INDEX_NONE)
		{
			const int32 MipIndex = Attribution.MipIndex;
			FArrivedMip* Arrived = Tracked->ArrivedMips.FindByPredicate([MipIndex](const FArrivedMip& Mip)
			{
				return Mip.MipIndex == MipIndex;
			});
			if (!Arrived)
			{
				Arrived = &Tracked->ArrivedMips.AddDefaulted_GetRef();
				Arrived->MipIndex = MipIndex;
			}
			Arrived->Offset = Event.Offset;
			Arrived->Size = Event.Size;
			Arrived->ArrivalTime = Now;
		}
	}

	if (Event.Status == EOnDemandDebugStreamingStatus::Canceled && Attribution.Asset)
	{
		if (!Tracked)
		{
			Tracked = &TrackedAssets.FindOrAdd(FObjectKey(Attribution.Asset));
			Tracked->Asset = Attribution.Asset;
		}
		FAbandonedStreamIn& Abandoned = Tracked->Abandoned;
		const double IssueTime = Now - double(DurationMs) / 1000.0;
		if (!Abandoned.bActive)
		{
			Abandoned = FAbandonedStreamIn();
			Abandoned.bActive = true;
			Abandoned.StartTime = IssueTime;
		}
		Abandoned.StartTime = FMath::Min(Abandoned.StartTime, IssueTime);
		Abandoned.LastActivityTime = Now;
		if (Attribution.MipIndex != INDEX_NONE)
		{
			Abandoned.CanceledMips.AddUnique(Attribution.MipIndex);
		}
		else
		{
			++Abandoned.NumOtherCanceled;
		}
		Tracked->LastCancelTime = Now;
	}

	if (Event.Status != EOnDemandDebugStreamingStatus::Canceled || !Attribution.Asset)
	{
		FRecentEvent Recent;
		Recent.Time = Now;
		Recent.Label = MakeEventLabel(Event, Attribution);
		Recent.GroupLabel = MakeGroupLabel(Event, Attribution);
		Recent.Asset = Attribution.Asset;
		Recent.ChunkId = Event.ChunkId;
		Recent.MipIndex = Attribution.MipIndex;
		Recent.HttpRequestId = Event.HttpRequestId;
		Recent.Size = Event.Size;
		Recent.DurationMs = DurationMs;
		Recent.Status = Event.Status;
		AddRecentEvent(MoveTemp(Recent));
	}
}

void FIoStoreOnDemandStreamingVisualizer::AddRecentEvent(FRecentEvent&& Recent)
{
	if (RecentEvents.Num() >= MaxRecentEvents)
	{
		// Rows the filter hides go first, so they do not push the shown ones out. They are kept until then, as the meshes
		// that let a row through may only be found after its request finishes.
		int32 RemoveIndex = 0;
		if (!FilterFragments.IsEmpty())
		{
			const int32 HiddenIndex = RecentEvents.IndexOfByPredicate([this](const FRecentEvent& Event)
			{
				return !PassesFilter(FObjectKey(Event.Asset.Get()));
			});
			if (HiddenIndex == INDEX_NONE && !PassesFilter(FObjectKey(Recent.Asset.Get())))
			{
				return;
			}
			RemoveIndex = HiddenIndex != INDEX_NONE ? HiddenIndex : 0;
		}
		RecentEvents.RemoveAt(RemoveIndex, EAllowShrinking::No);
	}
	RecentEvents.Add(MoveTemp(Recent));
}

void FIoStoreOnDemandStreamingVisualizer::ReportAbandonedStreamIn(FTrackedAsset& Tracked, double Now)
{
	FAbandonedStreamIn& Abandoned = Tracked.Abandoned;
	UStreamableRenderAsset* Asset = Tracked.Asset.Get();

	TArray<int32, TInlineAllocator<16>> Mips(Abandoned.CanceledMips);
	for (int32 MipIndex : Abandoned.DroppedMips)
	{
		Mips.AddUnique(MipIndex);
	}

	FString Label = Asset ? Asset->GetName() : FString(TEXT("?"));
	if (!Mips.IsEmpty())
	{
		Label = StreamingVisualizer::FormatGroupLabel(Label, Mips, Asset);
	}
	Label += TEXT("  canceled");
	if (!Abandoned.DroppedMips.IsEmpty())
	{
		Label += FString::Printf(TEXT(", %d of %d mips had arrived"), Abandoned.DroppedMips.Num(), Mips.Num());
	}

	FRecentEvent Recent;
	Recent.Time = Now;
	Recent.Label = Label;
	Recent.GroupLabel = MoveTemp(Label);
	Recent.Asset = Tracked.Asset;
	Recent.bSummary = true;
	Recent.Size = Abandoned.DroppedBytes;
	Recent.DurationMs = uint32(FMath::Clamp((Abandoned.LastActivityTime - Abandoned.StartTime) * 1000.0, 0.0, double(MAX_uint32)));
	Recent.Status = EOnDemandDebugStreamingStatus::Canceled;
	AddRecentEvent(MoveTemp(Recent));

	QueueDumpAbandoned(Tracked, Now);
	Abandoned = FAbandonedStreamIn();
}

void FIoStoreOnDemandStreamingVisualizer::ResolveDeferredEvents(double Now)
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, ResolveDeferredEvents);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_ResolveDeferredEvents);

	if (DeferredEvents.IsEmpty())
	{
		return;
	}

	// Events are deferred in order, so the ones that have waited long enough are at the front.
	int32 NumToResolve = 0;
	while (NumToResolve < DeferredEvents.Num() && Now - DeferredEvents[NumToResolve].Time >= DeferredEventSeconds)
	{
		++NumToResolve;
	}
	if (NumToResolve == 0)
	{
		return;
	}

	TArray<FDeferredEvent> Events(DeferredEvents.GetData(), NumToResolve);
	DeferredEvents.RemoveAt(0, NumToResolve, EAllowShrinking::No);
	for (const FDeferredEvent& Deferred : Events)
	{
		const FAttribution Attribution = Attribute(Deferred.Event, Now);
		QueueDumpRequest(Deferred.Event, Attribution, Deferred.Time, Deferred.DurationMs, EDumpRequestKind::Deferred);
		FinishEvent(Deferred.Event, Attribution, nullptr, Now, Deferred.DurationMs);
	}
}

void FIoStoreOnDemandStreamingVisualizer::ReattributeInFlightRequests(double Now)
{
	if (!bAssetsIndexedSinceReattribution)
	{
		return;
	}
	bAssetsIndexedSinceReattribution = false;

	CSV_SCOPED_TIMING_STAT(IasVisualizer, ReattributeInFlightRequests);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_ReattributeInFlightRequests);

	for (TPair<FInFlightKey, FInFlightRequest>& Pair : InFlightRequests)
	{
		FInFlightRequest& InFlight = Pair.Value;
		if (InFlight.Asset != FObjectKey() || !IsBulkDataType(Pair.Key.ChunkId.GetChunkType()))
		{
			continue;
		}

		FOnDemandDebugStreamingRequestParams Event;
		Event.ChunkId = Pair.Key.ChunkId;
		Event.Offset = Pair.Key.Offset;
		Event.Size = Pair.Key.Size;
		const FAttribution Attribution = Attribute(Event, Now);
		if (!Attribution.Asset)
		{
			continue;
		}

		// Counted as ProcessEvents would have at issue, so the completion's bookkeeping matches.
		InFlight.Asset = FObjectKey(Attribution.Asset);
		InFlight.MipIndex = Attribution.MipIndex;
		FTrackedAsset& Tracked = TrackedAssets.FindOrAdd(InFlight.Asset);
		Tracked.Asset = Attribution.Asset;
		Tracked.PendingIasRequests += InFlight.Count;
		Tracked.SendingIasRequests += InFlight.NumSending;
		QueueDumpRequest(Event, Attribution, Now, 0, EDumpRequestKind::Reattributed);
	}
}

bool FIoStoreOnDemandStreamingVisualizer::IsArrivalFlashing(const FTrackedAsset& Tracked, double Now)
{
	return Tracked.LastArrivalSource != EArrivalSource::None
		&& (Now - Tracked.LastArrivalTime < ArrivalFlashSeconds || GFrameCounter - Tracked.LastArrivalFrame < MinFlashFrames);
}

void FIoStoreOnDemandStreamingVisualizer::UpdateTrackedAssets(double Now)
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, UpdateTrackedAssets);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_UpdateTrackedAssets);

	for (TMap<FObjectKey, FTrackedAsset>::TIterator It = TrackedAssets.CreateIterator(); It; ++It)
	{
		FTrackedAsset& Tracked = It.Value();
		const UStreamableRenderAsset* Asset = Tracked.Asset.Get();
		if (!Asset)
		{
			It.RemoveCurrent();
			continue;
		}

		const FStreamableRenderResourceState State = Asset->GetStreamableResourceState();
		const bool bInFlight = State.NumRequestedLODs != State.NumResidentLODs;

		// Arrived mips become visible when the stream-in they belong to completes; until then the HUD shows them waiting.
		if (!Tracked.ArrivedMips.IsEmpty())
		{
			const int32 FirstResidentMip = State.LODCountToAssetFirstLODIdx(State.NumResidentLODs);
			const bool bStreamInPending = bInFlight || Tracked.PendingIasRequests > 0;
			FAbandonedStreamIn& Abandoned = Tracked.Abandoned;
			Tracked.ArrivedMips.RemoveAll([FirstResidentMip, bStreamInPending, Now, &Abandoned](const FArrivedMip& Mip)
			{
				if (Mip.MipIndex >= FirstResidentMip)
				{
					return true;
				}
				if (bStreamInPending || Now - Mip.ArrivalTime <= ArrivedMipDiscardSeconds)
				{
					return false;
				}
				// Never became visible, so the stream-in it belonged to was abandoned after it downloaded.
				if (!Abandoned.bActive)
				{
					Abandoned = FAbandonedStreamIn();
					Abandoned.bActive = true;
					Abandoned.StartTime = Mip.ArrivalTime;
				}
				Abandoned.StartTime = FMath::Min(Abandoned.StartTime, Mip.ArrivalTime);
				Abandoned.LastActivityTime = Now;
				Abandoned.DroppedMips.AddUnique(Mip.MipIndex);
				Abandoned.DroppedBytes += Mip.Size;
				return true;
			});
		}

		if (Tracked.Abandoned.bActive && Now - Tracked.Abandoned.LastActivityTime > AbandonedStreamInSettleSeconds)
		{
			ReportAbandonedStreamIn(Tracked, Now);
		}

		const bool bCancelFlashing = Tracked.LastCancelTime >= 0.0 && Now - Tracked.LastCancelTime < CancelFlashSeconds;
		if (!bInFlight && !IsArrivalFlashing(Tracked, Now) && !bCancelFlashing && Tracked.PendingIasRequests == 0 && Tracked.ArrivedMips.IsEmpty()
			&& !Tracked.Abandoned.bActive)
		{
			It.RemoveCurrent();
		}
	}
}

void FIoStoreOnDemandStreamingVisualizer::UpdateAssetNumbers()
{
	// Each HTTP request being downloaded holds a lane, the lowest free one, until its last read completes or is
	// canceled. The dispatcher caps how many are sent at once, so lanes stay within iax.HttpMaxInflight.
	struct FOldestSending
	{
		uint32 HttpRequestId = 0;
		double IssueTime = 0.0;
	};
	TSet<uint32> SendingRequestIds;
	TMap<FObjectKey, FOldestSending> OldestSendingByAsset;
	for (const TPair<FInFlightKey, FInFlightRequest>& Pair : InFlightRequests)
	{
		const FInFlightRequest& Request = Pair.Value;
		if (Request.NumSending <= 0)
		{
			continue;
		}
		SendingRequestIds.Add(Request.HttpRequestId);
		if (Request.Asset != FObjectKey())
		{
			// As in the HUD table, an asset with mips in several HTTP requests goes with its oldest.
			FOldestSending* Oldest = OldestSendingByAsset.Find(Request.Asset);
			if (!Oldest || Request.IssueTime < Oldest->IssueTime)
			{
				OldestSendingByAsset.Add(Request.Asset, { Request.HttpRequestId, Request.IssueTime });
			}
		}
	}

	TBitArray<> UsedLanes;
	for (TMap<uint32, int32>::TIterator It = HttpRequestLanes.CreateIterator(); It; ++It)
	{
		if (!SendingRequestIds.Contains(It.Key()))
		{
			It.RemoveCurrent();
			continue;
		}
		if (UsedLanes.Num() <= It.Value())
		{
			UsedLanes.SetNum(It.Value() + 1, false);
		}
		UsedLanes[It.Value()] = true;
	}

	// Request ids increase as requests are sent, so requests that started in the same frame take lanes in send order.
	TArray<uint32, TInlineAllocator<16>> NewRequestIds;
	for (uint32 HttpRequestId : SendingRequestIds)
	{
		if (!HttpRequestLanes.Contains(HttpRequestId))
		{
			NewRequestIds.Add(HttpRequestId);
		}
	}
	NewRequestIds.Sort();
	int32 NextLane = 1;
	for (uint32 HttpRequestId : NewRequestIds)
	{
		while (NextLane < UsedLanes.Num() && UsedLanes[NextLane])
		{
			++NextLane;
		}
		HttpRequestLanes.Add(HttpRequestId, NextLane++);
	}

	AssetNumbers.Reset();
	for (const TPair<FObjectKey, FOldestSending>& Pair : OldestSendingByAsset)
	{
		if (const int32* Lane = HttpRequestLanes.Find(Pair.Value.HttpRequestId))
		{
			AssetNumbers.Add(Pair.Key, *Lane);
		}
	}
}

FIoStoreOnDemandStreamingVisualizer::FAttribution FIoStoreOnDemandStreamingVisualizer::Attribute(const FOnDemandDebugStreamingRequestParams& Event, double Now)
{
	FAttribution Attribution;
	if (!IsBulkDataType(Event.ChunkId.GetChunkType()))
	{
		return Attribution;
	}

	const FPackageId PackageId = StreamingVisualizer::GetPackageId(Event.ChunkId);
	TArray<TWeakObjectPtr<UStreamableRenderAsset>>* Assets = AssetsByPackage.Find(PackageId);
	if (!Assets)
	{
		return Attribution;
	}

	// A read no mip claims is credited to the package's asset only when there is just one to choose from.
	UStreamableRenderAsset* OnlyAsset = nullptr;
	int32 NumAssets = 0;

	for (const TWeakObjectPtr<UStreamableRenderAsset>& WeakAsset : *Assets)
	{
		UStreamableRenderAsset* Asset = WeakAsset.Get();
		if (!Asset)
		{
			continue;
		}

		OnlyAsset = NumAssets++ == 0 ? Asset : nullptr;

		const FTexturePlatformData* PlatformData = StreamingVisualizer::GetTexturePlatformData(Asset);
		if (!PlatformData)
		{
			continue;
		}

		for (int32 MipIndex = 0; MipIndex < PlatformData->Mips.Num(); ++MipIndex)
		{
			const FByteBulkData& BulkData = PlatformData->Mips[MipIndex].BulkData;
			const int64 BulkDataSize = BulkData.GetBulkDataSize();
			if (BulkDataSize <= 0 || BulkData.CreateChunkId() != Event.ChunkId)
			{
				continue;
			}

			const int64 BulkDataOffset = BulkData.GetBulkDataOffsetInFile();
			if (int64(Event.Offset) >= BulkDataOffset && int64(Event.Offset) < BulkDataOffset + BulkDataSize)
			{
				Attribution.Asset = Asset;
				Attribution.MipIndex = MipIndex;
				return Attribution;
			}
		}
	}

	Attribution.Asset = NumAssets == 1 ? OnlyAsset : nullptr;
	return Attribution;
}

FString FIoStoreOnDemandStreamingVisualizer::MakeEventLabel(const FOnDemandDebugStreamingRequestParams& Event, const FAttribution& Attribution) const
{
	if (!Attribution.Asset)
	{
		const FPackageId PackageId = StreamingVisualizer::GetPackageId(Event.ChunkId);
		const TWeakObjectPtr<UPackage>* WeakPackage = PackagesById.Find(PackageId);
		if (const UPackage* Package = WeakPackage ? WeakPackage->Get() : nullptr)
		{
			return FString::Printf(TEXT("%s (%s)"), *FPackageName::GetShortName(Package->GetName()), *LexToString(Event.ChunkId.GetChunkType()));
		}
		return FString::Printf(TEXT("%s pkg 0x%016llx"), *LexToString(Event.ChunkId.GetChunkType()), PackageId.Value());
	}

	if (Attribution.MipIndex != INDEX_NONE)
	{
		const FTexturePlatformData* PlatformData = StreamingVisualizer::GetTexturePlatformData(Attribution.Asset);
		if (PlatformData && PlatformData->Mips.IsValidIndex(Attribution.MipIndex))
		{
			return FString::Printf(TEXT("%s mip %d (%s)"), *Attribution.Asset->GetName(), Attribution.MipIndex,
				*StreamingVisualizer::FormatMipSize(PlatformData->Mips[Attribution.MipIndex]));
		}
	}

	return FString::Printf(TEXT("%s (%s)"), *Attribution.Asset->GetName(), *Attribution.Asset->GetClass()->GetName());
}

FString FIoStoreOnDemandStreamingVisualizer::MakeGroupLabel(const FOnDemandDebugStreamingRequestParams& Event, const FAttribution& Attribution) const
{
	return Attribution.Asset ? Attribution.Asset->GetName() : MakeEventLabel(Event, Attribution);
}

////////////////////////////////////////////////////////////////////////////////
// Package index: the loaded packages and streamable assets, to attribute requests to them.

namespace StreamingVisualizer::PackageIndex
{

/** Objects with these flags are still being loaded, so they are indexed later. */
static const EInternalObjectFlags StillLoadingInternalFlags = EInternalObjectFlags::Async | EInternalObjectFlags::PendingConstruction | EInternalObjectFlags_AsyncLoading;

/** Indexed packages checked per tick for having been unloaded. Each check misses the cache, so this is kept small. */
static constexpr int32 SweepPerFrame = 64;

/** Minimum time between the starts of passes over the package index, which only needs to keep up with unloads. */
static constexpr double SweepIntervalSeconds = 10.0;

} // namespace StreamingVisualizer::PackageIndex

void FIoStoreOnDemandStreamingVisualizer::BuildInitialAssetIndex(double Now)
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, BuildInitialAssetIndex);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_BuildInitialAssetIndex);

	using namespace StreamingVisualizer;

	const double StartTime = FPlatformTime::Seconds();

	// GetObjectsOfClass skips objects that are still loading, and their creation has already been reported, so they are
	// queued to be indexed once loaded. They are found first, so one that finishes loading in between is still found below.
	LoadingObjectIndices.Reset();
	for (int32 ObjectIndex = 0; ObjectIndex < GUObjectArray.GetObjectArrayNum(); ++ObjectIndex)
	{
		FUObjectItem* Item = GUObjectArray.IndexToObject(ObjectIndex);
		if (!Item || !Item->GetObject() || !Item->HasAnyFlags(PackageIndex::StillLoadingInternalFlags))
		{
			continue;
		}
		const UObject* Object = static_cast<UObject*>(Item->GetObject());
		if (Object->IsA<UPackage>() || Object->IsA<UStreamableRenderAsset>())
		{
			LoadingObjectIndices.Add(ObjectIndex);
		}
	}

	TArray<UObject*> Objects;
	// GetObjectsOfClass skips most loading objects but not all, so the rest are excluded here too: the scan above queued them.
	GetObjectsOfClass(UStreamableRenderAsset::StaticClass(), Objects, /*bIncludeDerivedClasses*/ true, RF_ClassDefaultObject,
		EInternalObjectFlags::Garbage | PackageIndex::StillLoadingInternalFlags);

	AssetsByPackage.Reset();
	for (UObject* Object : Objects)
	{
		UStreamableRenderAsset* Asset = static_cast<UStreamableRenderAsset*>(Object);
		if (const UPackage* Package = Asset->GetPackage())
		{
			AssetsByPackage.FindOrAdd(Package->GetPackageId()).Add(Asset);
		}
	}

	// Lets requests for other bulk data owners (audio, for example) be reported by package and class.
	Objects.Reset();
	GetObjectsOfClass(UPackage::StaticClass(), Objects, /*bIncludeDerivedClasses*/ false, RF_ClassDefaultObject,
		EInternalObjectFlags::Garbage | PackageIndex::StillLoadingInternalFlags);
	PackagesById.Reset();
	for (UObject* Object : Objects)
	{
		UPackage* Package = static_cast<UPackage*>(Object);
		PackagesById.Add(Package->GetPackageId(), Package);
	}
	RebuildPackageIndexKeys();

	UE_LOGF(LogIasStreamingVisualizer, Verbose, "Indexed %d packages with streamable assets and %d packages in %.2fms",
		AssetsByPackage.Num(), PackagesById.Num(), (FPlatformTime::Seconds() - StartTime) * 1000.0);
}

void FIoStoreOnDemandStreamingVisualizer::NotifyUObjectCreated(const UObjectBase* Object, int32 Index)
{
	const UClass* Class = Object->GetClass();
	if (!Class || (Class != UPackage::StaticClass() && !Class->IsChildOf(UStreamableRenderAsset::StaticClass())))
	{
		return;
	}

	TUniqueLock Lock(CreatedObjectsMutex);
	CreatedObjectIndices.Add(Index);
}

void FIoStoreOnDemandStreamingVisualizer::OnUObjectArrayShutdown()
{
	if (bCreateListenerRegistered)
	{
		GUObjectArray.RemoveUObjectCreateListener(this);
		bCreateListenerRegistered = false;
	}
}

void FIoStoreOnDemandStreamingVisualizer::IndexCreatedObjects()
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, IndexCreatedObjects);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_IndexCreatedObjects);

	using namespace StreamingVisualizer;

	{
		TUniqueLock Lock(CreatedObjectsMutex);
		LoadingObjectIndices.Append(CreatedObjectIndices);
		CreatedObjectIndices.Reset();
	}
	PackagesWithLoadingAssets.Reset();

	// The slots are checked again here, since an object may have been destroyed and its slot reused since it was queued.
	int32 NumStillLoading = 0;
	for (int32 LoadingIndex = 0; LoadingIndex < LoadingObjectIndices.Num(); ++LoadingIndex)
	{
		const int32 ObjectIndex = LoadingObjectIndices[LoadingIndex];
		FUObjectItem* Item = GUObjectArray.IndexToObject(ObjectIndex);
		UObject* Object = Item ? static_cast<UObject*>(Item->GetObject()) : nullptr;
		if (!Object || Item->HasAnyFlags(EInternalObjectFlags::Garbage | EInternalObjectFlags::Unreachable))
		{
			continue;
		}
		const bool bStillLoading = Item->HasAnyFlags(PackageIndex::StillLoadingInternalFlags);

		if (UPackage* Package = ExactCast<UPackage>(Object))
		{
			// The loader sets the id while it loads the package, so it is only read once loading is done. Packages it does
			// not load never get one.
			if (bStillLoading)
			{
				LoadingObjectIndices[NumStillLoading++] = ObjectIndex;
			}
			else if (Package->GetPackageId().IsValid())
			{
				if (TWeakObjectPtr<UPackage>* IndexedPackage = PackagesById.Find(Package->GetPackageId()))
				{
					*IndexedPackage = Package;
				}
				else
				{
					if (!AssetsByPackage.Contains(Package->GetPackageId()))
					{
						PackageIndexKeys.Add(Package->GetPackageId());
					}
					PackagesById.Add(Package->GetPackageId(), Package);
				}
			}
			continue;
		}

		// Attribution reads the asset's streaming data, so it is only indexed once loaded.
		UStreamableRenderAsset* Asset = Cast<UStreamableRenderAsset>(Object);
		if (!Asset || Asset->HasAnyFlags(RF_ClassDefaultObject))
		{
			continue;
		}
		if (bStillLoading)
		{
			if (const UPackage* Package = Asset->GetPackage())
			{
				PackagesWithLoadingAssets.Add(Package->GetPackageId());
			}
			LoadingObjectIndices[NumStillLoading++] = ObjectIndex;
			continue;
		}
		IndexAsset(*Asset);
	}
	LoadingObjectIndices.SetNum(NumStillLoading, EAllowShrinking::No);
}

void FIoStoreOnDemandStreamingVisualizer::IndexAsset(UStreamableRenderAsset& Asset)
{
	const UPackage* Package = Asset.GetPackage();
	if (!Package)
	{
		return;
	}

	const FPackageId PackageId = Package->GetPackageId();
	TArray<TWeakObjectPtr<UStreamableRenderAsset>>* Assets = AssetsByPackage.Find(PackageId);
	if (!Assets)
	{
		if (!PackagesById.Contains(PackageId))
		{
			PackageIndexKeys.Add(PackageId);
		}
		Assets = &AssetsByPackage.Add(PackageId);
	}
	if (!Assets->Contains(&Asset))
	{
		// Drop assets of earlier loads of the package as new ones are found, so reloaded packages do not grow the list.
		Assets->RemoveAllSwap([](const TWeakObjectPtr<UStreamableRenderAsset>& WeakAsset) { return !WeakAsset.IsValid(); }, EAllowShrinking::No);
		Assets->Add(&Asset);
		bAssetsIndexedSinceReattribution = true;
	}
}

void FIoStoreOnDemandStreamingVisualizer::PruneAssetIndex(double Now)
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, PruneAssetIndex);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_PruneAssetIndex);

	using namespace StreamingVisualizer;

	if (PackageIndexSweepCursor >= PackageIndexKeys.Num())
	{
		if (Now - PackageIndexSweepStartTime < PackageIndex::SweepIntervalSeconds)
		{
			return;
		}
		PackageIndexSweepStartTime = Now;
		PackageIndexSweepCursor = 0;
	}

	for (int32 NumChecked = 0; NumChecked < PackageIndex::SweepPerFrame && PackageIndexSweepCursor < PackageIndexKeys.Num(); ++NumChecked)
	{
		const FPackageId PackageId = PackageIndexKeys[PackageIndexSweepCursor];
		bool bIndexed = false;
		if (const TWeakObjectPtr<UPackage>* Package = PackagesById.Find(PackageId))
		{
			if (Package->IsValid())
			{
				bIndexed = true;
			}
			else
			{
				PackagesById.Remove(PackageId);
			}
		}
		if (TArray<TWeakObjectPtr<UStreamableRenderAsset>>* Assets = AssetsByPackage.Find(PackageId))
		{
			Assets->RemoveAllSwap([](const TWeakObjectPtr<UStreamableRenderAsset>& WeakAsset) { return !WeakAsset.IsValid(); });
			if (Assets->IsEmpty())
			{
				AssetsByPackage.Remove(PackageId);
			}
			else
			{
				bIndexed = true;
			}
		}

		// The key that is swapped in is checked next, so none are skipped.
		if (bIndexed)
		{
			++PackageIndexSweepCursor;
		}
		else
		{
			PackageIndexKeys.RemoveAtSwap(PackageIndexSweepCursor, EAllowShrinking::No);
		}
	}
}

void FIoStoreOnDemandStreamingVisualizer::RebuildPackageIndexKeys()
{
	PackagesById.GenerateKeyArray(PackageIndexKeys);
	for (const TPair<FPackageId, TArray<TWeakObjectPtr<UStreamableRenderAsset>>>& Pair : AssetsByPackage)
	{
		if (!PackagesById.Contains(Pair.Key))
		{
			PackageIndexKeys.Add(Pair.Key);
		}
	}
	PackageIndexSweepCursor = 0;
}

bool FIoStoreOnDemandStreamingVisualizer::IsPackageIndexed(const FPackageId& PackageId) const
{
	if (const TWeakObjectPtr<UPackage>* Package = PackagesById.Find(PackageId); Package && Package->IsValid())
	{
		return true;
	}
	if (const TArray<TWeakObjectPtr<UStreamableRenderAsset>>* Assets = AssetsByPackage.Find(PackageId))
	{
		return Assets->ContainsByPredicate([](const TWeakObjectPtr<UStreamableRenderAsset>& WeakAsset) { return WeakAsset.IsValid(); });
	}
	return false;
}

////////////////////////////////////////////////////////////////////////////////
// Overlay: the meshes using assets with IAS activity and their colors and shapes, shared by the labels and the minimap.

namespace StreamingVisualizer::Overlay
{

/** Maximum shapes drawn on each minimap. The most interesting states are drawn first. */
static constexpr int32 MaxShapes = 512;

/** How often the texture streamer is asked again which components use a tracked asset, to find ones that come into view. */
static constexpr double ComponentLookupSeconds = 0.5;

/** Newly found components per frame whose textures and meshes are gathered. Ones gathered late can miss a short arrival flash. */
static constexpr int32 MaxGathersPerFrame = 32;

/** Overlay components checked for expiry per tick, beyond those of tracked assets which are updated every tick. */
static constexpr int32 SweepPerFrame = 256;

/** Components not rendered for this long are dropped, and found again if their asset streams while they are in view. */
static constexpr double ComponentTimeoutSeconds = 3.0;

static constexpr int32 NumColors = int32(EColor::Count);

static const FLinearColor Palette[NumColors] =
{
	OnDemandDebugColors::Resident,       // Resident
	OnDemandDebugColors::Queued,         // QueuedIas
	OnDemandDebugColors::Downloading,    // DownloadingIas
	OnDemandDebugColors::CacheHit,       // ArrivedIasCache
	OnDemandDebugColors::Downloaded,     // ArrivedIasHttp
	OnDemandDebugColors::Canceled        // Canceled
};

static const TCHAR* const PaletteNames[NumColors] =
{
	TEXT("resident"),
	TEXT("queued"),
	TEXT("downloading"),
	TEXT("cache hit"),
	TEXT("downloaded"),
	TEXT("canceled")
};

static FLinearColor GetColor(EColor Color)
{
	return Palette[FMath::Min(int32(Color), NumColors - 1)];
}

static const TCHAR* GetColorName(EColor Color)
{
	return PaletteNames[FMath::Min(int32(Color), NumColors - 1)];
}

static bool IsColorShown(EColor Color)
{
	switch (Color)
	{
	case Overlay::EColor::Canceled:
	case Overlay::EColor::QueuedIas:
	case Overlay::EColor::DownloadingIas:
	case Overlay::EColor::ArrivedIasHttp:
		return true;
	case Overlay::EColor::ArrivedIasCache:
		return GIasStreamingVisualizerShowCacheHits;
	default:
		return false;
	}
}

/** Convex hull of 2D points, counter-clockwise (monotone chain). Returns the number of hull points written to OutHull. */
static int32 ComputeConvexHull(TArrayView<FVector2D> Points, FVector2D (&OutHull)[16])
{
	check(Points.Num() <= 8);

	Algo::Sort(Points, [](const FVector2D& A, const FVector2D& B)
	{
		return A.X != B.X ? A.X < B.X : A.Y < B.Y;
	});

	auto Cross = [](const FVector2D& Origin, const FVector2D& A, const FVector2D& B)
	{
		return (A.X - Origin.X) * (B.Y - Origin.Y) - (A.Y - Origin.Y) * (B.X - Origin.X);
	};

	int32 NumHull = 0;
	for (const FVector2D& Point : Points)
	{
		while (NumHull >= 2 && Cross(OutHull[NumHull - 2], OutHull[NumHull - 1], Point) <= 0.0)
		{
			--NumHull;
		}
		OutHull[NumHull++] = Point;
	}
	const int32 LowerHullSize = NumHull + 1;
	for (int32 PointIndex = Points.Num() - 2; PointIndex >= 0; --PointIndex)
	{
		while (NumHull >= LowerHullSize && NumHull >= 2 && Cross(OutHull[NumHull - 2], OutHull[NumHull - 1], Points[PointIndex]) <= 0.0)
		{
			--NumHull;
		}
		OutHull[NumHull++] = Points[PointIndex];
	}

	// The last point repeats the first.
	return FMath::Max(0, NumHull - 1);
}

/** What box corners cover seen from above, counter-clockwise, and their lowest height. Returns the number of hull points. */
static int32 ComputeFootprint(const FVector (&WorldCorners)[8], FVector2D (&OutHull)[16], double& OutMinZ)
{
	FVector2D TopDown[8];
	OutMinZ = TNumericLimits<double>::Max();
	for (int32 CornerIndex = 0; CornerIndex < 8; ++CornerIndex)
	{
		TopDown[CornerIndex] = FVector2D(WorldCorners[CornerIndex].X, WorldCorners[CornerIndex].Y);
		OutMinZ = FMath::Min(OutMinZ, WorldCorners[CornerIndex].Z);
	}
	return Overlay::ComputeConvexHull(MakeArrayView(TopDown), OutHull);
}

/** The static or skinned mesh the component draws, streamable or not. */
static UStreamableRenderAsset* GetComponentMesh(const UPrimitiveComponent& Component)
{
	if (const UStaticMeshComponent* StaticMeshComponent = Cast<UStaticMeshComponent>(&Component))
	{
		return StaticMeshComponent->GetStaticMesh();
	}
	if (const USkinnedMeshComponent* SkinnedMeshComponent = Cast<USkinnedMeshComponent>(&Component))
	{
		return SkinnedMeshComponent->GetSkinnedAsset();
	}
	return nullptr;
}

} // namespace StreamingVisualizer::Overlay

void FIoStoreOnDemandStreamingVisualizer::AddTrackedAssetComponents(double Now)
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, AddTrackedAssetComponents);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_AddTrackedAssetComponents);

	using namespace StreamingVisualizer;

	const bool bMiniMap = GIasStreamingVisualizerMiniMapShow && !MiniMapViews.IsEmpty();
	IRenderAssetStreamingManager& StreamingManager = IStreamingManager::Get().GetRenderAssetStreamingManager();
	TArray<const IPrimitiveComponent*> Components;
	for (TMap<FObjectKey, FTrackedAsset>::TIterator It = TrackedAssets.CreateIterator(); It; ++It)
	{
		FTrackedAsset& Tracked = It.Value();
		if (Tracked.LastComponentLookupTime >= 0.0 && Now - Tracked.LastComponentLookupTime < Overlay::ComponentLookupSeconds)
		{
			continue;
		}
		Tracked.LastComponentLookupTime = Now;

		const UStreamableRenderAsset* Asset = Tracked.Asset.Get();
		if (!Asset)
		{
			continue;
		}

		Components.Reset();
		StreamingManager.GetAssetComponents(Asset, Components);
		const bool bNumbered = bMiniMap && AssetNumbers.Contains(It.Key());
		bool bAnyInRange = false;
		UPrimitiveComponent* NearestOutOfRange = nullptr;
		double NearestDistanceSquared = TNumericLimits<double>::Max();
		for (const IPrimitiveComponent* ComponentInterface : Components)
		{
			// The streamer hands out const interfaces. The overlay only reads the component, but GetUsedTextures is not const.
			UPrimitiveComponent* Component = const_cast<UPrimitiveComponent*>(ComponentInterface->GetUObject<UPrimitiveComponent>());
			if (!Component || Component->IsTemplate() || !Component->IsRegistered())
			{
				continue;
			}
			if (!Component->WasRecentlyRendered(0.5f) && !(bMiniMap && Component->ShouldRender() && IsInMiniMapRange(Component->Bounds)))
			{
				if (bNumbered && Component->ShouldRender())
				{
					for (const FVector& ViewLocation : MiniMapViews)
					{
						const double DistanceSquared = FVector2D(Component->Bounds.Origin - ViewLocation).SizeSquared();
						if (DistanceSquared < NearestDistanceSquared)
						{
							NearestDistanceSquared = DistanceSquared;
							NearestOutOfRange = Component;
						}
					}
				}
				continue;
			}
			AddOverlayComponent(*Component, Now);
			bAnyInRange = true;
		}
		if (!bAnyInRange && NearestOutOfRange)
		{
			AddOverlayComponent(*NearestOutOfRange, Now);
			if (FOverlayComponent* Entry = OverlayComponents.Find(FObjectKey(NearestOutOfRange)))
			{
				Entry->bMiniMapEdge = true;
			}
		}
	}
}

void FIoStoreOnDemandStreamingVisualizer::AddOverlayComponent(UPrimitiveComponent& Component, double Now)
{
	const FObjectKey Key(&Component);
	// A component's assets are gathered once, so a material change while it stays tracked is not seen.
	if (!OverlayComponents.Contains(Key))
	{
		FOverlayComponent& Entry = OverlayComponents.Add(Key);
		Entry.Component = &Component;
		Entry.LastRenderedTime = Now;
		PendingAssetGather.Add(Key);
	}
}

void FIoStoreOnDemandStreamingVisualizer::GatherComponentAssets()
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, GatherComponentAssets);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_GatherComponentAssets);

	using namespace StreamingVisualizer;

	const int32 NumToGather = FMath::Min(PendingAssetGather.Num(), Overlay::MaxGathersPerFrame);

	TArray<UTexture*> Textures;
	for (int32 GatherIndex = 0; GatherIndex < NumToGather; ++GatherIndex)
	{
		FOverlayComponent* Entry = OverlayComponents.Find(PendingAssetGather[GatherIndex]);
		UPrimitiveComponent* Component = Entry ? Entry->Component.Get() : nullptr;
		if (!Component)
		{
			continue;
		}

		Textures.Reset();
		Component->GetUsedTextures(Textures, GetCurrentMaterialQualityLevelChecked());
		for (UTexture* Texture : Textures)
		{
			if (Texture && Texture->IsStreamable())
			{
				Entry->Assets.Add(Texture);
			}
		}

		UStreamableRenderAsset* MeshAsset = Overlay::GetComponentMesh(*Component);
		if (MeshAsset && MeshAsset->IsStreamable())
		{
			Entry->Assets.Add(MeshAsset);
		}

		for (const TWeakObjectPtr<UStreamableRenderAsset>& WeakAsset : Entry->Assets)
		{
			const FObjectKey AssetKey(WeakAsset.Get());
			Entry->AssetKeys.AddUnique(AssetKey);
			ComponentsByAsset.FindOrAdd(AssetKey).AddUnique(PendingAssetGather[GatherIndex]);
		}

		// Bounds in component space. Skinned meshes that include their location in their bounds take it from the transform
		// passed in, so identity adds nothing.
		Entry->LocalBounds = Component->CalcBounds(FTransform::Identity).GetBox();
		Entry->bAssetsGathered = true;
	}

	PendingAssetGather.RemoveAt(0, NumToGather, EAllowShrinking::No);
}

void FIoStoreOnDemandStreamingVisualizer::UpdateOverlayComponents(double Now)
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, UpdateOverlayComponents);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_UpdateOverlayComponents);

	using namespace StreamingVisualizer;

	AssetColorCache.Reset();
	const bool bMiniMap = GIasStreamingVisualizerMiniMapShow && !MiniMapViews.IsEmpty();
	++OverlayUpdateSerial;

	// Every color but Resident comes from a tracked asset, so only the components of tracked assets, and those still colored
	// from one, can change color. The rest are only checked for expiry by the sweep below.
	ActiveOverlayComponents.Reset();
	for (const FObjectKey& Key : ColoredComponents)
	{
		ActiveOverlayComponents.Add(Key);
	}
	for (TMap<FObjectKey, FTrackedAsset>::TConstIterator It = TrackedAssets.CreateConstIterator(); It; ++It)
	{
		if (const TArray<FObjectKey, TInlineAllocator<4>>* Components = ComponentsByAsset.Find(It.Key()))
		{
			ActiveOverlayComponents.Append(*Components);
		}
	}

	for (const FObjectKey& Key : ActiveOverlayComponents)
	{
		FOverlayComponent* Entry = OverlayComponents.Find(Key);
		if (!Entry || Entry->UpdateSerial == OverlayUpdateSerial)
		{
			continue;
		}
		Entry->UpdateSerial = OverlayUpdateSerial;

		if (!UpdateOverlayVisibility(*Entry, Now, bMiniMap))
		{
			RemoveOverlayComponent(Key);
			continue;
		}

		Entry->Color = Overlay::EColor::Resident;
		Entry->PulseAge = -1.0f;
		Entry->LabelAsset.Reset();
		// Nothing draws a component that is neither rendered nor on the minimap, so it stays Resident until it is.
		if (Entry->bVisible || Entry->bOnMiniMap)
		{
			UpdateOverlayColor(*Entry, Now);
		}

		if (Entry->Color != Overlay::EColor::Resident)
		{
			ColoredComponents.Add(Key);
		}
		else
		{
			ColoredComponents.Remove(Key);
		}
	}

	if (OverlaySweepCursor >= OverlaySweepKeys.Num())
	{
		OverlayComponents.GenerateKeyArray(OverlaySweepKeys);
		OverlaySweepCursor = 0;
	}
	const int32 SweepEnd = FMath::Min(OverlaySweepKeys.Num(), OverlaySweepCursor + Overlay::SweepPerFrame);
	for (; OverlaySweepCursor < SweepEnd; ++OverlaySweepCursor)
	{
		const FObjectKey Key = OverlaySweepKeys[OverlaySweepCursor];
		FOverlayComponent* Entry = OverlayComponents.Find(Key);
		if (Entry && Entry->UpdateSerial != OverlayUpdateSerial && !UpdateOverlayVisibility(*Entry, Now, bMiniMap))
		{
			RemoveOverlayComponent(Key);
		}
	}
}

bool FIoStoreOnDemandStreamingVisualizer::UpdateOverlayVisibility(FOverlayComponent& Entry, double Now, bool bMiniMap)
{
	using namespace StreamingVisualizer;

	const UPrimitiveComponent* Component = Entry.Component.Get();
	if (!Component || !Component->IsRegistered())
	{
		return false;
	}

	// Components the minimap covers keep their color up to date even when not rendered, so it can show what streams
	// behind the camera. bVisible stays render-only, so the world overlay is unaffected.
	Entry.bVisible = Component->WasRecentlyRendered(0.1f);
	const bool bDockedDownload = Entry.bMiniMapEdge && Entry.AssetKeys.ContainsByPredicate([this](const FObjectKey& AssetKey)
	{
		return AssetNumbers.Contains(AssetKey);
	});
	Entry.bOnMiniMap = bMiniMap && Component->ShouldRender() && (bDockedDownload || IsInMiniMapRange(Component->Bounds));
	if (!Entry.bVisible && !Entry.bOnMiniMap)
	{
		return Now - Entry.LastRenderedTime <= Overlay::ComponentTimeoutSeconds;
	}
	Entry.LastRenderedTime = Now;
	return true;
}

void FIoStoreOnDemandStreamingVisualizer::RemoveOverlayComponent(const FObjectKey& Key)
{
	const FOverlayComponent* Entry = OverlayComponents.Find(Key);
	if (!Entry)
	{
		return;
	}

	for (const FObjectKey& AssetKey : Entry->AssetKeys)
	{
		if (TArray<FObjectKey, TInlineAllocator<4>>* Components = ComponentsByAsset.Find(AssetKey))
		{
			Components->RemoveSingleSwap(Key, EAllowShrinking::No);
			if (Components->IsEmpty())
			{
				ComponentsByAsset.Remove(AssetKey);
			}
		}
	}
	ColoredComponents.Remove(Key);
	OverlayComponents.Remove(Key);
	// A component found again gets a new id and comp record, as its mesh or materials may have changed meanwhile.
	DumpComponentIds.Remove(Key);
	DumpComponentStates.Remove(Key);
}

void FIoStoreOnDemandStreamingVisualizer::UpdateOverlayColor(FOverlayComponent& Entry, double Now)
{
	using namespace StreamingVisualizer;

	// Components the filter hides stay Resident, which the labels and minimap skip.
	if (!PassesFilter(Entry))
	{
		return;
	}

	for (const TWeakObjectPtr<UStreamableRenderAsset>& WeakAsset : Entry.Assets)
	{
		UStreamableRenderAsset* Asset = WeakAsset.Get();
		if (!Asset)
		{
			continue;
		}

		FCachedAssetColor* Cached = AssetColorCache.Find(Asset);
		if (!Cached)
		{
			Cached = &AssetColorCache.Add(Asset);
			Cached->Color = GetAssetColor(*Asset, Now, Cached->PulseAge);
		}
		const Overlay::EColor Color = Cached->Color;
		const float PulseAge = Cached->PulseAge;
		if (!Overlay::IsColorShown(Color))
		{
			continue;
		}
		const bool bNewerPulse = Color == Entry.Color && PulseAge >= 0.0f && (Entry.PulseAge < 0.0f || PulseAge < Entry.PulseAge);
		if (Color > Entry.Color || bNewerPulse)
		{
			Entry.Color = Color;
			Entry.PulseAge = PulseAge;
			Entry.LabelAsset = Asset;
		}
	}
}

void FIoStoreOnDemandStreamingVisualizer::UpdateFilter()
{
	HudFilterMatches.Reset();
	if (GIasStreamingVisualizerFilter.Equals(AppliedFilter, ESearchCase::CaseSensitive))
	{
		return;
	}
	AppliedFilter = GIasStreamingVisualizerFilter;
	// Not commas, which -ExecCmds and -DPCVars split on.
	AppliedFilter.ParseIntoArray(FilterFragments, TEXT("+"), true);
	for (FString& Fragment : FilterFragments)
	{
		Fragment.TrimStartAndEndInline();
	}
	FilterFragments.RemoveAll([](const FString& Fragment)
	{
		return Fragment.IsEmpty();
	});
	++FilterSerial;
	AssetFilterMatches.Reset();
}

bool FIoStoreOnDemandStreamingVisualizer::MatchesFilter(const FString& Name) const
{
	return FilterFragments.ContainsByPredicate([&Name](const FString& Fragment)
	{
		return Name.Contains(Fragment, ESearchCase::IgnoreCase);
	});
}

bool FIoStoreOnDemandStreamingVisualizer::AssetPathMatchesFilter(const UStreamableRenderAsset& Asset)
{
	const FObjectKey Key(&Asset);
	if (const bool* bCachedMatch = AssetFilterMatches.Find(Key))
	{
		return *bCachedMatch;
	}
	const bool bMatches = MatchesFilter(Asset.GetPathName());
	// Entries for unloaded assets are not removed, so the cache is emptied once it is large rather than grow all session.
	if (AssetFilterMatches.Num() >= MaxAssetFilterMatches)
	{
		AssetFilterMatches.Reset();
	}
	AssetFilterMatches.Add(Key, bMatches);
	return bMatches;
}

bool FIoStoreOnDemandStreamingVisualizer::PassesFilter(FOverlayComponent& Entry)
{
	if (FilterFragments.IsEmpty())
	{
		return true;
	}
	// Decided once the assets are gathered, since one of them may be what matches.
	if (!Entry.bAssetsGathered)
	{
		return false;
	}
	if (Entry.FilterSerial != FilterSerial)
	{
		const UPrimitiveComponent* Component = Entry.Component.Get();
		const AActor* Owner = Component ? Component->GetOwner() : nullptr;
		bool bPasses = Owner && (MatchesFilter(Owner->GetName()) || MatchesFilter(Owner->GetClass()->GetPathName()));
		// Assets only holds streamable assets, and the mesh can be named in the filter even when it does not stream.
		const UStreamableRenderAsset* MeshAsset = Component ? StreamingVisualizer::Overlay::GetComponentMesh(*Component) : nullptr;
		bPasses = bPasses || (MeshAsset && AssetPathMatchesFilter(*MeshAsset));
		for (int32 AssetIndex = 0; !bPasses && AssetIndex < Entry.Assets.Num(); ++AssetIndex)
		{
			const UStreamableRenderAsset* Asset = Entry.Assets[AssetIndex].Get();
			bPasses = Asset && AssetPathMatchesFilter(*Asset);
		}
		Entry.bPassesFilter = bPasses;
		Entry.FilterSerial = FilterSerial;
	}
	return Entry.bPassesFilter;
}

bool FIoStoreOnDemandStreamingVisualizer::PassesFilter(const FObjectKey& AssetKey)
{
	if (FilterFragments.IsEmpty())
	{
		return true;
	}
	if (const bool* bCachedPass = HudFilterMatches.Find(AssetKey))
	{
		return *bCachedPass;
	}
	bool bPasses = false;
	if (const UStreamableRenderAsset* Asset = Cast<UStreamableRenderAsset>(AssetKey.ResolveObjectPtr()))
	{
		// ComponentsByAsset is only filled while the labels or minimap are shown, so otherwise only the asset's own path counts.
		const TArray<FObjectKey, TInlineAllocator<4>>* Components = ComponentsByAsset.Find(AssetKey);
		bPasses = AssetPathMatchesFilter(*Asset) || (Components && Components->ContainsByPredicate([this](const FObjectKey& ComponentKey)
		{
			FOverlayComponent* Entry = OverlayComponents.Find(ComponentKey);
			return Entry && Entry->Component.IsValid() && PassesFilter(*Entry);
		}));
	}
	HudFilterMatches.Add(AssetKey, bPasses);
	return bPasses;
}

StreamingVisualizer::Overlay::EColor FIoStoreOnDemandStreamingVisualizer::GetAssetColor(UStreamableRenderAsset& Asset, double Now, float& OutPulseAge)
{
	using namespace StreamingVisualizer;

	OutPulseAge = -1.0f;

	const FTrackedAsset* Tracked = TrackedAssets.Find(FObjectKey(&Asset));
	if (!Tracked)
	{
		return Overlay::EColor::Resident;
	}

	Overlay::EColor ArrivalColor = Overlay::EColor::Resident;
	double ArrivalAge = 0.0;
	if (Tracked->LastArrivalSource != EArrivalSource::None)
	{
		ArrivalAge = Now - Tracked->LastArrivalTime;
		switch (Tracked->LastArrivalSource)
		{
		case EArrivalSource::IasHttp:
			ArrivalColor = Overlay::EColor::ArrivedIasHttp;
			break;
		case EArrivalSource::IasCache:
			ArrivalColor = Overlay::EColor::ArrivedIasCache;
			break;
		default:
			break;
		}
	}

	if (Tracked->LastCancelTime >= 0.0 && Now - Tracked->LastCancelTime < CancelFlashSeconds
		&& (ArrivalColor == Overlay::EColor::Resident || Tracked->LastCancelTime >= Tracked->LastArrivalTime))
	{
		OutPulseAge = float(Now - Tracked->LastCancelTime);
		return Overlay::EColor::Canceled;
	}

	// The flash wins over everything so an arrival is always seen, for at least MinFlashFrames even at a low frame rate.
	if (ArrivalColor != Overlay::EColor::Resident && IsArrivalFlashing(*Tracked, Now))
	{
		OutPulseAge = ArrivalAge < ArrivalFlashSeconds ? float(ArrivalAge) : 0.0f;
		return ArrivalColor;
	}

	if (Tracked->SendingIasRequests > 0)
	{
		return Overlay::EColor::DownloadingIas;
	}
	if (Tracked->PendingIasRequests > 0)
	{
		return Overlay::EColor::QueuedIas;
	}
	return Overlay::EColor::Resident;
}

void FIoStoreOnDemandStreamingVisualizer::GetOverlayWorldCorners(const FOverlayComponent& Entry, const UPrimitiveComponent& Component, FVector (&OutCorners)[8])
{
	// Component-space bounds follow the component's rotation, so the box reads as the object. Fall back to the
	// world-space bounds until the local ones have been gathered.
	const bool bUseLocalBounds = Entry.LocalBounds.IsValid != 0;
	const FBox Bounds = bUseLocalBounds ? Entry.LocalBounds : Component.Bounds.GetBox();
	const FTransform& Transform = bUseLocalBounds ? Component.GetComponentTransform() : FTransform::Identity;
	for (int32 CornerIndex = 0; CornerIndex < 8; ++CornerIndex)
	{
		const FVector LocalCorner(
			(CornerIndex & 1) ? Bounds.Max.X : Bounds.Min.X,
			(CornerIndex & 2) ? Bounds.Max.Y : Bounds.Min.Y,
			(CornerIndex & 4) ? Bounds.Max.Z : Bounds.Min.Z);
		OutCorners[CornerIndex] = Transform.TransformPosition(LocalCorner);
	}
}

////////////////////////////////////////////////////////////////////////////////
// Labels: one per asset, with lines to its meshes, drawn over the scene.

namespace StreamingVisualizer::Labels
{

/** Most labels drawn per frame, most interesting first. */
static constexpr int32 MaxLabels = 48;

/** Most meshes a label draws a line to: its nearest one, and others of the same asset close to it on screen. */
static constexpr int32 MaxLinesPerLabel = 4;

/** How close on screen, in pixels, other meshes must be to a label's nearest one to get a line too. */
static constexpr double LineClusterRadius = 150.0;

/** A mesh whose bounds radius is more than this fraction of its distance surrounds the view, so it gets no line. */
static constexpr double SurroundingBoundsFraction = 0.5;

/** How far above its meshes a label sits, in pixels. */
static constexpr double LabelRaise = 40.0;

/** Places a label tries, either side of its first one, before it is left out. */
static constexpr int32 MaxLabelPlacementAttempts = 9;

/** Length of the line out of a docked label towards its meshes, in pixels. */
static constexpr double DockedPointerLength = 10.0;

} // namespace StreamingVisualizer::Labels

void FIoStoreOnDemandStreamingVisualizer::DrawLabels(UCanvas* Canvas, double Now)
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, DrawLabels);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_DrawLabels);

	using namespace StreamingVisualizer;

	NumLabelsDrawn = 0;
	if (!GIasStreamingVisualizerLabelsShow || !Canvas->SceneView)
	{
		return;
	}

	const FSceneView& View = *Canvas->SceneView;
	const UWorld* ViewWorld = View.Family && View.Family->Scene ? View.Family->Scene->GetWorld() : nullptr;
	const FMatrix& TranslatedViewMatrix = View.ViewMatrices.GetTranslatedViewMatrix();
	const FVector PreViewTranslation = View.ViewMatrices.GetPreViewTranslation();
	const FVector ViewOrigin = View.ViewMatrices.GetViewOrigin();
	const FVector2D ScreenSize(Canvas->ClipX, Canvas->ClipY);
	const FVector2D ScreenCenter = ScreenSize * 0.5;

	struct FAnchor
	{
		FVector2D Position;
		double DistanceSquared = 0.0;
		/** The mesh surrounds the view (landscape, say), so its origin says little about where it is. */
		bool bSurrounding = false;
	};
	struct FAssetLabel
	{
		const UStreamableRenderAsset* Asset = nullptr;
		Overlay::EColor Color = Overlay::EColor::Resident;
		TArray<FAnchor, TInlineAllocator<8>> Anchors;
		/** Sum of the screen directions towards the meshes that are off screen or behind the view. */
		FVector2D OffScreenDirection = FVector2D::ZeroVector;
		int32 NumMeshes = 0;
		double NearestDistanceSquared = TNumericLimits<double>::Max();
	};
	TArray<FAssetLabel> Labels;
	TMap<const UStreamableRenderAsset*, int32> LabelIndexByAsset;

	for (const FObjectKey& Key : ColoredComponents)
	{
		const FOverlayComponent* EntryPtr = OverlayComponents.Find(Key);
		if (!EntryPtr)
		{
			continue;
		}
		const FOverlayComponent& Entry = *EntryPtr;
		const UPrimitiveComponent* Component = Entry.Component.Get();
		const UStreamableRenderAsset* Asset = Entry.LabelAsset.Get();
		if (!Component || !Asset || (!Entry.bVisible && !Entry.bOnMiniMap) || Entry.Color == Overlay::EColor::Resident
			|| (ViewWorld && Component->GetWorld() != ViewWorld))
		{
			continue;
		}

		int32& LabelIndex = LabelIndexByAsset.FindOrAdd(Asset, INDEX_NONE);
		if (LabelIndex == INDEX_NONE)
		{
			LabelIndex = Labels.Num();
			Labels.AddDefaulted_GetRef().Asset = Asset;
		}
		FAssetLabel& Label = Labels[LabelIndex];
		Label.Color = FMath::Max(Label.Color, Entry.Color);
		++Label.NumMeshes;

		const FVector Origin = Component->Bounds.Origin;
		const double DistanceSquared = FVector::DistSquared(Origin, ViewOrigin);
		Label.NearestDistanceSquared = FMath::Min(Label.NearestDistanceSquared, DistanceSquared);
		const FVector Projected = Canvas->Project(Origin);
		const bool bOnScreen = Projected.Z > 0.0 && Projected.X >= 0.0 && Projected.Y >= 0.0 && Projected.X <= ScreenSize.X && Projected.Y <= ScreenSize.Y;
		if (bOnScreen)
		{
			const double Radius = Component->Bounds.SphereRadius;
			Label.Anchors.Add({ FVector2D(Projected.X, Projected.Y), DistanceSquared,
				Radius * Radius > DistanceSquared * Labels::SurroundingBoundsFraction * Labels::SurroundingBoundsFraction });
		}
		else
		{
			// View space is x right, y up, z forward, so x and y give the way to the mesh even when it is behind the view.
			const FVector4 ViewSpace = TranslatedViewMatrix.TransformPosition(Origin + PreViewTranslation);
			Label.OffScreenDirection += FVector2D(ViewSpace.X, -ViewSpace.Y).GetSafeNormal();
		}
	}

	// The most interesting state first, then downloads by lane, then the nearest, so they get the best places.
	Labels.Sort([this](const FAssetLabel& A, const FAssetLabel& B)
	{
		if (A.Color != B.Color)
		{
			return A.Color > B.Color;
		}
		const int32* NumberA = AssetNumbers.Find(FObjectKey(A.Asset));
		const int32* NumberB = AssetNumbers.Find(FObjectKey(B.Asset));
		if ((NumberA != nullptr) != (NumberB != nullptr))
		{
			return NumberA != nullptr;
		}
		if (NumberA && *NumberA != *NumberB)
		{
			return *NumberA < *NumberB;
		}
		return A.NearestDistanceSquared < B.NearestDistanceSquared;
	});

	const UFont* Font = GEngine->GetSmallFont();
	const double Padding = 3.0;
	const double Margin = 8.0;
	const double LineHeight = Font->GetMaxCharHeight();
	const FLinearColor BackgroundColor(0.0f, 0.0f, 0.05f, 0.75f);
	TArray<FBox2D, TInlineAllocator<64>> PlacedBoxes;
	// The HUD panel and minimap are drawn over the labels, so labels keep clear of where they were last frame.
	TArray<FBox2D, TInlineAllocator<2>> ReservedBoxes;
	for (const FBox2D& Reserved : { LastHudBox, LastMiniMapBox })
	{
		if (Reserved.bIsValid)
		{
			ReservedBoxes.Add(Reserved.ExpandBy(4.0));
		}
	}
	int32 NumDrawn = 0;
	for (const FAssetLabel& Label : Labels)
	{
		if (NumDrawn >= Labels::MaxLabels)
		{
			break;
		}

		FString Text = Label.Asset->GetName();
		if (const int32* Number = AssetNumbers.Find(FObjectKey(Label.Asset)))
		{
			Text = FString::Printf(TEXT("[%d] %s"), *Number, *Text);
		}
		if (Label.NumMeshes > 1)
		{
			Text += FString::Printf(TEXT(" x%d"), Label.NumMeshes);
		}
		const FVector2D Size(GetSmallFontTextWidth(Canvas, Text) + 2.0 * Padding, LineHeight + 2.0 * Padding);
		const FVector2D MinPosition(Margin);
		const FVector2D MaxPosition = FVector2D::Max(MinPosition, ScreenSize - Size - FVector2D(Margin));

		// A label for meshes on screen sits above them. One for meshes only off screen is docked where the way to them
		// meets the screen edge.
		const bool bDocked = Label.Anchors.IsEmpty();
		FVector2D Direction = FVector2D::ZeroVector;
		FVector2D Position;
		// Lines go to the nearest mesh and the others of the asset close to it on screen. Many instances, or meshes
		// that surround the view, would otherwise send lines in every direction.
		TArray<FVector2D, TInlineAllocator<Labels::MaxLinesPerLabel>> LineEnds;
		FVector2D LabelTarget = FVector2D::ZeroVector;
		if (!bDocked)
		{
			const FAnchor* Nearest = &Label.Anchors[0];
			for (const FAnchor& Anchor : Label.Anchors)
			{
				if (Anchor.DistanceSquared < Nearest->DistanceSquared)
				{
					Nearest = &Anchor;
				}
			}
			LabelTarget = Nearest->Position;
			for (const FAnchor& Anchor : Label.Anchors)
			{
				if (!Anchor.bSurrounding && LineEnds.Num() < Labels::MaxLinesPerLabel
					&& FVector2D::DistSquared(Anchor.Position, LabelTarget) <= Labels::LineClusterRadius * Labels::LineClusterRadius)
				{
					LineEnds.Add(Anchor.Position);
				}
			}
			Position = LabelTarget - FVector2D(Size.X * 0.5, Size.Y + Labels::LabelRaise);
		}
		else
		{
			Direction = Label.OffScreenDirection.GetSafeNormal();
			if (Direction.IsNearlyZero())
			{
				Direction = FVector2D(0.0, 1.0);
			}
			const FVector2D HalfExtent = ScreenCenter - Size * 0.5 - FVector2D(Margin);
			const double ToEdgeX = FMath::Abs(Direction.X) > UE_KINDA_SMALL_NUMBER ? HalfExtent.X / FMath::Abs(Direction.X) : TNumericLimits<double>::Max();
			const double ToEdgeY = FMath::Abs(Direction.Y) > UE_KINDA_SMALL_NUMBER ? HalfExtent.Y / FMath::Abs(Direction.Y) : TNumericLimits<double>::Max();
			Position = ScreenCenter + Direction * FMath::Min(ToEdgeX, ToEdgeY) - Size * 0.5;
		}

		// Labels that would overlap one already placed move aside: along the edge when docked, otherwise upwards.
		const bool bSlideAcross = bDocked && FMath::Abs(Direction.Y) > FMath::Abs(Direction.X);
		const FVector2D Step = bSlideAcross ? FVector2D(Size.X + 4.0, 0.0) : FVector2D(0.0, -(Size.Y + 2.0));
		FBox2D LabelBox(ForceInit);
		bool bPlaced = false;
		for (int32 Attempt = 0; Attempt < Labels::MaxLabelPlacementAttempts && !bPlaced; ++Attempt)
		{
			// Alternate either side of the first place, further each time.
			const double Offset = double((Attempt + 1) / 2) * (Attempt % 2 == 1 ? 1.0 : -1.0);
			FVector2D Candidate = FVector2D::Max(MinPosition, FVector2D::Min(MaxPosition, Position + Step * Offset));
			// A label landing on the HUD or minimap moves out of its way. A docked label moves along its screen edge to the
			// nearer end of the area, so it slides rather than jumps as the view turns. Others move beside it, towards the
			// middle of the screen.
			for (const FBox2D& Reserved : ReservedBoxes)
			{
				if (!Reserved.Intersect(FBox2D(Candidate, Candidate + Size)))
				{
					continue;
				}
				const FVector2D LabelCenter = Candidate + Size * 0.5;
				// One pixel clear, as FBox2D::Intersect counts touching edges as overlapping.
				if (bDocked && !bSlideAcross)
				{
					Candidate.Y = LabelCenter.Y < Reserved.GetCenter().Y ? Reserved.Min.Y - Size.Y - 1.0 : Reserved.Max.Y + 1.0;
				}
				else if (bDocked)
				{
					Candidate.X = LabelCenter.X < Reserved.GetCenter().X ? Reserved.Min.X - Size.X - 1.0 : Reserved.Max.X + 1.0;
				}
				else
				{
					Candidate.X = Reserved.GetCenter().X < ScreenCenter.X ? Reserved.Max.X + 1.0 : Reserved.Min.X - Size.X - 1.0;
				}
				Candidate = FVector2D::Max(MinPosition, FVector2D::Min(MaxPosition, Candidate));
			}
			LabelBox = FBox2D(Candidate, Candidate + Size);
			auto Overlaps = [&LabelBox](const FBox2D& Other) { return Other.Intersect(LabelBox); };
			bPlaced = !PlacedBoxes.ContainsByPredicate(Overlaps) && !ReservedBoxes.ContainsByPredicate(Overlaps);
		}
		if (!bPlaced)
		{
			continue;
		}
		PlacedBoxes.Add(LabelBox);
		++NumDrawn;

		FLinearColor Color = Overlay::GetColor(Label.Color);
		Color.A = 1.0f;
		for (const FVector2D& Anchor : LineEnds)
		{
			// From the nearest point of the label, so lines do not cross its text.
			const FVector2D Start(FMath::Clamp(Anchor.X, LabelBox.Min.X, LabelBox.Max.X), FMath::Clamp(Anchor.Y, LabelBox.Min.Y, LabelBox.Max.Y));
			FCanvasLineItem Line(Start, Anchor);
			Line.LineThickness = 1.5f;
			Line.SetColor(Color);
			Canvas->DrawItem(Line);
			FCanvasTileItem Dot(Anchor - FVector2D(2.0), FVector2D(4.0), Color);
			Canvas->DrawItem(Dot);
		}
		if (bDocked)
		{
			// A short line out of the label towards the screen edge, pointing the way to the meshes.
			const FVector2D Center = LabelBox.GetCenter();
			const FVector2D HalfSize = LabelBox.GetExtent();
			const double ToBoxEdge = FMath::Min(
				FMath::Abs(Direction.X) > UE_KINDA_SMALL_NUMBER ? HalfSize.X / FMath::Abs(Direction.X) : TNumericLimits<double>::Max(),
				FMath::Abs(Direction.Y) > UE_KINDA_SMALL_NUMBER ? HalfSize.Y / FMath::Abs(Direction.Y) : TNumericLimits<double>::Max());
			const FVector2D Start = Center + Direction * ToBoxEdge;
			FCanvasLineItem Line(Start, Start + Direction * Labels::DockedPointerLength);
			Line.LineThickness = 2.0f;
			Line.SetColor(Color);
			Canvas->DrawItem(Line);
		}

		FCanvasTileItem Background(LabelBox.Min, LabelBox.GetSize(), BackgroundColor);
		Background.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(Background);
		DrawCanvasText(Canvas, Font, Text, LabelBox.Min + FVector2D(Padding), Color, /*bShadow*/ false);
	}

	NumLabelsDrawn = NumDrawn;
	CSV_CUSTOM_STAT(IasVisualizer, Labels, NumDrawn, ECsvCustomStatOp::Set);
}

float FIoStoreOnDemandStreamingVisualizer::GetSmallFontTextWidth(UCanvas* Canvas, const FString& Text)
{
	const UFont* Font = GEngine->GetSmallFont();
	float Width = 0.0f;
	for (TCHAR Character : Text)
	{
		float* CharacterWidth = SmallFontCharacterWidths.Find(Character);
		if (!CharacterWidth)
		{
			float TextWidth = 0.0f;
			float TextHeight = 0.0f;
			Canvas->TextSize(Font, FString::ConstructFromPtrSize(&Character, 1), TextWidth, TextHeight);
			CharacterWidth = &SmallFontCharacterWidths.Add(Character, TextWidth);
		}
		Width += *CharacterWidth;
	}
	return Width;
}

////////////////////////////////////////////////////////////////////////////////
// Minimap: a top-down map of the meshes around each view.

namespace StreamingVisualizer::MiniMap
{

/** Distance from the view to the edge of the minimap, in meters. */
static constexpr double RangeMeters = 100.0;

/** Clips a convex polygon to a rectangle (Sutherland-Hodgman). Returns the number of points written to OutPoints. */
static int32 ClipPolygonToRect(const FVector2D* Points, int32 NumPoints, const FVector2D& RectMin, const FVector2D& RectMax, FVector2D (&OutPoints)[24])
{
	FVector2D Buffers[2][24];
	int32 NumIn = FMath::Min(NumPoints, 16);
	FMemory::Memcpy(Buffers[0], Points, NumIn * sizeof(FVector2D));
	int32 Current = 0;
	for (int32 Edge = 0; Edge < 4 && NumIn > 0; ++Edge)
	{
		const int32 Axis = Edge & 1;
		const bool bMinEdge = Edge < 2;
		const double Limit = bMinEdge ? RectMin[Axis] : RectMax[Axis];
		auto IsInside = [Axis, bMinEdge, Limit](const FVector2D& Point)
		{
			return bMinEdge ? Point[Axis] >= Limit : Point[Axis] <= Limit;
		};

		const FVector2D* In = Buffers[Current];
		FVector2D* Out = Buffers[Current ^ 1];
		int32 NumOut = 0;
		for (int32 PointIndex = 0; PointIndex < NumIn && NumOut + 2 <= 24; ++PointIndex)
		{
			const FVector2D& A = In[PointIndex];
			const FVector2D& B = In[(PointIndex + 1) % NumIn];
			const bool bInsideA = IsInside(A);
			const bool bInsideB = IsInside(B);
			if (bInsideA)
			{
				Out[NumOut++] = A;
			}
			if (bInsideA != bInsideB)
			{
				const double Alpha = (Limit - A[Axis]) / (B[Axis] - A[Axis]);
				Out[NumOut++] = A + (B - A) * Alpha;
			}
		}
		NumIn = NumOut;
		Current ^= 1;
	}
	FMemory::Memcpy(OutPoints, Buffers[Current], NumIn * sizeof(FVector2D));
	return NumIn;
}

} // namespace StreamingVisualizer::MiniMap

bool FIoStoreOnDemandStreamingVisualizer::IsInMiniMapRange(const FBoxSphereBounds& Bounds) const
{
	using namespace StreamingVisualizer;

	// The map is a square that turns with the view, so its corners reach the range times root two.
	const double Reach = MiniMap::RangeMeters * 100.0 * FMath::Sqrt(2.0);
	const FVector2D Origin(Bounds.Origin.X, Bounds.Origin.Y);
	const double Radius = FVector2D(Bounds.BoxExtent.X, Bounds.BoxExtent.Y).Size();
	for (const FVector& ViewLocation : MiniMapViews)
	{
		if (FVector2D::Distance(Origin, FVector2D(ViewLocation.X, ViewLocation.Y)) - Radius <= Reach)
		{
			return true;
		}
	}
	return false;
}

void FIoStoreOnDemandStreamingVisualizer::DrawMiniMap(UCanvas* Canvas, double Now)
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, DrawMiniMap);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_DrawMiniMap);

	using namespace StreamingVisualizer;

	LastMiniMapBox = FBox2D(ForceInit);
	if (!GIasStreamingVisualizerMiniMapShow || !Canvas->SceneView)
	{
		return;
	}

	// Each split screen view draws its own map, centered on its own view.
	const FSceneView& View = *Canvas->SceneView;
	const FVector ViewOrigin = View.ViewMatrices.GetViewOrigin();
	if (MiniMapViewsThisFrame.Num() < 8)
	{
		MiniMapViewsThisFrame.Add(ViewOrigin);
	}

	// Right side, below 'stat unit' and the game's own map.
	const double MapSize = double(Canvas->ClipY) * 0.25;
	const FVector2D MapMin(double(Canvas->ClipX) * 0.98 - MapSize, double(Canvas->ClipY) * 0.43);
	const FVector2D MapMax = MapMin + FVector2D(MapSize);
	LastMiniMapBox = FBox2D(MapMin, MapMax);
	const FVector2D MapCenter = (MapMin + MapMax) * 0.5;
	const double MapArea = MapSize * MapSize;
	const double RangeMeters = MiniMap::RangeMeters;
	const double Scale = MapSize * 0.5 / (RangeMeters * 100.0);
	// Turned so the view faces up, taken from the view matrix the scene was rendered with. Looking straight down, the
	// top of the screen is the way the view faces.
	const FVector ViewDirection = View.GetViewDirection();
	const FVector ViewUp = View.GetViewUp();
	FVector2D Forward = FVector2D(ViewDirection.X, ViewDirection.Y).GetSafeNormal();
	if (Forward.IsNearlyZero())
	{
		Forward = FVector2D(ViewUp.X, ViewUp.Y).GetSafeNormal();
	}
	if (Forward.IsNearlyZero())
	{
		Forward = FVector2D(1.0, 0.0);
	}
	const FVector2D Right(-Forward.Y, Forward.X);
	const FVector2D ViewOrigin2D(ViewOrigin.X, ViewOrigin.Y);
	auto ToMap = [&MapCenter, &ViewOrigin2D, &Forward, &Right, Scale](const FVector2D& WorldPoint)
	{
		const FVector2D Relative = WorldPoint - ViewOrigin2D;
		return MapCenter + FVector2D(FVector2D::DotProduct(Relative, Right), -FVector2D::DotProduct(Relative, Forward)) * Scale;
	};

	FCanvasTileItem Background(MapMin, GWhiteTexture, FVector2D(MapSize), FLinearColor(0.0f, 0.0f, 0.0f, 0.65f));
	Background.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(Background);

	// The view: the edges of its field of view, meeting at the center. Dark magenta under the shapes, so it is not
	// mistaken for a queued outline.
	const FLinearColor ViewColor(0.4f, 0.0f, 0.4f, 1.0f);
	const double HalfFov = View.ViewMatrices.ComputeHalfFieldOfViewPerAxis().X;
	for (const double Side : { -1.0, 1.0 })
	{
		const FVector2D Edge(FMath::Sin(HalfFov) * Side, -FMath::Cos(HalfFov));
		FCanvasLineItem Line(MapCenter, MapCenter + Edge * MapSize * 0.45);
		Line.SetColor(ViewColor);
		Canvas->DrawItem(Line);
	}

	struct FMapShape
	{
		FVector2D Points[24];
		int32 NumPoints = 0;
		FVector2D Centroid;
		FVector2D BoundsMin;
		FVector2D BoundsMax;
		double Area = 0.0;
		const FOverlayComponent* Entry = nullptr;
		/** The component's key, so equal shapes sort the same way every frame. */
		FObjectKey Key;
		bool bPrimary = true;
		/** Too small to read as an outline, so its number is drawn instead when it has one. */
		bool bNumberOnly = false;
	};
	/** A numbered asset with nothing on the map, shown at the edge in its direction. */
	struct FDockedNumber
	{
		const FOverlayComponent* Entry = nullptr;
		FVector2D Direction;
		double Distance = 0.0;
	};
	const UWorld* ViewWorld = View.Family && View.Family->Scene ? View.Family->Scene->GetWorld() : nullptr;
	TArray<FMapShape> Shapes;
	TMap<const UStreamableRenderAsset*, FDockedNumber> DockedNumbers;
	for (const FObjectKey& Key : ColoredComponents)
	{
		const FOverlayComponent* EntryPtr = OverlayComponents.Find(Key);
		if (!EntryPtr)
		{
			continue;
		}
		const FOverlayComponent& Entry = *EntryPtr;
		const UPrimitiveComponent* Component = Entry.Component.Get();
		if (!Component || (!Entry.bVisible && !Entry.bOnMiniMap) || Entry.Color == Overlay::EColor::Resident
			|| (ViewWorld && Component->GetWorld() != ViewWorld))
		{
			continue;
		}

		FVector WorldCorners[8];
		GetOverlayWorldCorners(Entry, *Component, WorldCorners);
		FVector2D Hull[16];
		double MinZ = 0.0;
		const int32 NumHull = Overlay::ComputeFootprint(WorldCorners, Hull, MinZ);
		if (NumHull < 3)
		{
			continue;
		}
		FVector2D HullCenter = FVector2D::ZeroVector;
		for (int32 PointIndex = 0; PointIndex < NumHull; ++PointIndex)
		{
			Hull[PointIndex] = ToMap(Hull[PointIndex]);
			HullCenter += Hull[PointIndex] / double(NumHull);
		}

		FMapShape Shape;
		Shape.NumPoints = MiniMap::ClipPolygonToRect(Hull, NumHull, MapMin, MapMax, Shape.Points);
		if (Shape.NumPoints < 3)
		{
			const UStreamableRenderAsset* Asset = Entry.LabelAsset.Get();
			if (Asset && AssetNumbers.Contains(FObjectKey(Asset)))
			{
				const FVector2D Direction = HullCenter - MapCenter;
				const double Distance = Direction.Size();
				FDockedNumber* Docked = DockedNumbers.Find(Asset);
				if (!Docked || Distance < Docked->Distance)
				{
					DockedNumbers.Add(Asset, { &Entry, Direction, Distance });
				}
			}
			continue;
		}

		double SignedArea = 0.0;
		FVector2D Centroid = FVector2D::ZeroVector;
		Shape.BoundsMin = Shape.Points[0];
		Shape.BoundsMax = Shape.Points[0];
		for (int32 PointIndex = 0; PointIndex < Shape.NumPoints; ++PointIndex)
		{
			const FVector2D& A = Shape.Points[PointIndex];
			const FVector2D& B = Shape.Points[(PointIndex + 1) % Shape.NumPoints];
			const double Cross = A.X * B.Y - B.X * A.Y;
			SignedArea += Cross;
			Centroid += (A + B) * Cross;
			Shape.BoundsMin = FVector2D::Min(Shape.BoundsMin, A);
			Shape.BoundsMax = FVector2D::Max(Shape.BoundsMax, A);
		}
		SignedArea *= 0.5;
		Shape.Area = FMath::Abs(SignedArea);
		Shape.Centroid = FMath::Abs(SignedArea) > UE_KINDA_SMALL_NUMBER ? Centroid / (6.0 * SignedArea) : Shape.Points[0];
		// Sky domes and other meshes around the view would cover the whole map.
		if (Shape.Area > MapArea * 0.6)
		{
			continue;
		}
		Shape.Entry = &Entry;
		Shape.Key = Key;
		Shapes.Add(Shape);
	}

	// As on the overlay, the largest use of each asset is its primary shape, which pulses and carries its number.
	TMap<const UStreamableRenderAsset*, int32> PrimaryShapeByAsset;
	for (int32 ShapeIndex = 0; ShapeIndex < Shapes.Num(); ++ShapeIndex)
	{
		const UStreamableRenderAsset* Asset = Shapes[ShapeIndex].Entry->LabelAsset.Get();
		if (!Asset)
		{
			continue;
		}
		if (int32* PrimaryIndex = PrimaryShapeByAsset.Find(Asset))
		{
			if (Shapes[ShapeIndex].Area > Shapes[*PrimaryIndex].Area)
			{
				Shapes[*PrimaryIndex].bPrimary = false;
				*PrimaryIndex = ShapeIndex;
			}
			else
			{
				Shapes[ShapeIndex].bPrimary = false;
			}
		}
		else
		{
			PrimaryShapeByAsset.Add(Asset, ShapeIndex);
		}
	}

	// Only the first MaxShapes are drawn, so the order must not change from frame to frame when nothing has changed,
	// or a different set of shapes is cut each frame and they flicker. Queued shapes sort last, so they are the ones
	// cut, nearest the view first, then the component.
	Shapes.Sort([&MapCenter](const FMapShape& A, const FMapShape& B)
	{
		if (A.Entry->Color != B.Entry->Color)
		{
			return A.Entry->Color > B.Entry->Color;
		}
		// The primary shape carries the asset's number, so it must not be cut while another of its shapes is drawn.
		if (A.bPrimary != B.bPrimary)
		{
			return A.bPrimary;
		}
		const double DistanceA = FVector2D::DistSquared(A.Centroid, MapCenter);
		const double DistanceB = FVector2D::DistSquared(B.Centroid, MapCenter);
		if (DistanceA != DistanceB)
		{
			return DistanceA < DistanceB;
		}
		return A.Key < B.Key;
	});
	const int32 NumShapes = FMath::Min(Shapes.Num(), Overlay::MaxShapes);

	// Numbers are placed before anything is drawn, in priority order, skipping any that would overlap one already
	// placed. A shape too small to read as an outline shows only its number, if that number found room.
	struct FPlacedNumber
	{
		FString Text;
		FVector2D Position;
		FLinearColor Color;
		FBox2D Box;
	};
	TArray<FPlacedNumber, TInlineAllocator<64>> PlacedNumbers;
	const UFont* Font = GEngine->GetTinyFont();
	auto TryPlaceNumber = [this, Canvas, Font, &PlacedNumbers, &MapMin, &MapMax](const FOverlayComponent& Entry, const FVector2D& Center) -> FPlacedNumber*
	{
		const UStreamableRenderAsset* Asset = Entry.LabelAsset.Get();
		const int32* Number = Asset ? AssetNumbers.Find(FObjectKey(Asset)) : nullptr;
		if (!Number)
		{
			return nullptr;
		}
		FString Text = FString::FromInt(*Number);
		float TextWidth = 0.0f;
		float TextHeight = 0.0f;
		Canvas->TextSize(Font, Text, TextWidth, TextHeight);
		const FVector2D TextSize(TextWidth, TextHeight);
		const FVector2D TextMin = FVector2D::Max(MapMin, FVector2D::Min(Center - TextSize * 0.5, MapMax - TextSize));
		// Padding for the backing.
		const FBox2D TextBox(TextMin - FVector2D(2.0, 1.0), TextMin + TextSize + FVector2D(2.0, 1.0));
		if (PlacedNumbers.ContainsByPredicate([&TextBox](const FPlacedNumber& Placed) { return Placed.Box.Intersect(TextBox); }))
		{
			return nullptr;
		}
		// Steady and at full brightness, so they read against the pulsing shapes.
		FLinearColor Color = Overlay::GetColor(Entry.Color);
		Color.A = 1.0f;
		return &PlacedNumbers.Add_GetRef({ MoveTemp(Text), TextMin, Color, TextBox });
	};
	const double NumberOnlySize = 8.0;
	for (int32 ShapeIndex = 0; ShapeIndex < NumShapes; ++ShapeIndex)
	{
		FMapShape& Shape = Shapes[ShapeIndex];
		if (Shape.bPrimary && TryPlaceNumber(*Shape.Entry, Shape.Centroid))
		{
			const FVector2D Size = Shape.BoundsMax - Shape.BoundsMin;
			Shape.bNumberOnly = FMath::Max(Size.X, Size.Y) < NumberOnlySize;
		}
	}

	// Assets with nothing on the map sit on its edge, in the direction of their nearest use, with a tick pointing out.
	struct FEdgeTick
	{
		FVector2D Start;
		FVector2D End;
		FLinearColor Color;
	};
	TArray<FEdgeTick, TInlineAllocator<16>> EdgeTicks;
	const double HalfMapSize = MapSize * 0.5;
	for (const TPair<const UStreamableRenderAsset*, FDockedNumber>& Pair : DockedNumbers)
	{
		if (PrimaryShapeByAsset.Contains(Pair.Key) || Pair.Value.Distance < UE_KINDA_SMALL_NUMBER)
		{
			continue;
		}
		const FVector2D Direction = Pair.Value.Direction / Pair.Value.Distance;
		const double ToEdge = HalfMapSize / FMath::Max(FMath::Abs(Direction.X), FMath::Abs(Direction.Y));
		const FVector2D EdgePoint = MapCenter + Direction * ToEdge;
		// Inside the edge by about half a number, so the clamp in TryPlaceNumber keeps it on the edge.
		if (FPlacedNumber* Placed = TryPlaceNumber(*Pair.Value.Entry, MapCenter + Direction * FMath::Max(0.0, ToEdge - 6.0)))
		{
			EdgeTicks.Add({ EdgePoint, EdgePoint + Direction * 5.0, Placed->Color });
		}
	}

	// Drawn back to front, so the most interesting shapes end up on top.
	for (int32 ShapeIndex = NumShapes - 1; ShapeIndex >= 0; --ShapeIndex)
	{
		const FMapShape& Shape = Shapes[ShapeIndex];
		if (Shape.bNumberOnly)
		{
			continue;
		}
		const FOverlayComponent& Entry = *Shape.Entry;
		FLinearColor Color = Overlay::GetColor(Entry.Color);
		Color.A = 1.0f;

		for (int32 PointIndex = 0; PointIndex < Shape.NumPoints; ++PointIndex)
		{
			FCanvasLineItem Line(Shape.Points[PointIndex], Shape.Points[(PointIndex + 1) % Shape.NumPoints]);
			Line.LineThickness = 1.0f;
			Line.SetColor(Color);
			Canvas->DrawItem(Line);
		}
	}

	for (const FEdgeTick& EdgeTick : EdgeTicks)
	{
		FCanvasLineItem Line(EdgeTick.Start, EdgeTick.End);
		Line.LineThickness = 2.0f;
		Line.SetColor(EdgeTick.Color);
		Canvas->DrawItem(Line);
	}
	// A dark backing keeps them readable over the shapes.
	for (const FPlacedNumber& Placed : PlacedNumbers)
	{
		FCanvasTileItem Backing(Placed.Box.Min, GWhiteTexture, Placed.Box.GetSize(), FLinearColor(0.0f, 0.0f, 0.0f, 0.8f));
		Backing.BlendMode = SE_BLEND_Translucent;
		Canvas->DrawItem(Backing);
		FCanvasTextItem TextItem(Placed.Position, FText::FromString(Placed.Text), Font, Placed.Color);
		Canvas->DrawItem(TextItem);
	}

	const FLinearColor BorderColor(0.6f, 0.6f, 0.6f, 1.0f);
	const FVector2D Corners[4] = { MapMin, FVector2D(MapMax.X, MapMin.Y), MapMax, FVector2D(MapMin.X, MapMax.Y) };
	for (int32 CornerIndex = 0; CornerIndex < 4; ++CornerIndex)
	{
		FCanvasLineItem Line(Corners[CornerIndex], Corners[(CornerIndex + 1) % 4]);
		Line.SetColor(BorderColor);
		Canvas->DrawItem(Line);
	}
	DrawCanvasText(Canvas, Font, FString::Printf(TEXT("%.0f m"), RangeMeters), FVector2D(MapMin.X + 4.0, MapMax.Y - 14.0), BorderColor);

	CSV_CUSTOM_STAT(IasVisualizer, MiniMapShapes, NumShapes, ECsvCustomStatOp::Set);
}

////////////////////////////////////////////////////////////////////////////////
// HUD: the table of in-flight and recently finished requests.

namespace StreamingVisualizer::Hud
{

/** How long a finished IAS request stays on the HUD. Rows fade out over the last quarter of this time. */
static constexpr double CompletedSeconds = 10.0;

/** How quickly the HUD table columns narrow when their widest row goes away (FInterpTo speed; they widen at once). */
static constexpr float ColumnShrinkSpeed = 3.0f;

/** How long labels keep clear of the HUD panel's tallest recent height after it shrinks. */
static constexpr double ReservedHeightHoldSeconds = 2.0;

/** Maximum HUD lines for in-flight IAS requests, also cut to fit the screen. */
static constexpr int32 MaxInFlightLines = 30;

/** Recently finished IAS requests listed on the HUD below the in-flight ones. */
static constexpr int32 MaxCompletedLines = 8;

static FLinearColor GetStatusColor(EOnDemandDebugStreamingStatus Status)
{
	switch (Status)
	{
	case EOnDemandDebugStreamingStatus::CompletedHttp:
		return Overlay::GetColor(Overlay::EColor::ArrivedIasHttp);
	case EOnDemandDebugStreamingStatus::CompletedCache:
		return Overlay::GetColor(Overlay::EColor::ArrivedIasCache);
	case EOnDemandDebugStreamingStatus::Failed:
		return FLinearColor::Red;
	case EOnDemandDebugStreamingStatus::Canceled:
		return Overlay::GetColor(Overlay::EColor::Canceled);
	default:
		return FLinearColor::Gray;
	}
}

/** Size column of the HUD table. */
static FString FormatKiB(uint64 Bytes)
{
	return FString::Printf(TEXT("%.1f"), double(Bytes) / 1024.0);
}

/** Priority column of the HUD table: the nearest IoDispatcherPriority_* name, with any offset from it (e.g. "medium-1"). */
static FString FormatPriority(int32 Priority)
{
	static const TPair<int32, const TCHAR*> Names[] =
	{
		{ IoDispatcherPriority_Min, TEXT("min") },
		{ IoDispatcherPriority_Low, TEXT("low") },
		{ IoDispatcherPriority_Medium, TEXT("medium") },
		{ IoDispatcherPriority_High, TEXT("high") },
		{ IoDispatcherPriority_Max, TEXT("max") },
	};
	const TPair<int32, const TCHAR*>* Nearest = &Names[0];
	for (const TPair<int32, const TCHAR*>& Name : Names)
	{
		if (FMath::Abs(int64(Priority) - int64(Name.Key)) < FMath::Abs(int64(Priority) - int64(Nearest->Key)))
		{
			Nearest = &Name;
		}
	}
	const int64 Offset = int64(Priority) - int64(Nearest->Key);
	return Offset == 0 ? FString(Nearest->Value) : FString::Printf(TEXT("%s%+lld"), Nearest->Value, Offset);
}

/** Time column of the HUD table. */
static FString FormatSeconds(double Seconds)
{
	return FString::Printf(TEXT("%.1fs"), Seconds);
}

} // namespace StreamingVisualizer::Hud

struct FIoStoreOnDemandStreamingVisualizer::FHudLine
{
	FString Text;
	FLinearColor Color;
	/** Table rows draw Text indented by Depth, then right-aligned Priority, Size and Time columns. */
	FString Priority;
	FString Size;
	FString Time;
	int32 Depth = 0;
	bool bTableRow = false;

	static void AddTableRow(TArray<FHudLine>& Lines, FString Text, const FLinearColor& Color, FString Size, FString Time, int32 Depth, FString Priority = FString())
	{
		FHudLine& Line = Lines.AddDefaulted_GetRef();
		Line.Text = MoveTemp(Text);
		Line.Color = Color;
		Line.Priority = MoveTemp(Priority);
		Line.Size = MoveTemp(Size);
		Line.Time = MoveTemp(Time);
		Line.Depth = Depth;
		Line.bTableRow = true;
	}
};

struct FIoStoreOnDemandStreamingVisualizer::FHudLayout
{
	const UFont* Font = nullptr;
	float LineHeight = 0.0f;
	float Padding = 0.0f;
	FVector2D Origin = FVector2D::ZeroVector;
};

void FIoStoreOnDemandStreamingVisualizer::DrawHud(UCanvas* Canvas, double Now)
{
	CSV_SCOPED_TIMING_STAT(IasVisualizer, DrawHud);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_DrawHud);

	LastHudBox = FBox2D(ForceInit);
	if (!GIasStreamingVisualizerHudShow)
	{
		return;
	}
	// Components gathered since the events were processed this tick can let more assets through.
	HudFilterMatches.Reset();

	FHudLayout Layout;
	Layout.Font = GEngine->GetSmallFont();
	Layout.LineHeight = Layout.Font->GetMaxCharHeight() + 2.0f;
	Layout.Padding = 6.0f;
	// Left side, below the top-left stats and above the squad list, so it does not cover 'stat unit' on the right.
	Layout.Origin = FVector2D(Canvas->ClipX * 0.02f, Canvas->ClipY * 0.36f);
	// Lines that fit between the top of the table and the bottom of the screen, so nothing is built that cannot be seen.
	const int32 MaxVisibleLines = FMath::Max(0, FMath::FloorToInt32((Canvas->ClipY - float(Layout.Origin.Y) - 2.0f * Layout.Padding) / Layout.LineHeight));

	TArray<FHudLine> Lines;
	Lines.Add({ FString::Printf(TEXT("IAS  http %llu (%.1f MiB)  cache %llu (%.1f MiB)  failed %llu  canceled %llu%s"),
		NumHttpCompleted, double(HttpBytes) / (1024.0 * 1024.0),
		NumCacheCompleted, double(CacheBytes) / (1024.0 * 1024.0),
		NumFailed, NumCanceled,
		DroppedEventsTotal > 0 ? *FString::Printf(TEXT("  dropped %u"), DroppedEventsTotal) : TEXT("")), FLinearColor::White });
	// The totals above count everything, so the filter is named to explain rows they count that are not listed.
	if (!FilterFragments.IsEmpty())
	{
		Lines.Add({ FString::Printf(TEXT("Filter: %s"), *FString::Join(FilterFragments, TEXT(" + "))), FLinearColor::White });
	}
	AddHudStreamingQualityLine(Lines);
	// The legend is one line of differently colored words, so it is laid out separately and drawn after the first lines.
	const int32 LegendLineIndex = Lines.Num();

	// Finished requests come first, at a fixed height, so the in-flight list below them does not move as they come and go.
	AddHudCompletedLines(Lines, MaxVisibleLines, Now);
	AddHudInFlightLines(Lines, MaxVisibleLines, Now);
	DrawHudLines(Canvas, Layout, Lines, LegendLineIndex, Now);
}

void FIoStoreOnDemandStreamingVisualizer::AddHudStreamingQualityLine(TArray<FHudLine>& Lines)
{
	using namespace StreamingVisualizer;
	using namespace UE::Analytics::Streaming;

	if (!GIasStreamingVisualizerHudShowStreamingQuality)
	{
		return;
	}

	CSV_SCOPED_TIMING_STAT(IasVisualizer, HudStreamingQuality);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_HudStreamingQuality);

	// Nothing new is published while the sampler is off or there is no render asset streaming manager (r.TextureStreaming 0),
	// so the last numbers would be stale.
	if (!FStreamingQualitySamplerConfig::Get().bEnabled || !IStreamingManager::Get().IsRenderAssetStreamingEnabled(EStreamableRenderAssetType::None))
	{
		return;
	}

	FString Text = TEXT("Below desired detail");
	for (int32 SlotIndex = 0; SlotIndex < int32(EStreamingQualitySlot::Num); ++SlotIndex)
	{
		const EStreamingQualitySlot Slot = EStreamingQualitySlot(SlotIndex);
		const FStreamingResidencyStats Residency = GetStreamingQualityStats(Slot).LastResidencySample;
		if (Residency.NumTracked <= 0)
		{
			Text.Appendf(TEXT("  %s -"), LexToString(Slot));
			continue;
		}
		Text.Appendf(TEXT("  %s %d%%"), LexToString(Slot), FMath::RoundToInt32(100.0f * Residency.GetWantingRatio()));
	}
	Lines.Add({ MoveTemp(Text), FLinearColor::White });
}

void FIoStoreOnDemandStreamingVisualizer::AddHudInFlightLines(TArray<FHudLine>& Lines, int32 MaxVisibleLines, double Now)
{
	using namespace StreamingVisualizer;

	// In-flight requests, one entry per asset: downloading first, since that is what the player is waiting on, then the
	// queue, then assets whose data arrived but is not visible yet. Assets the HTTP dispatcher downloads in one request
	// are listed together under a shared header, and with HudMips each mip of an asset gets its own row.
	enum class EMipState : uint8
	{
		Queued,
		Downloading,
		Arrived
	};
	struct FMipRow
	{
		int32 MipIndex = INDEX_NONE;
		uint64 Offset = 0;
		uint64 Size = 0;
		double Time = 0.0;
		EMipState State = EMipState::Queued;
	};
	struct FAssetRows
	{
		FIoChunkId ChunkId;
		FObjectKey Asset;
		TArray<FMipRow, TInlineAllocator<16>> Mips;
		double Time = TNumericLimits<double>::Max();
		uint64 Size = 0;
		/** The HTTP request carrying the asset's oldest downloading mip, which decides the shared group it is listed in. */
		uint32 HttpRequestId = 0;
		double HttpRequestTime = TNumericLimits<double>::Max();
		/** Where the asset's downloading data starts in the CDN resource, to list a shared download's assets in file order. */
		uint32 HttpRangeMin = MAX_uint32;
		/** Highest I/O dispatcher priority of the asset's in-flight requests, or MIN_int32 when none are in flight. */
		int32 Priority = MIN_int32;
		EMipState State = EMipState::Arrived;
	};

	auto GetStateColor = [](EMipState State) -> FLinearColor
	{
		switch (State)
		{
		case EMipState::Queued:
			return Overlay::GetColor(Overlay::EColor::QueuedIas);
		case EMipState::Downloading:
			return Overlay::GetColor(Overlay::EColor::DownloadingIas);
		default:
		{
			FLinearColor Color = Overlay::GetColor(Overlay::EColor::ArrivedIasHttp) * 0.75f;
			Color.A = 1.0f;
			return Color;
		}
		}
	};

	TArray<FAssetRows> Assets;
	TMap<FObjectKey, int32> AssetIndexByObject;
	TMap<FIoChunkId, int32> AssetIndexByChunk;
	auto FindOrAddAsset = [&Assets, &AssetIndexByObject, &AssetIndexByChunk](const FObjectKey& Asset, const FIoChunkId& ChunkId) -> FAssetRows&
	{
		int32& Index = Asset != FObjectKey() ? AssetIndexByObject.FindOrAdd(Asset, INDEX_NONE) : AssetIndexByChunk.FindOrAdd(ChunkId, INDEX_NONE);
		if (Index == INDEX_NONE)
		{
			Index = Assets.Num();
			FAssetRows& NewRows = Assets.AddDefaulted_GetRef();
			NewRows.Asset = Asset;
			NewRows.ChunkId = ChunkId;
		}
		return Assets[Index];
	};
	auto AddMip = [](FAssetRows& Rows, int32 MipIndex, uint64 Offset, uint64 Size, double Time, EMipState State)
	{
		Rows.Time = FMath::Min(Rows.Time, Time);
		// Repeated reads of the same mip are counted once, keeping the one furthest along.
		FMipRow* Existing = MipIndex == INDEX_NONE ? nullptr : Rows.Mips.FindByPredicate([MipIndex](const FMipRow& Row)
		{
			return Row.MipIndex == MipIndex;
		});
		if (Existing)
		{
			if (State > Existing->State)
			{
				Existing->State = State;
			}
			Existing->Time = FMath::Min(Existing->Time, Time);
			return;
		}
		Rows.Mips.Add({ MipIndex, Offset, Size, Time, State });
		Rows.Size += Size;
	};

	for (const TPair<FInFlightKey, FInFlightRequest>& Pair : InFlightRequests)
	{
		const FInFlightRequest& Request = Pair.Value;
		const bool bSending = Request.NumSending > 0;
		FAssetRows& Rows = FindOrAddAsset(Request.Asset, Pair.Key.ChunkId);
		AddMip(Rows, Request.MipIndex, Pair.Key.Offset, Request.Size, Request.IssueTime, bSending ? EMipState::Downloading : EMipState::Queued);
		Rows.Priority = FMath::Max(Rows.Priority, Request.Priority);
		if (bSending && Request.HttpRangeMax > Request.HttpRangeMin)
		{
			Rows.HttpRangeMin = FMath::Min(Rows.HttpRangeMin, Request.HttpRangeMin);
		}
		if (bSending && Request.IssueTime < Rows.HttpRequestTime)
		{
			Rows.HttpRequestId = Request.HttpRequestId;
			Rows.HttpRequestTime = Request.IssueTime;
		}
	}
	for (const TPair<FObjectKey, FTrackedAsset>& Pair : TrackedAssets)
	{
		for (const FArrivedMip& Arrived : Pair.Value.ArrivedMips)
		{
			AddMip(FindOrAddAsset(Pair.Key, FIoChunkId()), Arrived.MipIndex, Arrived.Offset, Arrived.Size, Arrived.ArrivalTime, EMipState::Arrived);
		}
	}
	Assets.RemoveAll([this](const FAssetRows& Rows)
	{
		return !PassesFilter(Rows.Asset);
	});

	// An asset is as far along as its least advanced mip: anything still queued or downloading holds the rest back.
	struct FSharedDownload
	{
		uint32 HttpRequestId = 0;
		double Time = TNumericLimits<double>::Max();
		uint64 Size = 0;
		TArray<int32, TInlineAllocator<4>> Members;
	};
	TArray<FSharedDownload> Downloads;
	TMap<uint32, int32> DownloadIndexById;
	TArray<int32> QueuedAssets;
	TArray<int32> WaitingAssets;
	for (int32 AssetIndex = 0; AssetIndex < Assets.Num(); ++AssetIndex)
	{
		FAssetRows& Rows = Assets[AssetIndex];
		// In the order the mips sit in the chunk, which is also their order in the CDN resource.
		Rows.Mips.Sort([](const FMipRow& A, const FMipRow& B)
		{
			return A.Offset < B.Offset;
		});
		const bool bDownloading = Rows.Mips.ContainsByPredicate([](const FMipRow& Mip) { return Mip.State == EMipState::Downloading; });
		const bool bQueued = Rows.Mips.ContainsByPredicate([](const FMipRow& Mip) { return Mip.State == EMipState::Queued; });
		Rows.State = bDownloading ? EMipState::Downloading : (bQueued ? EMipState::Queued : EMipState::Arrived);
		if (Rows.State == EMipState::Downloading)
		{
			int32& DownloadIndex = DownloadIndexById.FindOrAdd(Rows.HttpRequestId, INDEX_NONE);
			if (DownloadIndex == INDEX_NONE)
			{
				DownloadIndex = Downloads.Num();
				Downloads.AddDefaulted_GetRef().HttpRequestId = Rows.HttpRequestId;
			}
			FSharedDownload& Download = Downloads[DownloadIndex];
			Download.Members.Add(AssetIndex);
			Download.Time = FMath::Min(Download.Time, Rows.Time);
			for (const FMipRow& Mip : Rows.Mips)
			{
				Download.Size += Mip.State == EMipState::Downloading ? Mip.Size : 0;
			}
		}
		else
		{
			(Rows.State == EMipState::Queued ? QueuedAssets : WaitingAssets).Add(AssetIndex);
		}
	}
	auto SortByTime = [&Assets](int32 A, int32 B)
	{
		return Assets[A].Time < Assets[B].Time;
	};
	for (FSharedDownload& Download : Downloads)
	{
		Download.Members.Sort([&Assets](int32 A, int32 B)
		{
			return Assets[A].HttpRangeMin != Assets[B].HttpRangeMin ? Assets[A].HttpRangeMin < Assets[B].HttpRangeMin : Assets[A].Time < Assets[B].Time;
		});
	}
	// In lane order, matching the numbers on the rows and the minimap.
	Downloads.Sort([this](const FSharedDownload& A, const FSharedDownload& B)
	{
		const int32* LaneA = HttpRequestLanes.Find(A.HttpRequestId);
		const int32* LaneB = HttpRequestLanes.Find(B.HttpRequestId);
		const int32 SortLaneA = LaneA ? *LaneA : MAX_int32;
		const int32 SortLaneB = LaneB ? *LaneB : MAX_int32;
		return SortLaneA != SortLaneB ? SortLaneA < SortLaneB : A.Time < B.Time;
	});
	// The HTTP queue sends the highest priority first and otherwise in issue order, so the queue is listed the same way.
	QueuedAssets.Sort([&Assets](int32 A, int32 B)
	{
		return Assets[A].Priority != Assets[B].Priority ? Assets[A].Priority > Assets[B].Priority : Assets[A].Time < Assets[B].Time;
	});
	WaitingAssets.Sort(SortByTime);

	// Column titles only: the colors say which rows are in flight.
	if (!Assets.IsEmpty())
	{
		FHudLine::AddTableRow(Lines, FString(), FLinearColor::White, TEXT("KiB"), TEXT("waiting"), 0, TEXT("priority"));
	}
	const int32 FirstInFlightLine = Lines.Num();
	// The in-flight list may use what fits after the lines above (plus the legend, drawn between them) and its "more" line.
	const int32 MaxInFlightLines = FMath::Clamp(MaxVisibleLines - (Lines.Num() + 1) - 1, 0, Hud::MaxInFlightLines);
	auto HasRoom = [&Lines, FirstInFlightLine, MaxInFlightLines]()
	{
		return Lines.Num() - FirstInFlightLine < MaxInFlightLines;
	};
	int32 NumAssetsShown = 0;
	int32 NumShownByState[3] = {};
	auto AddAssetLines = [this, &Lines, &HasRoom, &GetStateColor, &NumAssetsShown, &NumShownByState, Now](const FAssetRows& Rows, int32 Depth)
	{
		FOnDemandDebugStreamingRequestParams Event;
		Event.ChunkId = Rows.ChunkId;
		FAttribution Attribution;
		Attribution.Asset = Cast<UStreamableRenderAsset>(Rows.Asset.ResolveObjectPtr());

		TArray<int32, TInlineAllocator<16>> MipIndices;
		int32 NumArrived = 0;
		for (const FMipRow& Mip : Rows.Mips)
		{
			if (Mip.MipIndex != INDEX_NONE)
			{
				MipIndices.Add(Mip.MipIndex);
			}
			NumArrived += Mip.State == EMipState::Arrived ? 1 : 0;
		}

		FString Label;
		if (MipIndices.Num() > 1)
		{
			Label = FormatGroupLabel(MakeGroupLabel(Event, Attribution), MipIndices, Attribution.Asset);
		}
		else
		{
			Attribution.MipIndex = MipIndices.Num() == 1 ? MipIndices[0] : INDEX_NONE;
			Label = MakeEventLabel(Event, Attribution);
		}
		// Assets in a shared download take its lane from the heading above them.
		const int32* Number = Depth == 0 ? AssetNumbers.Find(Rows.Asset) : nullptr;
		if (!Number && Depth == 0 && Rows.State == EMipState::Downloading)
		{
			Number = HttpRequestLanes.Find(Rows.HttpRequestId);
		}
		if (Number)
		{
			Label = FString::Printf(TEXT("[%d] %s"), *Number, *Label);
		}
		if (Rows.State == EMipState::Arrived)
		{
			Label += TEXT("  not visible yet");
		}
		else if (NumArrived > 0)
		{
			Label += FString::Printf(TEXT("  %d of %d mips arrived"), NumArrived, Rows.Mips.Num());
		}

		const bool bExpandMips = GIasStreamingVisualizerHudShowMips && MipIndices.Num() > 1;
		FHudLine::AddTableRow(Lines, MoveTemp(Label), GetStateColor(Rows.State), Hud::FormatKiB(Rows.Size), Hud::FormatSeconds(Now - Rows.Time), Depth,
			Rows.Priority != MIN_int32 ? Hud::FormatPriority(Rows.Priority) : FString());
		++NumAssetsShown;
		++NumShownByState[int32(Rows.State)];

		if (!bExpandMips)
		{
			return;
		}
		const FTexturePlatformData* PlatformData = GetTexturePlatformData(Attribution.Asset);
		for (const FMipRow& Mip : Rows.Mips)
		{
			if (Mip.MipIndex == INDEX_NONE)
			{
				continue;
			}
			if (!HasRoom())
			{
				break;
			}
			FString MipLabel = FString::Printf(TEXT("mip %d"), Mip.MipIndex);
			if (PlatformData && PlatformData->Mips.IsValidIndex(Mip.MipIndex))
			{
				MipLabel += FString::Printf(TEXT(" (%s)"), *FormatMipSize(PlatformData->Mips[Mip.MipIndex]));
			}
			if (Mip.State == EMipState::Arrived)
			{
				MipLabel += TEXT("  arrived");
			}
			FHudLine::AddTableRow(Lines, MoveTemp(MipLabel), GetStateColor(Mip.State), Hud::FormatKiB(Mip.Size), Hud::FormatSeconds(Now - Mip.Time), Depth + 1);
		}
	};

	for (const FSharedDownload& Download : Downloads)
	{
		if (!HasRoom())
		{
			break;
		}
		const bool bShared = Download.Members.Num() > 1;
		if (bShared)
		{
			// A shared heading needs room for at least its first asset, or it would end the list on its own.
			if (Lines.Num() - FirstInFlightLine + 2 > MaxInFlightLines)
			{
				break;
			}
			const int32* Lane = HttpRequestLanes.Find(Download.HttpRequestId);
			FHudLine::AddTableRow(Lines, FString::Printf(TEXT("%sshared download (%d assets)"), Lane ? *FString::Printf(TEXT("[%d] "), *Lane) : TEXT(""), Download.Members.Num()),
				GetStateColor(EMipState::Downloading),
				Hud::FormatKiB(Download.Size), Hud::FormatSeconds(Now - Download.Time), 0);
		}
		for (int32 AssetIndex : Download.Members)
		{
			if (!HasRoom())
			{
				break;
			}
			AddAssetLines(Assets[AssetIndex], bShared ? 1 : 0);
		}
	}
	for (const TArray<int32>* AssetList : { &QueuedAssets, &WaitingAssets })
	{
		for (int32 AssetIndex : *AssetList)
		{
			if (!HasRoom())
			{
				break;
			}
			AddAssetLines(Assets[AssetIndex], 0);
		}
	}
	if (Assets.Num() > NumAssetsShown)
	{
		int32 NumByState[3] = {};
		for (const FAssetRows& Rows : Assets)
		{
			++NumByState[int32(Rows.State)];
		}
		const int32 HiddenDownloading = NumByState[int32(EMipState::Downloading)] - NumShownByState[int32(EMipState::Downloading)];
		const int32 HiddenQueued = NumByState[int32(EMipState::Queued)] - NumShownByState[int32(EMipState::Queued)];
		const int32 HiddenWaiting = NumByState[int32(EMipState::Arrived)] - NumShownByState[int32(EMipState::Arrived)];
		TArray<FString, TInlineAllocator<3>> Parts;
		if (HiddenDownloading > 0)
		{
			Parts.Add(FString::Printf(TEXT("%d downloading"), HiddenDownloading));
		}
		if (HiddenQueued > 0)
		{
			Parts.Add(FString::Printf(TEXT("%d queued"), HiddenQueued));
		}
		if (HiddenWaiting > 0)
		{
			Parts.Add(FString::Printf(TEXT("%d waiting"), HiddenWaiting));
		}
		// Yellow when downloads are among the hidden rows, since those are what the player is waiting on.
		FHudLine::AddTableRow(Lines, FString::Printf(TEXT("%s%d %sin flight: %s"), NumAssetsShown > 0 ? TEXT("... ") : TEXT(""), Assets.Num() - NumAssetsShown, NumAssetsShown > 0 ? TEXT("more ") : TEXT(""), *FString::Join(Parts, TEXT(", "))),
			GetStateColor(HiddenDownloading > 0 ? EMipState::Downloading : EMipState::Queued), FString(), FString(), 0);
	}
}

void FIoStoreOnDemandStreamingVisualizer::AddHudCompletedLines(TArray<FHudLine>& Lines, int32 MaxVisibleLines, double Now)
{
	using namespace StreamingVisualizer;

	// Rows expire so an empty list means nothing has arrived recently. Mips of one asset that arrived in the same HTTP
	// response, or consecutive cache hits on the same chunk, share a row.
	const int32 FirstCompletedLine = Lines.Num();
	const double HudSeconds = Hud::CompletedSeconds;
	// Rows the completed list may use: Hud::MaxCompletedLines, but at most half of what is left on screen after its heading.
	// It is padded to its full height, and the in-flight list below needs room too.
	const int32 MaxCompletedRows = FMath::Min(Hud::MaxCompletedLines, (MaxVisibleLines - (Lines.Num() + 1) - 1) / 2);
	auto HasCompletedRoom = [&Lines, FirstCompletedLine, MaxCompletedRows]()
	{
		// The column titles line that starts the completed list does not count against the budget.
		return MaxCompletedRows > 0 && Lines.Num() - FirstCompletedLine <= MaxCompletedRows;
	};
	int32 RecentIndex = RecentEvents.Num() - 1;
	while (RecentIndex >= 0 && HasCompletedRoom())
	{
		const FRecentEvent& Recent = RecentEvents[RecentIndex];
		const double Age = Now - Recent.Time;
		if (Age > HudSeconds)
		{
			break;
		}
		if (!PassesFilter(FObjectKey(Recent.Asset.Get())))
		{
			--RecentIndex;
			continue;
		}

		if (Recent.bSummary)
		{
			if (Lines.Num() == FirstCompletedLine)
			{
				FHudLine::AddTableRow(Lines, FString(), FLinearColor::White, TEXT("KiB"), TEXT("took"), 0);
			}
			FLinearColor SummaryColor = Hud::GetStatusColor(Recent.Status);
			SummaryColor.A = float(FMath::Clamp((HudSeconds - Age) / (0.25 * HudSeconds), 0.0, 1.0));
			FHudLine::AddTableRow(Lines, Recent.Label, SummaryColor, Hud::FormatKiB(Recent.Size), Hud::FormatSeconds(double(Recent.DurationMs) / 1000.0), 0);
			--RecentIndex;
			continue;
		}

		TArray<TPair<int32, uint64>, TInlineAllocator<16>> MipSizes;
		uint64 Size = 0;
		uint32 DurationMs = 0;
		int32 GroupIndex = RecentIndex;
		for (; GroupIndex >= 0; --GroupIndex)
		{
			const FRecentEvent& Other = RecentEvents[GroupIndex];
			const bool bSameGroup = !Other.bSummary && Other.Status == Recent.Status && Other.ChunkId == Recent.ChunkId && Other.HttpRequestId == Recent.HttpRequestId
				&& Other.Asset == Recent.Asset && Now - Other.Time <= HudSeconds;
			if (!bSameGroup)
			{
				break;
			}
			// Repeated reads of the same mip are counted once, so the size is the data the mips hold.
			const int32 MipIndex = Other.MipIndex;
			const bool bNewMip = MipIndex == INDEX_NONE || !MipSizes.ContainsByPredicate([MipIndex](const TPair<int32, uint64>& Mip)
			{
				return Mip.Key == MipIndex;
			});
			if (MipIndex != INDEX_NONE && bNewMip)
			{
				MipSizes.Add({ MipIndex, Other.Size });
			}
			if (bNewMip)
			{
				Size += Other.Size;
			}
			DurationMs = FMath::Max(DurationMs, Other.DurationMs);
		}
		RecentIndex = GroupIndex;
		MipSizes.Sort([](const TPair<int32, uint64>& A, const TPair<int32, uint64>& B)
		{
			return A.Key < B.Key;
		});

		if (Lines.Num() == FirstCompletedLine)
		{
			FHudLine::AddTableRow(Lines, FString(), FLinearColor::White, TEXT("KiB"), TEXT("took"), 0);
		}

		TArray<int32, TInlineAllocator<16>> Mips;
		for (const TPair<int32, uint64>& Mip : MipSizes)
		{
			Mips.Add(Mip.Key);
		}

		FLinearColor Color = Hud::GetStatusColor(Recent.Status);
		Color.A = float(FMath::Clamp((HudSeconds - Age) / (0.25 * HudSeconds), 0.0, 1.0));
		FHudLine::AddTableRow(Lines, Mips.Num() > 1 ? FormatGroupLabel(Recent.GroupLabel, Mips, Recent.Asset.Get()) : Recent.Label, Color,
			Hud::FormatKiB(Size), Hud::FormatSeconds(double(DurationMs) / 1000.0), 0);
	}

	// Listed oldest first, so the newest row sits just above the in-flight list. The padding that keeps the list at its full
	// height, so the in-flight list below stays put, goes between the titles and the rows.
	const int32 NumRows = FMath::Max(0, Lines.Num() - FirstCompletedLine - 1);
	if (NumRows > 1)
	{
		Algo::Reverse(MakeArrayView(Lines).Slice(FirstCompletedLine + 1, NumRows));
	}
	if (MaxCompletedRows > 0)
	{
		const int32 NumPadding = MaxCompletedRows + 1 - (Lines.Num() - FirstCompletedLine);
		const int32 PaddingIndex = NumRows > 0 ? FirstCompletedLine + 1 : FirstCompletedLine;
		for (int32 PaddingLine = 0; PaddingLine < NumPadding; ++PaddingLine)
		{
			Lines.Insert(FHudLine{ FString(), FLinearColor::White }, PaddingIndex);
		}
	}
}

void FIoStoreOnDemandStreamingVisualizer::DrawHudLines(UCanvas* Canvas, const FHudLayout& Layout, const TArray<FHudLine>& Lines, int32 LegendLineIndex, double Now)
{
	using namespace StreamingVisualizer;

	const UFont* Font = Layout.Font;
	const float LineHeight = Layout.LineHeight;

	// Only list the states the current overlay level can show.
	TArray<FString, TInlineAllocator<Overlay::NumColors>> LegendNames;
	TArray<int32, TInlineAllocator<Overlay::NumColors>> LegendColors;
	// In the order a request moves through them, downloads before cache hits. EColor's own order is the priority between
	// states, so it is not used here.
	static const Overlay::EColor LegendOrder[] =
	{
		Overlay::EColor::Resident,
		Overlay::EColor::QueuedIas,
		Overlay::EColor::DownloadingIas,
		Overlay::EColor::ArrivedIasHttp,
		Overlay::EColor::ArrivedIasCache,
		Overlay::EColor::Canceled,
	};
	static_assert(UE_ARRAY_COUNT(LegendOrder) == Overlay::NumColors, "LegendOrder must list every color");
	for (Overlay::EColor LegendColor : LegendOrder)
	{
		if (Overlay::IsColorShown(LegendColor))
		{
			LegendNames.Add(FString::Printf(TEXT("%s  "), Overlay::GetColorName(LegendColor)));
			LegendColors.Add(int32(LegendColor));
		}
	}
	if (HudLegendWidths.Num() != Overlay::NumColors)
	{
		HudLegendWidths.Reset();
		for (int32 ColorIndex = 0; ColorIndex < Overlay::NumColors; ++ColorIndex)
		{
			float TextWidth = 0.0f;
			float TextHeight = 0.0f;
			Canvas->TextSize(Font, FString::Printf(TEXT("%s  "), Overlay::GetColorName(Overlay::EColor(ColorIndex))), TextWidth, TextHeight);
			HudLegendWidths.Add(TextWidth);
		}
	}
	float LegendWidth = 0.0f;
	for (int32 ColorIndex : LegendColors)
	{
		LegendWidth += HudLegendWidths[ColorIndex];
	}

	// Measuring whole strings is slow, so widths are summed from per-character widths measured once (kerning is ignored).
	auto GetTextWidth = [this, Canvas](const FString& Text)
	{
		return GetSmallFontTextWidth(Canvas, Text);
	};

	const float IndentWidth = GetTextWidth(TEXT("MMM"));
	const float ColumnGap = GetTextWidth(TEXT("MM"));
	float MaxWidth = LegendWidth;
	float TextColumnWidth = 0.0f;
	float PriorityColumnWidth = 0.0f;
	float SizeColumnWidth = 0.0f;
	float TimeColumnWidth = 0.0f;
	for (const FHudLine& Line : Lines)
	{
		if (Line.bTableRow)
		{
			TextColumnWidth = FMath::Max(TextColumnWidth, float(Line.Depth) * IndentWidth + GetTextWidth(Line.Text));
			PriorityColumnWidth = FMath::Max(PriorityColumnWidth, GetTextWidth(Line.Priority));
			SizeColumnWidth = FMath::Max(SizeColumnWidth, GetTextWidth(Line.Size));
			TimeColumnWidth = FMath::Max(TimeColumnWidth, GetTextWidth(Line.Time));
		}
		else
		{
			MaxWidth = FMath::Max(MaxWidth, GetTextWidth(Line.Text));
		}
	}

	// Columns widen at once so nothing overlaps, but narrow gradually, so the right-hand columns do not judder as rows come and go.
	const float DeltaSeconds = float(FMath::Clamp(Now - HudLastDrawTime, 0.0, 0.25));
	HudLastDrawTime = Now;
	auto SmoothWidth = [DeltaSeconds](float& Smoothed, float Target)
	{
		Smoothed = Target >= Smoothed ? Target : FMath::FInterpTo(Smoothed, Target, DeltaSeconds, Hud::ColumnShrinkSpeed);
		return Smoothed;
	};
	TextColumnWidth = SmoothWidth(HudColumnWidths[0], TextColumnWidth);
	PriorityColumnWidth = SmoothWidth(HudColumnWidths[1], PriorityColumnWidth);
	SizeColumnWidth = SmoothWidth(HudColumnWidths[2], SizeColumnWidth);
	TimeColumnWidth = SmoothWidth(HudColumnWidths[3], TimeColumnWidth);
	// The table's right-hand columns end at the box's right edge, so when other lines make the box wider they stay there
	// rather than pulling in towards the text.
	const float TimeColumnRight = FMath::Max(MaxWidth, TextColumnWidth + ColumnGap + PriorityColumnWidth + ColumnGap + SizeColumnWidth + ColumnGap + TimeColumnWidth);
	const float SizeColumnRight = TimeColumnRight - TimeColumnWidth - ColumnGap;
	const float PriorityColumnRight = SizeColumnRight - SizeColumnWidth - ColumnGap;
	MaxWidth = TimeColumnRight;

	const int32 NumRows = Lines.Num() + 1;
	FCanvasTileItem Background(Layout.Origin - FVector2D(Layout.Padding), FVector2D(MaxWidth + 2.0f * Layout.Padding, float(NumRows) * LineHeight + 2.0f * Layout.Padding), FLinearColor(0.0f, 0.0f, 0.05f, 0.7f));
	// Labels keep clear of the tallest the panel has been recently, so they do not flip sides as rows come and go.
	const double PanelBottom = Background.Position.Y + Background.Size.Y;
	if (PanelBottom >= HudReservedBottom || Now - HudReservedBottomTime > Hud::ReservedHeightHoldSeconds)
	{
		HudReservedBottom = PanelBottom;
		HudReservedBottomTime = Now;
	}
	LastHudBox = FBox2D(Background.Position, FVector2D(Background.Position.X + Background.Size.X, FMath::Max(PanelBottom, HudReservedBottom)));
	Background.BlendMode = SE_BLEND_Translucent;
	Canvas->DrawItem(Background);

	FVector2D Position = Layout.Origin;
	// Index Lines.Num() is visited too, so the legend is drawn when no rows follow it.
	for (int32 LineIndex = 0; LineIndex <= Lines.Num(); ++LineIndex)
	{
		if (LineIndex == LegendLineIndex)
		{
			FVector2D LegendPosition = Position;
			for (int32 LegendIndex = 0; LegendIndex < LegendNames.Num(); ++LegendIndex)
			{
				const int32 ColorIndex = LegendColors[LegendIndex];
				DrawCanvasText(Canvas, Font, LegendNames[LegendIndex], LegendPosition, Overlay::GetColor(Overlay::EColor(ColorIndex)), /*bShadow*/ false);
				LegendPosition.X += HudLegendWidths[ColorIndex];
			}
			Position.Y += LineHeight;
		}
		if (LineIndex == Lines.Num())
		{
			break;
		}

		const FHudLine& Line = Lines[LineIndex];
		if (Line.bTableRow)
		{
			const double TextX = Position.X + double(Line.Depth) * IndentWidth;
			DrawCanvasText(Canvas, Font, Line.Text, FVector2D(TextX, Position.Y), Line.Color, /*bShadow*/ false);
			DrawCanvasText(Canvas, Font, Line.Priority, FVector2D(Position.X + PriorityColumnRight - GetTextWidth(Line.Priority), Position.Y), Line.Color, /*bShadow*/ false);
			DrawCanvasText(Canvas, Font, Line.Size, FVector2D(Position.X + SizeColumnRight - GetTextWidth(Line.Size), Position.Y), Line.Color, /*bShadow*/ false);
			DrawCanvasText(Canvas, Font, Line.Time, FVector2D(Position.X + TimeColumnRight - GetTextWidth(Line.Time), Position.Y), Line.Color, /*bShadow*/ false);
		}
		else
		{
			DrawCanvasText(Canvas, Font, Line.Text, Position, Line.Color, /*bShadow*/ false);
		}
		Position.Y += LineHeight;
	}
}

////////////////////////////////////////////////////////////////////////////////
// Dump: the records ias.StreamingVisualizer.Dump writes, one JSON object per line.

namespace StreamingVisualizer::Dump
{

/** Changed when a record's fields change meaning, so a reader can tell which layout a file has. */
static constexpr int32 Version = 1;

static constexpr double StatsSeconds = 1.0;

static constexpr double FlushSeconds = 1.0;

/** Components listed per asset in an asset record, the nearest. Shared textures can be used by thousands. */
static constexpr int32 MaxComponentsPerAsset = 16;

/** Movement in centimeters, and turns or zooms in degrees, below which a camera or component record is not written again. */
static constexpr double CameraMoveThreshold = 10.0;
static constexpr float CameraTurnThreshold = 0.5f;
static constexpr double ComponentMoveThreshold = 100.0;

static void AppendString(FString& Out, FStringView Text)
{
	Out.AppendChar(TEXT('"'));
	for (TCHAR Character : Text)
	{
		switch (Character)
		{
		case TEXT('"'):
			Out.Append(TEXT("\\\""));
			break;
		case TEXT('\\'):
			Out.Append(TEXT("\\\\"));
			break;
		case TEXT('\n'):
			Out.Append(TEXT("\\n"));
			break;
		case TEXT('\r'):
			Out.Append(TEXT("\\r"));
			break;
		case TEXT('\t'):
			Out.Append(TEXT("\\t"));
			break;
		default:
			if (uint32(Character) < 0x20)
			{
				Out.Appendf(TEXT("\\u%04x"), uint32(Character));
			}
			else
			{
				Out.AppendChar(Character);
			}
			break;
		}
	}
	Out.AppendChar(TEXT('"'));
}

static void AppendStringField(FString& Out, const TCHAR* Key, FStringView Text)
{
	Out.Appendf(TEXT(",\"%s\":"), Key);
	AppendString(Out, Text);
}

/** Positions are written in whole centimeters. */
static void AppendVectorField(FString& Out, const TCHAR* Key, const FVector& Vector)
{
	Out.Appendf(TEXT(",\"%s\":[%.0f,%.0f,%.0f]"), Key, Vector.X, Vector.Y, Vector.Z);
}

static void AppendIntArrayField(FString& Out, const TCHAR* Key, TConstArrayView<int32> Values)
{
	Out.Appendf(TEXT(",\"%s\":["), Key);
	for (int32 Index = 0; Index < Values.Num(); ++Index)
	{
		Out.Appendf(TEXT("%s%d"), Index == 0 ? TEXT("") : TEXT(","), Values[Index]);
	}
	Out.AppendChar(TEXT(']'));
}

/** Lower case names that stay the same, unlike the HUD's. */
static const TCHAR* GetStatusName(EOnDemandDebugStreamingStatus Status)
{
	switch (Status)
	{
	case EOnDemandDebugStreamingStatus::Issued:
		return TEXT("issued");
	case EOnDemandDebugStreamingStatus::SendingHttp:
		return TEXT("sending");
	case EOnDemandDebugStreamingStatus::CompletedHttp:
		return TEXT("http");
	case EOnDemandDebugStreamingStatus::CompletedCache:
		return TEXT("cache");
	case EOnDemandDebugStreamingStatus::Failed:
		return TEXT("failed");
	case EOnDemandDebugStreamingStatus::Canceled:
		return TEXT("canceled");
	case EOnDemandDebugStreamingStatus::PriorityChanged:
		return TEXT("priority");
	default:
		return TEXT("unknown");
	}
}

static const TCHAR* GetQualitySlotName(UE::Analytics::Streaming::EStreamingQualitySlot Slot)
{
	using UE::Analytics::Streaming::EStreamingQualitySlot;
	static_assert(int32(EStreamingQualitySlot::Num) == 3, "Name the new EStreamingQualitySlot value here, for the dump");
	switch (Slot)
	{
	case EStreamingQualitySlot::RenderTextureAssets:
		return TEXT("textures");
	case EStreamingQualitySlot::RenderStaticMeshAssets:
		return TEXT("staticmeshes");
	case EStreamingQualitySlot::RenderSkeletalMeshAssets:
		return TEXT("skeletalmeshes");
	default:
		return TEXT("unknown");
	}
}

/** The detail levels (mips or LODs) the asset has and the texture streamer wants, and what forces or biases them. */
static void AppendAssetStateField(FString& Out, const UStreamableRenderAsset& Asset)
{
	const FStreamableRenderResourceState State = Asset.GetStreamableResourceState();
	Out.Appendf(TEXT(",\"as\":{\"res\":%d,\"req\":%d,\"want\":%d,\"max\":%d,\"nonstream\":%d,\"forced\":%d,\"group\":%d,\"bias\":%d"),
		int32(State.NumResidentLODs), int32(State.NumRequestedLODs), int32(Asset.GetCachedNumWantedLODs()), int32(State.MaxNumLODs),
		int32(State.NumNonStreamingLODs), Asset.ShouldMipLevelsBeForcedResident() ? 1 : 0, Asset.GetLODGroupForStreaming(), Asset.GetCachedLODBias());
	Out.AppendChar(TEXT('}'));
}

/** Seconds since the asset was last rendered. Kept out of the "as" object, which is compared to find changes. */
static void AppendRenderTimeField(FString& Out, const UStreamableRenderAsset& Asset)
{
	// In FApp::GetCurrentTime's clock, and not set until the asset has been rendered. It can be ahead of the current
	// time, which the texture streamer counts as just rendered, as here.
	const float LastRenderTime = Asset.GetLastRenderTimeForStreaming();
	if (LastRenderTime > 0.0f)
	{
		Out.Appendf(TEXT(",\"rendered\":%.2f"), FMath::Max(0.0, FApp::GetCurrentTime() - double(LastRenderTime)));
	}
}

} // namespace StreamingVisualizer::Dump

void FIoStoreOnDemandStreamingVisualizer::SetDumping(bool bInDumping)
{
	using namespace StreamingVisualizer;

	if (bInDumping == DumpFile.IsValid())
	{
		return;
	}

	const double Now = FPlatformTime::Seconds();
	if (bInDumping)
	{
		// With milliseconds, so a dump stopped and started again in the same second does not overwrite the first.
		const FString Path = FPaths::ProjectLogDir() / FString::Printf(TEXT("IasStreamingDump-%s.jsonl"), *FDateTime::Now().ToString(TEXT("%Y.%m.%d-%H.%M.%S.%s")));
		// Readable while it is written, so a run can be checked as it goes.
		DumpFile.Reset(IFileManager::Get().CreateFileWriter(*Path, FILEWRITE_AllowRead));
		if (!DumpFile)
		{
			UE_LOGF(LogIasStreamingVisualizer, Warning, "Could not create the IAS streaming dump file %ls.", *Path);
			return;
		}
		DumpStartTime = Now;
		DumpNextCameraTime = Now;
		DumpNextStatsTime = Now + Dump::StatsSeconds;
		// So the first tick writes a filter record, and the requests already in flight.
		DumpFilterSerial = 0;
		bDumpBackfillPending = true;

		FString Record = BeginDumpRecord(TEXT("start"), Now);
		Record.Appendf(TEXT(",\"v\":%d"), Dump::Version);
		Dump::AppendStringField(Record, TEXT("engine"), FEngineVersion::Current().ToString());
		Dump::AppendStringField(Record, TEXT("build"), FApp::GetBuildVersion());
		Dump::AppendStringField(Record, TEXT("platform"), ANSI_TO_TCHAR(FPlatformProperties::IniPlatformName()));
		// The settings that shape what streams and what the dump sees, so runs can be compared.
		static const TCHAR* const SettingNames[] =
		{
			TEXT("ias.HttpRateLimitKiBPerSecond"),
			TEXT("iax.HttpSortRequestsByType"),
			TEXT("r.Streaming.PoolSize"),
			TEXT("r.Streaming.HiddenPrimitiveScale"),
			TEXT("r.Streaming.Texture.IoDispatcherPriority"),
			TEXT("r.Streaming.Texture.PrioritizedIoDispatcherPriority"),
			TEXT("ias.StreamingVisualizer.Labels.Show"),
			TEXT("ias.StreamingVisualizer.MiniMap.Show"),
			TEXT("ias.StreamingVisualizer.Dump.CameraSeconds"),
		};
		Record.Append(TEXT(",\"cvars\":{"));
		bool bFirstSetting = true;
		for (const TCHAR* SettingName : SettingNames)
		{
			if (const IConsoleVariable* Setting = IConsoleManager::Get().FindConsoleVariable(SettingName))
			{
				Record.Append(bFirstSetting ? TEXT("") : TEXT(","));
				bFirstSetting = false;
				Dump::AppendString(Record, SettingName);
				Record.AppendChar(TEXT(':'));
				Dump::AppendString(Record, Setting->GetString());
			}
		}
		Record.AppendChar(TEXT('}'));
		WriteDumpLine(Record);
		UE_LOGF(LogIasStreamingVisualizer, Display, "IAS streaming dump started: %ls", *FPaths::ConvertRelativePathToFull(Path));
	}
	else
	{
		WriteDumpStatsRecord(Now);
		FString Record = BeginDumpRecord(TEXT("end"), Now);
		WriteDumpLine(Record);
		DumpFile->Close();
		DumpFile.Reset();

		// Records only wait for the filter within a tick, and the dump is stopped between ticks, so none are lost here.
		PendingDumpRecords.Empty();
		DumpWrittenReads.Empty();
		DumpedAssets.Empty();
		DumpComponentIds.Empty();
		NextDumpComponentId = 1;
		DumpViews.Empty();
		DumpViewsThisFrame.Empty();
		DumpWrittenViews.Empty();
		DumpAssetStates.Empty();
		DumpComponentStates.Empty();
		UE_LOGF(LogIasStreamingVisualizer, Display, "IAS streaming dump finished.");
	}
}

void FIoStoreOnDemandStreamingVisualizer::TickDump(double Now)
{
	using namespace StreamingVisualizer;

	if (!DumpFile)
	{
		return;
	}

	CSV_SCOPED_TIMING_STAT(IasVisualizer, TickDump);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_TickDump);

	// Requests already in flight when the dump started, so their finishes have an issue to go with. With a filter, the
	// catch-up below writes those of the assets that pass.
	if (bDumpBackfillPending)
	{
		bDumpBackfillPending = false;
		if (FilterFragments.IsEmpty())
		{
			for (const TPair<FInFlightKey, FInFlightRequest>& Pair : InFlightRequests)
			{
				// Identical reads share the key, so only the ones whose issue is not written yet.
				const int32 NumMissing = Pair.Value.Count - DumpWrittenReads.FindRef(Pair.Key);
				if (Pair.Value.IssueTime < Now && NumMissing > 0)
				{
					QueueDumpLateRequest(Pair.Key, Pair.Value, NumMissing);
				}
			}
		}
	}

	if (!FilterFragments.IsEmpty())
	{
		CSV_SCOPED_TIMING_STAT(IasVisualizer, DumpFilterRecords);

		// Components gathered since the events were processed this tick can let more assets through.
		HudFilterMatches.Reset();

		// An asset that first passes now has its requests already in flight written first, so its records start with them.
		TArray<FPendingDumpRecord> TickRecords;
		Swap(TickRecords, PendingDumpRecords);
		// Issues made this tick and not yet decided, so the catch-up does not write them a second time.
		TMap<FInFlightKey, int32> TickIssues;
		for (const FPendingDumpRecord& Pending : TickRecords)
		{
			if (Pending.Role == EDumpReadRole::Issue)
			{
				++TickIssues.FindOrAdd(Pending.Read);
			}
		}
		for (const TPair<FInFlightKey, FInFlightRequest>& Pair : InFlightRequests)
		{
			const FInFlightRequest& InFlight = Pair.Value;
			if (InFlight.Asset == FObjectKey() || InFlight.IssueTime >= Now || DumpedAssets.Contains(InFlight.Asset))
			{
				continue;
			}
			// Identical reads share the key, so only the ones whose issue is neither written nor about to be.
			const int32 NumMissing = InFlight.Count - DumpWrittenReads.FindRef(Pair.Key) - TickIssues.FindRef(Pair.Key);
			if (NumMissing > 0 && PassesFilter(InFlight.Asset))
			{
				QueueDumpLateRequest(Pair.Key, InFlight, NumMissing);
			}
		}
		PendingDumpRecords.Append(MoveTemp(TickRecords));

		// Decided after one tick, so a finished request whose matching component is gathered later is dropped (dump without a
		// filter to keep it). To keep it here: hold records a few seconds, skip held reads in the catch-up, have readers sort by "s".
		for (FPendingDumpRecord& Pending : PendingDumpRecords)
		{
			// A read whose issue was written is finished in the file too, even if the filter changed since.
			const bool bFinishesWrittenRead = Pending.Role == EDumpReadRole::Finish && DumpWrittenReads.Contains(Pending.Read);
			if (bFinishesWrittenRead || PassesDumpFilter(Pending.Asset))
			{
				WriteDumpRecord(Pending);
			}
		}
		PendingDumpRecords.Reset();
	}

	if (!DumpViewsThisFrame.IsEmpty())
	{
		Swap(DumpViews, DumpViewsThisFrame);
		DumpViewsThisFrame.Reset();
	}
	if (GIasStreamingVisualizerDumpCameraSeconds >= 0.0f && Now >= DumpNextCameraTime)
	{
		DumpNextCameraTime = Now + double(GIasStreamingVisualizerDumpCameraSeconds);
		WriteDumpCameraRecord(Now);
	}
	UpdateDumpAssets(Now);
	if (Now >= DumpNextStatsTime)
	{
		DumpNextStatsTime = Now + Dump::StatsSeconds;
		WriteDumpStatsRecord(Now);
	}

	// Once a second, so a run that crashes or is killed keeps all but its last second. Every tick cost 4-5 ms a frame on
	// Switch, where the file is written to the host PC.
	if (Now >= DumpNextFlushTime)
	{
		CSV_SCOPED_TIMING_STAT(IasVisualizer, DumpFlush);
		DumpNextFlushTime = Now + Dump::FlushSeconds;
		DumpFile->Flush();
	}
}

void FIoStoreOnDemandStreamingVisualizer::UpdateDumpFilter(double Now)
{
	using namespace StreamingVisualizer;

	if (!DumpFile || DumpFilterSerial == FilterSerial)
	{
		return;
	}
	DumpFilterSerial = FilterSerial;
	// Assets the old filter let through are decided again.
	DumpedAssets.Reset();
	FString Record = BeginDumpRecord(TEXT("filter"), Now);
	Dump::AppendStringField(Record, TEXT("filter"), FString::Join(FilterFragments, TEXT("+")));
	WriteDumpLine(Record);
}

void FIoStoreOnDemandStreamingVisualizer::QueueDumpLateRequest(const FInFlightKey& Key, const FInFlightRequest& InFlight, int32 NumReads)
{
	FOnDemandDebugStreamingRequestParams Event;
	Event.ChunkId = Key.ChunkId;
	Event.Offset = Key.Offset;
	Event.Size = Key.Size;
	Event.HttpRequestId = InFlight.HttpRequestId;
	Event.HttpRangeMin = InFlight.HttpRangeMin;
	Event.HttpRangeMax = InFlight.HttpRangeMax;
	Event.Priority = InFlight.Priority;
	// One record per read, as identical reads share the key.
	for (int32 ReadIndex = 0; ReadIndex < NumReads; ++ReadIndex)
	{
		QueueDumpRequest(Event, { Cast<UStreamableRenderAsset>(InFlight.Asset.ResolveObjectPtr()), InFlight.MipIndex }, InFlight.IssueTime, 0, EDumpRequestKind::Late);
	}
}

FString FIoStoreOnDemandStreamingVisualizer::BeginDumpRecord(const TCHAR* Type, double Time) const
{
	return FString::Printf(TEXT("{\"t\":\"%s\",\"f\":%llu,\"s\":%.3f"), Type, uint64(GFrameCounter), Time - DumpStartTime);
}

void FIoStoreOnDemandStreamingVisualizer::WriteDumpLine(FString& Record)
{
	Record.Append(TEXT("}\n"));
	const FTCHARToUTF8 Utf8(*Record);
	DumpFile->Serialize(const_cast<void*>(static_cast<const void*>(Utf8.Get())), Utf8.Length());
}

void FIoStoreOnDemandStreamingVisualizer::QueueDumpRecord(const UStreamableRenderAsset* Asset, FString&& Record, const FInFlightKey& Read, EDumpReadRole Role)
{
	FPendingDumpRecord Pending{ FObjectKey(Asset), MoveTemp(Record), Read, Role };
	if (FilterFragments.IsEmpty())
	{
		WriteDumpRecord(Pending);
		return;
	}
	PendingDumpRecords.Add(MoveTemp(Pending));
}

void FIoStoreOnDemandStreamingVisualizer::WriteDumpRecord(FPendingDumpRecord& Pending)
{
	WriteDumpLine(Pending.Record);
	if (Pending.Role == EDumpReadRole::Issue)
	{
		++DumpWrittenReads.FindOrAdd(Pending.Read);
	}
	else if (Pending.Role == EDumpReadRole::Finish)
	{
		int32* NumWritten = DumpWrittenReads.Find(Pending.Read);
		if (NumWritten && --*NumWritten <= 0)
		{
			DumpWrittenReads.Remove(Pending.Read);
		}
	}
}

void FIoStoreOnDemandStreamingVisualizer::QueueDumpRequest(const FOnDemandDebugStreamingRequestParams& Event, const FAttribution& Attribution, double Time, uint32 DurationMs, EDumpRequestKind Kind)
{
	using namespace StreamingVisualizer;

	if (!DumpFile)
	{
		return;
	}

	FString Record = BeginDumpRecord(TEXT("req"), Time);
	Dump::AppendStringField(Record, TEXT("st"), Kind == EDumpRequestKind::Reattributed ? TEXT("reattributed") : Dump::GetStatusName(Event.Status));
	if (Kind == EDumpRequestKind::Deferred)
	{
		Record.Append(TEXT(",\"deferred\":1"));
	}
	else if (Kind == EDumpRequestKind::Late)
	{
		Record.Append(TEXT(",\"late\":1"));
	}

	if (Attribution.Asset)
	{
		Dump::AppendStringField(Record, TEXT("a"), Attribution.Asset->GetPathName());
		if (Attribution.MipIndex != INDEX_NONE)
		{
			Record.Appendf(TEXT(",\"mip\":%d"), Attribution.MipIndex);
		}
	}
	else
	{
		const TWeakObjectPtr<UPackage>* WeakPackage = PackagesById.Find(GetPackageId(Event.ChunkId));
		if (const UPackage* Package = WeakPackage ? WeakPackage->Get() : nullptr)
		{
			Dump::AppendStringField(Record, TEXT("pkg"), Package->GetName());
		}
	}
	Dump::AppendStringField(Record, TEXT("chunk"), LexToString(Event.ChunkId));
	Dump::AppendStringField(Record, TEXT("ct"), LexToString(Event.ChunkId.GetChunkType()));
	// Sending events carry the HTTP range instead.
	if (Event.Size > 0)
	{
		Record.Appendf(TEXT(",\"off\":%llu,\"size\":%llu"), Event.Offset, Event.Size);
	}

	const bool bIssued = Event.Status == EOnDemandDebugStreamingStatus::Issued;
	if (Kind != EDumpRequestKind::Reattributed)
	{
		if (Event.HttpRequestId != 0)
		{
			Record.Appendf(TEXT(",\"http\":%u"), Event.HttpRequestId);
		}
		if (Event.HttpRangeMax > Event.HttpRangeMin)
		{
			Record.Appendf(TEXT(",\"rng\":[%u,%u]"), Event.HttpRangeMin, Event.HttpRangeMax);
		}
		if (bIssued || Event.Status == EOnDemandDebugStreamingStatus::PriorityChanged)
		{
			Record.Appendf(TEXT(",\"pri\":%d"), Event.Priority);
		}
		if (!bIssued && Event.Status != EOnDemandDebugStreamingStatus::SendingHttp && Event.Status != EOnDemandDebugStreamingStatus::PriorityChanged)
		{
			Record.Appendf(TEXT(",\"ms\":%u"), DurationMs);
		}
	}
	// What the streamer wanted of the asset when it asked for the data.
	if (Attribution.Asset && (bIssued || Kind == EDumpRequestKind::Reattributed))
	{
		Dump::AppendAssetStateField(Record, *Attribution.Asset);
		Dump::AppendRenderTimeField(Record, *Attribution.Asset);
	}

	const bool bFinished = Event.Status == EOnDemandDebugStreamingStatus::CompletedHttp || Event.Status == EOnDemandDebugStreamingStatus::CompletedCache
		|| Event.Status == EOnDemandDebugStreamingStatus::Failed || Event.Status == EOnDemandDebugStreamingStatus::Canceled;
	const EDumpReadRole Role = Kind == EDumpRequestKind::Reattributed ? EDumpReadRole::None
		: bIssued ? EDumpReadRole::Issue : bFinished ? EDumpReadRole::Finish : EDumpReadRole::None;
	QueueDumpRecord(Attribution.Asset, MoveTemp(Record), { Event.ChunkId, Event.Offset, Event.Size }, Role);
}

void FIoStoreOnDemandStreamingVisualizer::QueueDumpAbandoned(const FTrackedAsset& Tracked, double Now)
{
	using namespace StreamingVisualizer;

	if (!DumpFile)
	{
		return;
	}

	const FAbandonedStreamIn& Abandoned = Tracked.Abandoned;
	const UStreamableRenderAsset* Asset = Tracked.Asset.Get();
	FString Record = BeginDumpRecord(TEXT("abandon"), Now);
	if (Asset)
	{
		Dump::AppendStringField(Record, TEXT("a"), Asset->GetPathName());
	}
	Dump::AppendIntArrayField(Record, TEXT("canceled"), Abandoned.CanceledMips);
	Dump::AppendIntArrayField(Record, TEXT("dropped"), Abandoned.DroppedMips);
	Record.Appendf(TEXT(",\"other\":%d,\"bytes\":%llu,\"ms\":%.0f"), Abandoned.NumOtherCanceled, Abandoned.DroppedBytes,
		FMath::Max(0.0, (Abandoned.LastActivityTime - Abandoned.StartTime) * 1000.0));
	QueueDumpRecord(Asset, MoveTemp(Record), FInFlightKey(), EDumpReadRole::None);
}

bool FIoStoreOnDemandStreamingVisualizer::PassesDumpFilter(const FObjectKey& AssetKey)
{
	if (FilterFragments.IsEmpty() || DumpedAssets.Contains(AssetKey))
	{
		return true;
	}
	if (AssetKey == FObjectKey() || !PassesFilter(AssetKey))
	{
		return false;
	}
	DumpedAssets.Add(AssetKey);
	return true;
}

int32 FIoStoreOnDemandStreamingVisualizer::GetDumpComponentId(const FObjectKey& Key, const FOverlayComponent& Entry, double Now)
{
	using namespace StreamingVisualizer;

	if (const int32* ExistingId = DumpComponentIds.Find(Key))
	{
		return *ExistingId;
	}
	const int32 Id = NextDumpComponentId++;
	DumpComponentIds.Add(Key, Id);

	const UPrimitiveComponent* Component = Entry.Component.Get();
	FString Record = BeginDumpRecord(TEXT("comp"), Now);
	Record.Appendf(TEXT(",\"id\":%d"), Id);
	if (Component)
	{
		Dump::AppendStringField(Record, TEXT("path"), Component->GetPathName());
		if (const AActor* Owner = Component->GetOwner())
		{
			Dump::AppendStringField(Record, TEXT("owner"), Owner->GetName());
			Dump::AppendStringField(Record, TEXT("class"), Owner->GetClass()->GetPathName());
		}
		if (const UStreamableRenderAsset* MeshAsset = Overlay::GetComponentMesh(*Component))
		{
			Dump::AppendStringField(Record, TEXT("mesh"), MeshAsset->GetPathName());
		}
		Dump::AppendVectorField(Record, TEXT("o"), Component->Bounds.Origin);
		Dump::AppendVectorField(Record, TEXT("e"), Component->Bounds.BoxExtent);
	}
	Record.Append(TEXT(",\"assets\":["));
	bool bFirstAsset = true;
	for (const TWeakObjectPtr<UStreamableRenderAsset>& WeakAsset : Entry.Assets)
	{
		if (const UStreamableRenderAsset* Asset = WeakAsset.Get())
		{
			if (!bFirstAsset)
			{
				Record.AppendChar(TEXT(','));
			}
			bFirstAsset = false;
			Dump::AppendString(Record, Asset->GetPathName());
		}
	}
	Record.AppendChar(TEXT(']'));
	WriteDumpLine(Record);
	return Id;
}

void FIoStoreOnDemandStreamingVisualizer::WriteDumpCameraRecord(double Now)
{
	using namespace StreamingVisualizer;

	// Only when a view moved, turned or zoomed, or a split screen view came or went.
	bool bChanged = DumpViews.Num() != DumpWrittenViews.Num();
	for (int32 ViewIndex = 0; !bChanged && ViewIndex < DumpViews.Num(); ++ViewIndex)
	{
		const FDumpView& View = DumpViews[ViewIndex];
		const FDumpView& Written = DumpWrittenViews[ViewIndex];
		bChanged = FVector::DistSquared(View.Location, Written.Location) > FMath::Square(Dump::CameraMoveThreshold)
			|| !View.Rotation.Equals(Written.Rotation, Dump::CameraTurnThreshold) || FMath::Abs(View.FOV - Written.FOV) > Dump::CameraTurnThreshold;
	}
	if (!bChanged)
	{
		return;
	}
	DumpWrittenViews = DumpViews;

	FString Record = BeginDumpRecord(TEXT("cam"), Now);
	Record.Append(TEXT(",\"views\":["));
	for (int32 ViewIndex = 0; ViewIndex < DumpViews.Num(); ++ViewIndex)
	{
		const FDumpView& View = DumpViews[ViewIndex];
		Record.Appendf(TEXT("%s{\"loc\":[%.0f,%.0f,%.0f],\"rot\":[%.1f,%.1f,%.1f],\"fov\":%.1f}"), ViewIndex == 0 ? TEXT("") : TEXT(","),
			View.Location.X, View.Location.Y, View.Location.Z, View.Rotation.Pitch, View.Rotation.Yaw, View.Rotation.Roll, View.FOV);
	}
	Record.AppendChar(TEXT(']'));
	WriteDumpLine(Record);
}

void FIoStoreOnDemandStreamingVisualizer::UpdateDumpAssets(double Now)
{
	using namespace StreamingVisualizer;

	CSV_SCOPED_TIMING_STAT(IasVisualizer, UpdateDumpAssets);
	TRACE_CPUPROFILER_EVENT_SCOPE(IasVisualizer_UpdateDumpAssets);

	// Each streaming asset with its nearest components, which says what was around the view and what the streamer wanted.
	// Checked every tick but written only when it changes, so nothing is lost between samples and nothing is repeated.
	struct FViewComponent
	{
		FObjectKey Key;
		FOverlayComponent* Entry = nullptr;
		double DistanceSquared = 0.0;
	};
	TArray<FViewComponent> AssetComponents;
	FDumpAssetValues Values;
	// To the nearest view, so split screen views each keep the components near them.
	auto GetViewDistanceSquared = [this](const FVector& Location)
	{
		double NearestSquared = DumpViews.IsEmpty() ? 0.0 : TNumericLimits<double>::Max();
		for (const FDumpView& View : DumpViews)
		{
			NearestSquared = FMath::Min(NearestSquared, FVector::DistSquared(Location, View.Location));
		}
		return NearestSquared;
	};
	++DumpUpdateSerial;

	for (const TPair<FObjectKey, FTrackedAsset>& Pair : TrackedAssets)
	{
		const UStreamableRenderAsset* Asset = Pair.Value.Asset.Get();
		if (!Asset || !PassesDumpFilter(Pair.Key))
		{
			continue;
		}

		AssetComponents.Reset();
		if (const TArray<FObjectKey, TInlineAllocator<4>>* Components = ComponentsByAsset.Find(Pair.Key))
		{
			for (const FObjectKey& ComponentKey : *Components)
			{
				FOverlayComponent* Entry = OverlayComponents.Find(ComponentKey);
				const UPrimitiveComponent* Component = Entry ? Entry->Component.Get() : nullptr;
				if (!Component || !PassesFilter(*Entry))
				{
					continue;
				}
				AssetComponents.Add({ ComponentKey, Entry, GetViewDistanceSquared(Component->Bounds.Origin) });
			}
		}
		// Only the nearest are kept when there are too many. Their order does not matter, as their ids are sorted below.
		const int32 NumComponents = AssetComponents.Num();
		if (NumComponents > Dump::MaxComponentsPerAsset)
		{
			Algo::Sort(AssetComponents, [](const FViewComponent& A, const FViewComponent& B)
			{
				return A.DistanceSquared < B.DistanceSquared;
			});
			AssetComponents.SetNum(Dump::MaxComponentsPerAsset, EAllowShrinking::No);
		}

		// The values compared to find a change, kept as numbers since formatting them every tick costs milliseconds on
		// consoles. Ids sorted, so a change in which are nearest is a change but a change in their order is not.
		const FStreamableRenderResourceState ResourceState = Asset->GetStreamableResourceState();
		Values.Pending = Pair.Value.PendingIasRequests;
		Values.Sending = Pair.Value.SendingIasRequests;
		Values.ResidentLODs = ResourceState.NumResidentLODs;
		Values.RequestedLODs = ResourceState.NumRequestedLODs;
		Values.WantedLODs = Asset->GetCachedNumWantedLODs();
		Values.LODBias = Asset->GetCachedLODBias();
		Values.bForced = Asset->ShouldMipLevelsBeForcedResident();
		Values.ComponentIds.Reset();
		for (const FViewComponent& ViewComponent : AssetComponents)
		{
			Values.ComponentIds.Add(GetDumpComponentId(ViewComponent.Key, *ViewComponent.Entry, Now));
		}
		Values.ComponentIds.Sort();

		FDumpAssetState& State = DumpAssetStates.FindOrAdd(Pair.Key);
		State.UpdateSerial = DumpUpdateSerial;
		if (!State.bWritten || !(State.Values == Values))
		{
			if (State.Path.IsEmpty())
			{
				State.Path = Asset->GetPathName();
			}
			FString Record = BeginDumpRecord(TEXT("asset"), Now);
			Dump::AppendStringField(Record, TEXT("a"), State.Path);
			Record.Appendf(TEXT(",\"pend\":%d,\"send\":%d"), Values.Pending, Values.Sending);
			Dump::AppendAssetStateField(Record, *Asset);
			Dump::AppendIntArrayField(Record, TEXT("c"), Values.ComponentIds);
			// Not compared, as they change most ticks: the components the overlay knows come and go as they are rendered.
			Record.Appendf(TEXT(",\"nc\":%d"), NumComponents);
			Dump::AppendRenderTimeField(Record, *Asset);
			if (!DumpViews.IsEmpty() && !AssetComponents.IsEmpty())
			{
				double NearestSquared = AssetComponents[0].DistanceSquared;
				for (const FViewComponent& ViewComponent : AssetComponents)
				{
					NearestSquared = FMath::Min(NearestSquared, ViewComponent.DistanceSquared);
				}
				Record.Appendf(TEXT(",\"d\":%.0f"), FMath::Sqrt(NearestSquared));
			}
			WriteDumpLine(Record);
			State.Values = Values;
			State.bWritten = true;
		}

		// Where each listed component is, written when it moves, grows or shrinks, or its rendering changes.
		for (const FViewComponent& ViewComponent : AssetComponents)
		{
			const UPrimitiveComponent* Component = ViewComponent.Entry->Component.Get();
			const FVector& Location = Component->Bounds.Origin;
			const double Radius = Component->Bounds.SphereRadius;
			const bool bVisible = Component->WasRecentlyRendered(0.1f);
			FDumpComponentState* ComponentState = DumpComponentStates.Find(ViewComponent.Key);
			if (!ComponentState || ComponentState->bVisible != bVisible
				|| FVector::DistSquared(ComponentState->Location, Location) > FMath::Square(Dump::ComponentMoveThreshold)
				|| FMath::Abs(ComponentState->Radius - Radius) > Dump::ComponentMoveThreshold)
			{
				ComponentState = &DumpComponentStates.Add(ViewComponent.Key, { Location, Radius, bVisible });
				FString Record = BeginDumpRecord(TEXT("cpos"), Now);
				Record.Appendf(TEXT(",\"id\":%d"), DumpComponentIds.FindChecked(ViewComponent.Key));
				Dump::AppendVectorField(Record, TEXT("loc"), Location);
				Record.Appendf(TEXT(",\"r\":%.0f,\"vis\":%d"), Radius, bVisible ? 1 : 0);
				WriteDumpLine(Record);
			}
			ComponentState->UpdateSerial = DumpUpdateSerial;
		}
	}

	// Assets no longer listed, because they stopped streaming or the filter changed, say so once.
	for (TMap<FObjectKey, FDumpAssetState>::TIterator It = DumpAssetStates.CreateIterator(); It; ++It)
	{
		if (It.Value().UpdateSerial != DumpUpdateSerial)
		{
			FString Record = BeginDumpRecord(TEXT("asset"), Now);
			Dump::AppendStringField(Record, TEXT("a"), It.Value().Path);
			Record.Append(TEXT(",\"gone\":1"));
			WriteDumpLine(Record);
			It.RemoveCurrent();
		}
	}
	// Components no longer listed get a new cpos record if they are listed again.
	for (TMap<FObjectKey, FDumpComponentState>::TIterator It = DumpComponentStates.CreateIterator(); It; ++It)
	{
		if (It.Value().UpdateSerial != DumpUpdateSerial)
		{
			It.RemoveCurrent();
		}
	}
}

void FIoStoreOnDemandStreamingVisualizer::WriteDumpStatsRecord(double Now)
{
	using namespace StreamingVisualizer;
	using namespace UE::Analytics::Streaming;

	FString Record = BeginDumpRecord(TEXT("stats"), Now);
	Record.Appendf(TEXT(",\"pend\":%d,\"inflight\":%d,\"tracked\":%d,\"deferred\":%d,\"http\":[%llu,%llu],\"cache\":[%llu,%llu],\"failed\":%llu,\"canceled\":%llu,\"dropped\":%u"),
		PendingIasRequests, InFlightRequests.Num(), TrackedAssets.Num(), DeferredEvents.Num(), NumHttpCompleted, HttpBytes, NumCacheCompleted, CacheBytes,
		NumFailed, NumCanceled, DroppedEventsTotal);
	// The share of each kind of asset below the detail the streamer wants, as on the HUD, while the sampler publishes it.
	if (FStreamingQualitySamplerConfig::Get().bEnabled && IStreamingManager::Get().IsRenderAssetStreamingEnabled(EStreamableRenderAssetType::None))
	{
		Record.Append(TEXT(",\"wanting\":{"));
		bool bFirstSlot = true;
		for (int32 SlotIndex = 0; SlotIndex < int32(EStreamingQualitySlot::Num); ++SlotIndex)
		{
			const EStreamingQualitySlot Slot = EStreamingQualitySlot(SlotIndex);
			const FStreamingResidencyStats Residency = GetStreamingQualityStats(Slot).LastResidencySample;
			if (Residency.NumTracked > 0)
			{
				Record.Appendf(TEXT("%s\"%s\":%.3f"), bFirstSlot ? TEXT("") : TEXT(","), Dump::GetQualitySlotName(Slot), Residency.GetWantingRatio());
				bFirstSlot = false;
			}
		}
		Record.AppendChar(TEXT('}'));
	}
	WriteDumpLine(Record);
}

} // namespace UE::IoStore

#endif // UE_IAX_DEBUG_EVENTS_ENABLED
