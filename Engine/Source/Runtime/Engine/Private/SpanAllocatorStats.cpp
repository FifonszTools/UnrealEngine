// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SpanAllocatorStatsRegistry.h"

#if SPAN_ALLOCATOR_STATS

#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "Debug/DebugDrawService.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "CanvasItem.h"
#include "RenderingThread.h"

DEFINE_LOG_CATEGORY_STATIC(LogSpanAllocatorStats, Display, All);

static TAutoConsoleVariable<FString> CVarSpanAllocatorStatsFilter(
	TEXT("SpanAllocator.Stats.Filter"),
	TEXT(""),
	TEXT("Case-insensitive substring filter on allocator name for the on-screen span allocator stats. Empty = show all."),
	ECVF_Default);

static TAutoConsoleVariable<int32> CVarSpanAllocatorStatsAllScenes(
	TEXT("SpanAllocator.Stats.AllScenes"),
	0,
	TEXT("0: show only primary scenes (main game/PIE world and main editor viewport).\n")
	TEXT("1: also show preview/thumbnail scenes (material editor, asset previews, etc.)."),
	ECVF_Default);

// Per-allocator label with the scene context appended, e.g. "GPUScene.InstanceSceneData [Editor]".
static FString MakeSpanAllocatorStatsLabel(const FSpanAllocatorStatsRegistry::FEntry& Entry)
{
	return Entry.Context.IsNone()
		? Entry.Name.ToString()
		: FString::Printf(TEXT("%s [%s]"), *Entry.Name.ToString(), *Entry.Context.ToString());
}

//////////////////////////////////////////////////////////////////////////
// On-screen overlay

class FSpanAllocatorStatsDisplay
{
public:
	static FSpanAllocatorStatsDisplay& Get()
	{
		static FSpanAllocatorStatsDisplay Display;
		return Display;
	}

	void SetEnabled(bool bEnabled)
	{
		if (bEnabled && !DrawHandle.IsValid())
		{
			// "Rendering" (not "Game") so the overlay shows in the editor viewport too, not just PIE/standalone.
			DrawHandle = UDebugDrawService::Register(TEXT("Rendering"),
				FDebugDrawDelegate::CreateRaw(this, &FSpanAllocatorStatsDisplay::Draw));
		}
		else if (!bEnabled && DrawHandle.IsValid())
		{
			UDebugDrawService::Unregister(DrawHandle);
			DrawHandle.Reset();
		}
	}

private:
	void Draw(UCanvas* Canvas, APlayerController* /*PC*/)
	{
		if (Canvas == nullptr || GEngine == nullptr)
		{
			return;
		}

		// Allocators mutate on the render thread, so capture there (no race with Consolidate()) and draw last
		// frame's snapshot. Draw() runs per-viewport, so capture at most once per frame.
		static uint64 LastCaptureFrame = MAX_uint64;
		if (LastCaptureFrame != GFrameCounter)
		{
			LastCaptureFrame = GFrameCounter;
			ENQUEUE_RENDER_COMMAND(CaptureSpanAllocatorStats)(
				[](FRHICommandListImmediate&)
				{
					FSpanAllocatorStatsRegistry::Get().CaptureStats();
				});
		}

		const FString Filter = CVarSpanAllocatorStatsFilter.GetValueOnGameThread();
		const bool bPrimaryOnly = CVarSpanAllocatorStatsAllScenes.GetValueOnGameThread() == 0;
		TArray<FSpanAllocatorStatsRegistry::FEntry> Snapshot;
		FSpanAllocatorStatsRegistry::Get().GetSnapshot(Filter, bPrimaryOnly, Snapshot);

		UFont* Font = GEngine->GetSmallFont();
		const float RowHeight = Font->GetMaxCharHeight() + 4.0f;
		const float BarHeight = FMath::Max(6.0f, Font->GetMaxCharHeight() - 2.0f);
		const float BarWidth = 120.0f;

		// Fixed pixel X per column so things line up despite the proportional font; numbers right-align to their edge.
		const float ColName       = 0.0f;
		const float ColUsedRight  = 430.0f;   // "used / max" right-aligned to here
		const float ColUtilBar    = 446.0f;
		const float ColUtilPct    = ColUtilBar + BarWidth + 8.0f;
		const float ColFragBar    = 640.0f;
		const float ColFragPct    = ColFragBar + BarWidth + 8.0f;
		const float ColSpans      = 836.0f;
		const float ColBytes      = 1072.0f;

		const float PanelLeft = 40.0f;
		const float PanelTop = 68.0f;
		const float Pad = 10.0f;
		const float PanelWidth = ColBytes + 200.0f;
		const int32 NumHeaderRows = 2;   // title + column headers
		const float PanelHeight = (NumHeaderRows + Snapshot.Num()) * RowHeight + Pad * 2.0f;

		// Background panel for readability over bright scenes.
		{
			FCanvasTileItem Panel(FVector2D(PanelLeft, PanelTop), FVector2D(PanelWidth, PanelHeight), FLinearColor(0.0f, 0.0f, 0.0f, 0.55f));
			Panel.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(Panel);
		}

		const float OriginX = PanelLeft + Pad;
		const float OriginY = PanelTop + Pad;

		const auto DrawText = [Canvas, Font](float InX, float InY, const FString& Text, const FLinearColor& Color, bool bRightAlign)
		{
			const float DrawX = bRightAlign ? InX - (float)Font->GetStringSize(*Text) : InX;
			FCanvasTextItem Item(FVector2D(DrawX, InY), FText::FromString(Text), Font, Color);
			Item.EnableShadow(FLinearColor::Black);
			Canvas->DrawItem(Item);
		};

		const auto DrawBar = [Canvas](float InX, float InY, float InWidth, float InHeight, float Frac, const FLinearColor& FillColor)
		{
			FCanvasTileItem Track(FVector2D(InX, InY), FVector2D(InWidth, InHeight), FLinearColor(0.15f, 0.15f, 0.15f, 0.85f));
			Track.BlendMode = SE_BLEND_Translucent;
			Canvas->DrawItem(Track);

			const float FillWidth = FMath::Clamp(Frac, 0.0f, 1.0f) * InWidth;
			if (FillWidth > 0.0f)
			{
				FCanvasTileItem Fill(FVector2D(InX, InY), FVector2D(FillWidth, InHeight), FillColor);
				Fill.BlendMode = SE_BLEND_Translucent;
				Canvas->DrawItem(Fill);
			}
		};

		const FLinearColor HeaderColor(0.7f, 0.7f, 0.75f, 1.0f);
		const FLinearColor RowTextColor(0.92f, 0.92f, 0.92f, 1.0f);

		// Title.
		DrawText(OriginX, OriginY, FString::Printf(TEXT("Span Allocator Stats   (%d shown, filter='%s', scenes=%s)"),
			Snapshot.Num(), *Filter, bPrimaryOnly ? TEXT("primary") : TEXT("all")), FLinearColor::White, false);

		// Column headers.
		const float HeaderY = OriginY + RowHeight;
		DrawText(OriginX + ColName,      HeaderY, TEXT("Allocator"),     HeaderColor, false);
		DrawText(OriginX + ColUsedRight, HeaderY, TEXT("used / max"),    HeaderColor, true);
		DrawText(OriginX + ColUtilBar,   HeaderY, TEXT("utilization"),   HeaderColor, false);
		DrawText(OriginX + ColFragBar,   HeaderY, TEXT("fragmentation"), HeaderColor, false);
		DrawText(OriginX + ColSpans,     HeaderY, TEXT("free spans"),    HeaderColor, false);

		for (int32 Index = 0; Index < Snapshot.Num(); ++Index)
		{
			const FSpanAllocatorStatsRegistry::FEntry& Entry = Snapshot[Index];
			const FSpanAllocatorStats& S = Entry.Stats;

			const float RowY = OriginY + (Index + NumHeaderRows) * RowHeight;
			const float BarY = RowY + (RowHeight - BarHeight) * 0.5f;

			// Fragmentation ramps green (none) -> red (heavily fragmented).
			const FLinearColor FragColor = FMath::Lerp(FLinearColor(0.15f, 0.85f, 0.25f), FLinearColor(0.95f, 0.2f, 0.1f),
				FMath::Clamp(S.ExternalFragmentation, 0.0f, 1.0f));

			DrawText(OriginX + ColName, RowY, MakeSpanAllocatorStatsLabel(Entry), RowTextColor, false);
			DrawText(OriginX + ColUsedRight, RowY, FString::Printf(TEXT("%d / %d"), S.AllocatedCount, S.MaxSize), RowTextColor, true);

			DrawBar(OriginX + ColUtilBar, BarY, BarWidth, BarHeight, S.Utilization, FLinearColor(0.25f, 0.55f, 1.0f, 1.0f));
			DrawText(OriginX + ColUtilPct, RowY, FString::Printf(TEXT("%.1f%%"), S.Utilization * 100.0f), RowTextColor, false);

			DrawBar(OriginX + ColFragBar, BarY, BarWidth, BarHeight, S.ExternalFragmentation, FragColor);
			DrawText(OriginX + ColFragPct, RowY, FString::Printf(TEXT("%.1f%%"), S.ExternalFragmentation * 100.0f), FragColor, false);

			DrawText(OriginX + ColSpans, RowY, FString::Printf(TEXT("%d  (largest %d, pending %d)"),
				S.NumFreeSpans, S.LargestFreeSpan, S.NumPendingFreeSpans), RowTextColor, false);

			if (Entry.BytesPerElement > 0)
			{
				DrawText(OriginX + ColBytes, RowY, FString::Printf(TEXT("%s / %s"),
					*FText::AsMemory((uint64)S.AllocatedCount * Entry.BytesPerElement).ToString(),
					*FText::AsMemory((uint64)S.MaxSize * Entry.BytesPerElement).ToString()), RowTextColor, false);
			}
		}
	}

	FDebugDrawerHandle DrawHandle;
};

static void OnSpanAllocatorStatsEnableChanged(IConsoleVariable* Variable)
{
	FSpanAllocatorStatsDisplay::Get().SetEnabled(Variable->GetInt() != 0);
}

static TAutoConsoleVariable<int32> CVarSpanAllocatorStatsEnable(
	TEXT("SpanAllocator.Stats.Enable"),
	0,
	TEXT("Draws the registered FSpanAllocator instances' occupancy and fragmentation on screen. 0=off, 1=on.\n")
	TEXT("Use SpanAllocator.Stats.Filter to restrict which allocators are shown."),
	FConsoleVariableDelegate::CreateStatic(&OnSpanAllocatorStatsEnableChanged),
	ECVF_Default);

static FAutoConsoleCommand GSpanAllocatorStatsListCommand(
	TEXT("SpanAllocator.Stats.List"),
	TEXT("Logs every FSpanAllocator currently registered for stats, with current occupancy and fragmentation."),
	FConsoleCommandDelegate::CreateStatic([]()
	{
		// Capture on the render thread, then block so the logged values are current.
		ENQUEUE_RENDER_COMMAND(CaptureSpanAllocatorStatsForLog)(
			[](FRHICommandListImmediate&)
			{
				FSpanAllocatorStatsRegistry::Get().CaptureStats();
			});
		FlushRenderingCommands();

		const bool bPrimaryOnly = CVarSpanAllocatorStatsAllScenes.GetValueOnGameThread() == 0;
		TArray<FSpanAllocatorStatsRegistry::FEntry> Snapshot;
		FSpanAllocatorStatsRegistry::Get().GetSnapshot(FString(), bPrimaryOnly, Snapshot);

		UE_LOGF(LogSpanAllocatorStats, Display, "%d FSpanAllocator instance(s) registered (%ls):",
			Snapshot.Num(), bPrimaryOnly ? TEXT("primary scenes; set SpanAllocator.Stats.AllScenes 1 for all") : TEXT("all scenes"));
		for (const FSpanAllocatorStatsRegistry::FEntry& Entry : Snapshot)
		{
			const FSpanAllocatorStats& S = Entry.Stats;
			UE_LOGF(LogSpanAllocatorStats, Display,
				"  %-40ls used %8d / %-8d  util %5.1f%%  frag %5.1f%%  holes %d (largest %d, pending %d)  bookkeeping %" SIZE_T_FMT " bytes",
				*MakeSpanAllocatorStatsLabel(Entry), S.AllocatedCount, S.MaxSize,
				S.Utilization * 100.0f, S.ExternalFragmentation * 100.0f,
				S.NumFreeSpans, S.LargestFreeSpan, S.NumPendingFreeSpans, S.BookkeepingBytes);
		}
	}));

#endif // SPAN_ALLOCATOR_STATS
