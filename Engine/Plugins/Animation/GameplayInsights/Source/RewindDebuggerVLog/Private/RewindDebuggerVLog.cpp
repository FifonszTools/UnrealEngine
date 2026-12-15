// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RewindDebuggerVLog.h"

#include "Application/ThrottleManager.h"
#include "Common/ProviderLock.h"
#include "Debug/DebugDrawService.h"
#include "Editor/EditorEngine.h"
#include "Engine/Canvas.h"
#include "Engine/World.h"
#include "FindInBlueprintManager.h"
#include "HAL/IConsoleManager.h"
#include "IGameplayProvider.h"
#include "IRewindDebugger.h"
#include "IVisualLoggerProvider.h"
#include "ObjectTrace.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "RewindDebuggerVLogSettings.h"
#include "ToolMenus.h"
#include "TraceServices/Model/Frames.h"
#include "Templates/UniquePtr.h"
#include "VisualLogEntryRenderer.h"
#include "VisualLoggerShaderPipeline.h"
#include "VisualLogger/VisualLogger.h"
#include "VisualLogger/VisualLoggerSettings.h"
#include "VisualLogger/VisualLoggerTypes.h"
#include "VisualLogger/VisualLoggerUserSettings.h"
#include "VLogRenderingActor.h"
#include "Widgets/LogCategoryVerbositySelector.h"

#define LOCTEXT_NAMESPACE "RewindDebuggerVLog"

namespace UE::RewindDebugger::VLog
{
const FName MenuSectionName("Visual Logger");
const FName CategoriesMenuName("RewindDebugger.CategoriesMenu");

TAutoConsoleVariable<int32> CVarRewindDebuggerVLogRenderUseActor(TEXT("RewindDebugger.DebugRender.UseVLogActor")
	, 0
	, TEXT("Use actor based debug renderer for visual logs (legacy)"));

/**
 * RAII Slate-throttle bracket scoped to a widget's lifetime.
 * Wrap any menu content whose interactive controls drive runtime state outside the menu
 * (here, the level viewport's debug-draw output) so the editor keeps redrawing while the user adjusts those controls.
 * Construct disables the throttle; destructor restores it.
 *
 * Lifetime caveat: Slate widget destruction is tied to the deferred-cleanup pipeline, not the menu close event itself.
 * The throttle is therefore disabled from "menu open" until "Slate frees the widget"
 * - viewport keeps redrawing for a brief tail after the menu closes, then settles back to throttled.
 * Reentrant DisableThrottle calls are safely refcounted by FSlateThrottleManager, so overlapping menu lifetimes do not strand the throttle in the wrong state.
 */
class SMenuThrottleGuard : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SMenuThrottleGuard) {}
		SLATE_DEFAULT_SLOT(FArguments, Content)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs)
	{
		FSlateThrottleManager::Get().DisableThrottle(true);
		ChildSlot
		[
			InArgs._Content.Widget
		];
	}

	virtual ~SMenuThrottleGuard() override
	{
		FSlateThrottleManager::Get().DisableThrottle(false);
	}
};

#if UE_DEBUG_RECORDING_USING_VLOG

// LogLines only: shapes go through IVisualLoggerImmediateRenderSink and would double-draw if captured here.
struct FVLogCanvasEchoPayload
{
	// Owner tracked so ShouldImmediateRenderForOwner can filter HUD text against "Selected Objects Only".
	TWeakObjectPtr<const UObject> Owner;
	TArray<FVisualLogLine> LogLines;
};

// Restores the canvas-text echo path lost in the migration to IVisualLoggerImmediateRenderSink that covered only shapes.
// Single-producer (FVisualLogger::Flush, game-thread) / single-consumer (OnShowDebugInfo, game-thread), so no locking.
class FVLogCanvasEchoDevice : public FVisualLogDevice
{
public:
	virtual void Serialize(const UObject* InOwner, const FName&, const FName&, const FName&, const FVisualLogEntry& InLogEntry) override
	{
		// Per-frame reset bounds Queue when OnShowDebugInfo cannot drain it (no primary view, headless context, etc.).
		// Flush runs once per game-thread frame, so a GFrameCounter delta detected here is sufficient to drop stale entries.
		if (LastSerializeFrame != GFrameCounter)
		{
			Queue.Reset();
			LastSerializeFrame = GFrameCounter;
		}

		if (InLogEntry.LogLines.IsEmpty())
		{
			return;
		}

		// HUD gate + per-Owner selection checked at capture time so gated-off frames skip the LogLines deep copy entirely.
		// Both can flip between capture and the OnShowDebugInfo drain; one frame of staleness is acceptable for a HUD toggle, and the queue is already frame-scoped.
		if (!URewindDebuggerVLogSettings::Get()->bDrawLogEntriesOnHUD || !FVisualLogger::ShouldImmediateRenderForOwner(InOwner))
		{
			return;
		}

		FVLogCanvasEchoPayload& Payload = Queue.Emplace_GetRef();
		Payload.Owner = InOwner;
		Payload.LogLines = InLogEntry.LogLines;
	}

	TArray<FVLogCanvasEchoPayload> Queue;
	uint64 LastSerializeFrame = 0;
};

static TUniquePtr<FVLogCanvasEchoDevice> GCanvasEchoDevice;

#endif // UE_DEBUG_RECORDING_USING_VLOG

} // UE::RewindDebugger::VLog

bool MatchCategoryFilters(const FName& CategoryName, const ELogVerbosity::Type Verbosity)
{
#if UE_DEBUG_RENDERING_ENABLED
	// The display "Filter by verbosity" toggle governs only the per-category verbosity cap; the per-category render enable (bShouldRender) always applies.
	// Matches the immediate path (FVisualLogger::ShouldEmit) so both render paths behave identically.
	const bool bApplyVerbosityCap = FVisualLogger::IsUsingVerbosityFilterWhenRendering();
#else
	constexpr bool bApplyVerbosityCap = false;
#endif // UE_DEBUG_RENDERING_ENABLED
	if (const FVisualLoggerCategoryDisplayState* State = GetDefault<UVisualLoggerUserSettings>()->FindCategoryDisplayState(CategoryName))
	{
		return State->bShouldRender && (!bApplyVerbosityCap || Verbosity <= State->GetRenderingMaxVerbosity());
	}
	return false;
}

void FRewindDebuggerVLog::OnShowDebugInfo(UCanvas* Canvas, APlayerController* Player)
{
	using namespace UE::RewindDebugger::VLog;
	TRACE_CPUPROFILER_EVENT_SCOPE(VLogPerf_OnShowDebugInfo);
	ScreenTextY = 60;
	if (IRewindDebugger* RewindDebugger = IRewindDebugger::Instance())
	{
		if (RewindDebugger->IsPIESimulating())
		{
#if UE_DEBUG_RECORDING_USING_VLOG
			// Drain the canvas-text echo queue (see FVLogCanvasEchoDevice).
			// ViewActor guard ensures only the primary view drains, so secondary editor viewports do not steal the queue.
			if (GCanvasEchoDevice.IsValid()
				&& Canvas != nullptr
				&& Canvas->SceneView != nullptr
				&& Canvas->SceneView->ViewActor.IsSet())
			{
				// The HUD gate and per-Owner selection filter already ran at capture time (FVLogCanvasEchoDevice::Serialize), so everything queued here renders.
				constexpr int32 LogTextScreenMarginX = 20;
				const float InverseDPI = 1.f / Canvas->GetDPIScale();
				UFont* DefaultFont = GEngine->GetMediumFont();
				UFont* Monospace = MonospaceFont.Get();
				for (const FVLogCanvasEchoPayload& Payload : GCanvasEchoDevice->Queue)
				{
					for (const FVisualLogLine& LogLine : Payload.LogLines)
					{
						// Reuses the same display-side filter the trace-replay path uses on pause, so the SLogCategoryFilter UI gates both paths consistently.
						if (!MatchCategoryFilters(LogLine.Category, LogLine.Verbosity))
						{
							continue;
						}
						UFont* Font = (LogLine.bMonospace && Monospace != nullptr) ? Monospace : DefaultFont;
						ScreenTextY += Canvas->Canvas->DrawShadowedString(LogTextScreenMarginX, ScreenTextY, LogLine.Line, Font, LogLine.Color) * InverseDPI;
					}
				}

				// Drain per render pass so the queue does not accumulate; FVLogCanvasEchoDevice::Serialize bounds it further via its own GFrameCounter-based reset.
				GCanvasEchoDevice->Queue.Reset();
			}
#endif // UE_DEBUG_RECORDING_USING_VLOG
		}
		else
		{
			// Bail on the hit-proxy refresh BEFORE the once-per-frame emission gate below: a hit-proxy invocation arriving
			// first would otherwise consume the frame's emission while RenderLogEntry's own hit-proxy check drops the shapes.
			if (UE::VisualLogger::ShaderPipeline::IsHitProxyRefreshPass(Canvas))
			{
				return;
			}

			ObjectsVisited.Empty();
			if (const TraceServices::IAnalysisSession* Session = RewindDebugger->GetAnalysisSession())
			{
				const double CurrentTraceTime = RewindDebugger->CurrentTraceTime();

				bool bFrameFound;
				TraceServices::FFrame CurrentFrame;
				{
					TraceServices::FAnalysisSessionReadScope SessionReadScope(*Session);
					const TraceServices::IFrameProvider& FrameProvider = TraceServices::ReadFrameProvider(*Session);
					bFrameFound = FrameProvider.GetFrameFromTime(TraceFrameType_Game, CurrentTraceTime, CurrentFrame);
				}

				if (bFrameFound)
				{
					if (const IVisualLoggerProvider* VisualLoggerProvider = Session->ReadProvider<IVisualLoggerProvider>("VisualLoggerProvider"))
					{
						// Frame-constant state resolved once per dispatch; RenderLogEntry runs per entry from the enumeration lambdas.
						FReplayRenderContext RenderContext;
						RenderContext.World = RewindDebugger->GetWorldToVisualize();
						RenderContext.DefaultFont = GEngine->GetMediumFont();
						RenderContext.MonospaceFont = MonospaceFont.Get();
						RenderContext.bUseVLogActor = CVarRewindDebuggerVLogRenderUseActor.GetValueOnAnyThread() != 0;
						RenderContext.bRenderLogLines = URewindDebuggerVLogSettings::Get()->bDrawLogEntriesOnHUD;

						// World shapes and labels go to frame-shared pools rendered in every viewport: emit them on the first
						// dispatch of each game frame only, or N VisLog panes would alpha-blend every translucent shape and label N times.
						// HUD log lines are canvas-bound and still draw per viewport.
						RenderContext.bEmitWorldShapes = (LastShapeEmitFrame != GFrameCounter);
						if (RenderContext.bEmitWorldShapes)
						{
							LastShapeEmitFrame = GFrameCounter;
						}

						// Nothing to do for this viewport when shapes already emitted and the HUD text block is off: skip the provider walk entirely.
						if (RenderContext.bEmitWorldShapes || RenderContext.bRenderLogLines)
						{
							TraceServices::FProviderReadScopeLock ProviderReadScope(*VisualLoggerProvider);
							AddLogEntries(RewindDebugger->GetDebuggedObjects(), CurrentFrame.StartTime, CurrentFrame.EndTime, VisualLoggerProvider, Canvas, RenderContext);
							AddRedirectedOwnerLogEntries(CurrentFrame.StartTime, CurrentFrame.EndTime, VisualLoggerProvider, Canvas, RenderContext);
						}

						// The legacy actor is deliberately not a ShaderPipeline timeline source: the module-level "VisLog" dispatch
						// fires BEFORE this callback in the same broadcast (multicast delegates invoke in reverse registration order),
						// so its once-per-frame emission would always read the aggregation this dispatch has not populated yet.
						// Emit the actor's shapes directly instead, right after populating them; under the legacy scene-proxy path
						// (vislog.UseShaderPipeline 0) the proxy rebuild triggered by AddLogEntry renders them and no emit is needed.
						if (RenderContext.bUseVLogActor && RenderContext.bEmitWorldShapes && UE::VisualLogger::ShaderPipeline::IsEnabled())
						{
							if (AVLogRenderingActor* RenderingActor = GetRenderingActor())
							{
								// Key the shapes to the display world so replayed shapes render only in that world's viewports.
								const UWorld* const DisplayWorld = RenderContext.World;
								RenderingActor->IterateDebugShapes([DisplayWorld](const AVisualLoggerRenderingActorBase::FTimelineDebugShapes& Shapes)
									{
										UE::VisualLogger::ShaderPipeline::EmitTimeline(DisplayWorld, Shapes);
									});
							}
						}
					}
				}
			}
		}
	}
}

FRewindDebuggerVLog::~FRewindDebuggerVLog()
{
	using namespace UE::RewindDebugger::VLog;
	UDebugDrawService::Unregister(DelegateHandle);

#if UE_DEBUG_RENDERING_ENABLED
	// Clear the engine-side immediate-render filter so a leftover selection from this session does not gate shapes in a later session.
	FVisualLogger::SetImmediateRenderObjectFilter({}, /*bEnabled*/ false);
#endif // UE_DEBUG_RENDERING_ENABLED

#if UE_DEBUG_RECORDING_USING_VLOG
	if (GCanvasEchoDevice.IsValid())
	{
		FVisualLogger::Get().RemoveDevice(GCanvasEchoDevice.Get());
		GCanvasEchoDevice.Reset();
	}
#endif // UE_DEBUG_RECORDING_USING_VLOG

	if (UToolMenus* Menus = UToolMenus::Get())
	{
		if (UToolMenu* CategoriesMenu = Menus->FindMenu(CategoriesMenuName))
		{
			CategoriesMenu->RemoveSection(MenuSectionName);
		}
	}

	if (ToolMenuRegistrationHandle.IsValid())
	{
		UToolMenus::UnRegisterStartupCallback(ToolMenuRegistrationHandle);
	}
}

void FRewindDebuggerVLog::Initialize()
{
	using namespace UE::RewindDebugger::VLog;
	ToolMenuRegistrationHandle = UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateLambda([this]()
		{
			LogCategoryFilterWidget = SNew(UE::RewindDebugger::SLogCategoryFilter);

			UToolMenu* CategoriesMenu = UToolMenus::Get()->ExtendMenu(CategoriesMenuName);
			TWeakPtr<UE::RewindDebugger::SLogCategoryFilter> WeakFilter = LogCategoryFilterWidget;
			CategoriesMenu->AddDynamicSection("Visual Logger", FNewToolMenuDelegate::CreateLambda([WeakFilter](UToolMenu* InMenu)
				{
					if (const TSharedPtr<UE::RewindDebugger::SLogCategoryFilter> Filter = WeakFilter.Pin())
					{
						Filter->RefreshCategoryList();

						FToolMenuSection& Section = InMenu->AddSection("Visual Logger");

						// Wrap the filter widget in SMenuThrottleGuard so Slate's idle throttle is disabled for the open-to-close lifetime of the menu.
						// This lets the editor viewport redraw at full FPS while the user drags sliders / toggles checkboxes and see live debug-draw updates.
						Section.AddEntry(FToolMenuEntry::InitWidget(
							"VLog Category Filter",
							SNew(SMenuThrottleGuard)
							[
								Filter.ToSharedRef()
							],
							FText::GetEmpty(),
							true,
							true,
							true));
					}
				})
			);
		})
	);

	// Same show flag as the SVisualLogger canvas delegate and the shader-pipeline timeline dispatch, so every VLog draw surface shares one viewport toggle.
	DelegateHandle = UDebugDrawService::Register(TEXT("VisLog"), FDebugDrawDelegate::CreateRaw(this, &FRewindDebuggerVLog::OnShowDebugInfo));

	MonospaceFont = TStrongObjectPtr<UFont>(NewObject<UFont>(GetTransientPackage(), NAME_None, RF_Transient));
	MonospaceFont->FontCacheType = EFontCacheType::Runtime;
	MonospaceFont->RuntimeFontSource = ERuntimeFontSource::CoreStyleDefault;
	MonospaceFont->LegacyFontName = FName("Mono");
	MonospaceFont->LegacyFontSize = 9;

#if UE_DEBUG_RECORDING_USING_VLOG
	// Always-registered: Flush short-circuits while recording is off so Serialize is never invoked then.
	GCanvasEchoDevice = MakeUnique<FVLogCanvasEchoDevice>();
	FVisualLogger::Get().AddDevice(GCanvasEchoDevice.Get());
#endif // UE_DEBUG_RECORDING_USING_VLOG
}

// Per-category gate for the formatted-label (description) text rendered alongside each shape during trace replay.
// False suppresses the description; the shape itself still renders.
// Categories absent from UVisualLoggerUserSettings::DisplayCategoryStates default to no label (matches the "missing-entry = off" semantics used everywhere else in the display side).
bool ShouldRenderLabelForCategory(const FName& CategoryName)
{
	// The per-category label enable always applies; the display "Filter by verbosity" toggle only affects the verbosity cap (handled in MatchCategoryFilters).
	const FVisualLoggerCategoryDisplayState* State = GetDefault<UVisualLoggerUserSettings>()->FindCategoryDisplayState(CategoryName);
	return State != nullptr && State->bRenderLabel;
}

void FRewindDebuggerVLog::RenderLogEntry(const FVisualLogEntry& Entry, UCanvas* Canvas, const FReplayRenderContext& RenderContext)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VLogPerf_RenderLogEntry);
	if (RenderContext.bUseVLogActor)
	{
		// old actor based code path
		// The actor aggregates into the same frame-shared snapshot every viewport renders, so it gets the same once-per-frame gate.
		if (RenderContext.bEmitWorldShapes)
		{
			if (AVLogRenderingActor* RenderingActor = GetRenderingActor())
			{
				RenderingActor->AddLogEntry(Entry);
			}
		}
	}
	else
	{
		FVisualLogEntryRenderer::RenderLogEntry(
			RenderContext.World,
			Entry,
			&MatchCategoryFilters,
			&ShouldRenderLabelForCategory,
			RenderContext.bRenderLogLines,
			RenderContext.bEmitWorldShapes,
			Canvas,
			RenderContext.DefaultFont,
			RenderContext.MonospaceFont,
			ScreenTextY);
	}
}

bool FRewindDebuggerVLog::IsCategoryActive(const FName& Category)
{
	const FVisualLoggerCategoryDisplayState* State = GetDefault<UVisualLoggerUserSettings>()->FindCategoryDisplayState(Category);
	return State != nullptr && State->bShouldRender;
}

void FRewindDebuggerVLog::ToggleCategory(const FName& Category)
{
	UVisualLoggerUserSettings* VisLogSettings = GetMutableDefault<UVisualLoggerUserSettings>();
	bool bCurrentShouldRender = false;
	if (const FVisualLoggerCategoryDisplayState* State = VisLogSettings->FindCategoryDisplayState(Category))
	{
		bCurrentShouldRender = State->bShouldRender;
	}
	AutoRTFM::UnreachableIfClosed();
	VisLogSettings->SetCategoryShouldRender(Category, !bCurrentShouldRender);
}

void FRewindDebuggerVLog::AddLogEntries(
	const TArray<TSharedPtr<FDebugObjectInfo>>& Components,
	const float StartTime,
	const float EndTime,
	const IVisualLoggerProvider* VisualLoggerProvider,
	UCanvas* Canvas,
	const FReplayRenderContext& RenderContext)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(VLogPerf_AddLogEntries);

	auto RenderEntriesInRange = [this, StartTime, EndTime, Canvas, &RenderContext](const IVisualLoggerProvider::VisualLogEntryTimeline& TimelineData)
	{
		TimelineData.EnumerateEvents(StartTime, EndTime,
			[this, StartTime, EndTime, Canvas, &RenderContext](const double InStartTime, double InEndTime, uint32 InDepth, const FVisualLogEntry& LogEntry)
			{
				if (InStartTime >= StartTime && InStartTime <= EndTime)
				{
					RenderLogEntry(LogEntry, Canvas, RenderContext);
				}
				return TraceServices::EEventEnumerate::Continue;
			});
	};

	// Render all entries when the selection filter is off.
	if (!URewindDebuggerVLogSettings::Get()->bSelectedObjectsOnly)
	{
		VisualLoggerProvider->ReadVisualLogEntryTimelines([&RenderEntriesInRange](const IVisualLoggerProvider::VisualLogEntryTimeline& TimelineData)
			{
				RenderEntriesInRange(TimelineData);
				return TraceServices::EEventEnumerate::Continue;
			});
		return;
	}

	// Render only entries associated to the object in the active track hierarchy
	for (const TSharedPtr<FDebugObjectInfo>& ComponentInfo : Components)
	{
		const uint64 ObjectId = ComponentInfo->GetUObjectId();
		if (!ObjectsVisited.Contains(ObjectId))
		{
			ObjectsVisited.Add(ObjectId);
			VisualLoggerProvider->ReadVisualLogEntryTimeline(ObjectId, RenderEntriesInRange);
		}

		AddLogEntries(ComponentInfo->Children, StartTime, EndTime, VisualLoggerProvider, Canvas, RenderContext);
	}
}

void FRewindDebuggerVLog::AddRedirectedOwnerLogEntries(
	const float StartTime,
	const float EndTime,
	const IVisualLoggerProvider* VisualLoggerProvider,
	UCanvas* Canvas,
	const FReplayRenderContext& RenderContext)
{
	// Nothing to add when the selection filter is off: AddLogEntries already enumerated every timeline in that case.
	if (!URewindDebuggerVLogSettings::Get()->bSelectedObjectsOnly)
	{
		return;
	}

	if (RedirectedOwnerIds.IsEmpty())
	{
		return;
	}

	TRACE_CPUPROFILER_EVENT_SCOPE(VLogPerf_AddRedirectedOwnerLogEntries);

	for (const uint64 OwnerId : RedirectedOwnerIds)
	{
		if (ObjectsVisited.Contains(OwnerId))
		{
			continue;
		}
		ObjectsVisited.Add(OwnerId);

		VisualLoggerProvider->ReadVisualLogEntryTimeline(OwnerId,
			[this, StartTime, EndTime, Canvas, &RenderContext](const IVisualLoggerProvider::VisualLogEntryTimeline& TimelineData)
			{
				TimelineData.EnumerateEvents(StartTime, EndTime,
					[this, StartTime, EndTime, Canvas, &RenderContext](const double InStartTime, double InEndTime, uint32 InDepth, const FVisualLogEntry& LogEntry)
					{
						if (InStartTime >= StartTime && InStartTime <= EndTime)
						{
							RenderLogEntry(LogEntry, Canvas, RenderContext);
						}
						return TraceServices::EEventEnumerate::Continue;
					});
			});
	}
}

AVLogRenderingActor* FRewindDebuggerVLog::GetRenderingActor()
{
	if (!VLogActor.IsValid())
	{
		UEditorEngine* EditorEngine = Cast<UEditorEngine>(GEngine);
		if (GIsEditor && EditorEngine && EditorEngine->PlayWorld)
		{
			FActorSpawnParameters SpawnParameters;
			SpawnParameters.ObjectFlags |= RF_Transient;
			VLogActor = EditorEngine->PlayWorld->SpawnActor<AVLogRenderingActor>(SpawnParameters);
		}
	}
	return VLogActor.Get();
}

void FRewindDebuggerVLog::Update(float DeltaTime, IRewindDebugger* RewindDebugger)
{
	// Catch bSelectedObjectsOnly toggles between OnTrackListChanged callbacks; no dedicated settings-change hook is available.
	if (URewindDebuggerVLogSettings::Get()->bSelectedObjectsOnly != LastPushedSelectedObjectsOnly)
	{
		PushSelectionFilterToVisualLogger();
	}
}

void FRewindDebuggerVLog::CollectDebuggedObjectIds(const TArray<TSharedPtr<FDebugObjectInfo>>& Objects)
{
	for (const TSharedPtr<FDebugObjectInfo>& Object : Objects)
	{
		if (Object->Id.IsSet())
		{
			// AddUnique: several tracks can share one object.
			DebuggedObjectIds.AddUnique(Object->GetUObjectId());
		}
		CollectDebuggedObjectIds(Object->Children);
	}
}

void FRewindDebuggerVLog::OnTrackListChanged(IRewindDebugger* RewindDebugger)
{
	DebuggedObjectIds.Reset();
	CollectDebuggedObjectIds(RewindDebugger->GetDebuggedObjects());
	PushSelectionFilterToVisualLogger();
}

void FRewindDebuggerVLog::PushSelectionFilterToVisualLogger()
{
	const bool bSelectedObjectsOnly = URewindDebuggerVLogSettings::Get()->bSelectedObjectsOnly;
	const bool bFilterActive = bSelectedObjectsOnly && !DebuggedObjectIds.IsEmpty();

	// A cross-world counterpart arrives as its own root track, so it is already in DebuggedObjectIds and needs no special case.
	CollectRedirectedOwnerIds();

	// Resolve trace IDs on the editor side to keep trace coupling out of FVisualLogger.
	TArray<TNotNull<const UObject*>, TInlineAllocator<16>> SelectedObjects;
	if (bFilterActive)
	{
		SelectedObjects.Reserve(DebuggedObjectIds.Num());
		for (const uint64 Id : DebuggedObjectIds)
		{
			if (const UObject* Resolved = FObjectTrace::GetObjectFromId(Id))
			{
				SelectedObjects.Add(Resolved);
			}
		}
	}

#if UE_DEBUG_RENDERING_ENABLED
	FVisualLogger::SetImmediateRenderObjectFilter(SelectedObjects, bFilterActive);
#endif // UE_DEBUG_RENDERING_ENABLED
	LastPushedSelectedObjectsOnly = bSelectedObjectsOnly;
}

void FRewindDebuggerVLog::CollectRedirectedOwnerIds()
{
	RedirectedOwnerIds.Reset();

	if (!URewindDebuggerVLogSettings::Get()->bSelectedObjectsOnly)
	{
		return;
	}

	// Tracked owners are already walked by AddLogEntries; only ids the track tree never surfaces need the extra pass.
	auto AddOwner = [this](const uint64 OwnerId)
	{
		if (OwnerId != 0 && !DebuggedObjectIds.Contains(OwnerId))
		{
			RedirectedOwnerIds.AddUnique(OwnerId);
		}
	};

	// Trace-native pass: pawn possession is recorded, so this resolves from the session alone and works when replaying a saved trace.
	// Resolved at the scrub time of the last selection push, so scrubbing across a repossession keeps the old controller until the track is re-selected.
	IRewindDebugger* RewindDebugger = IRewindDebugger::Instance();
	const TraceServices::IAnalysisSession* Session = RewindDebugger != nullptr ? RewindDebugger->GetAnalysisSession() : nullptr;
	if (Session != nullptr)
	{
		if (const IGameplayProvider* GameplayProvider = Session->ReadProvider<IGameplayProvider>(IGameplayProvider::ProviderName))
		{
			TraceServices::FProviderReadScopeLock GameplayReadScope(*GameplayProvider);
			const double CurrentTime = RewindDebugger->CurrentTraceTime();
			for (const uint64 Id : DebuggedObjectIds)
			{
				AddOwner(GameplayProvider->FindPossessingController(Id, CurrentTime));
			}
		}
	}

#if UE_DEBUG_RECORDING_ENABLED && OBJECT_TRACE_ENABLED
	// Live pass for redirects the trace never describes - components to their actor, senses to the perception system.
	// Needs the objects alive, so it contributes nothing when replaying a trace file.
	for (const uint64 Id : DebuggedObjectIds)
	{
		const UObject* const Tracked = FObjectTrace::GetObjectFromId(Id);
		if (Tracked == nullptr)
		{
			continue;
		}

		const UObject* const Terminal = FVisualLogger::FindRedirection(Tracked);
		if (Terminal == nullptr || Terminal == Tracked)
		{
			continue;
		}

		AddOwner(FObjectTrace::GetObjectId(Terminal));
	}
#endif // UE_DEBUG_RECORDING_ENABLED && OBJECT_TRACE_ENABLED
}

#undef LOCTEXT_NAMESPACE
