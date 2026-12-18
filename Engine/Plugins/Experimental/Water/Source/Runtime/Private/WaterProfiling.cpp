// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterProfiling.h"

#include "CanvasTypes.h"
#include "CoreGlobals.h"
#include "RenderGraphBuilder.h"
#include "WaterModule.h"
#include "Engine/Canvas.h"
#include "Engine/Engine.h"
#include "Engine/Font.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformTime.h"
#include "Inputs/WaterInputProxy.h"
#include "Misc/ScopeLock.h"

namespace WaterProfiling
{
	static TAutoConsoleVariable<bool> CVarOverlay(TEXT("r.Water.Profiling.Overlay"), false,
		TEXT("Show inclusive GPU timings by stage and input, plus CPU input culling."), ECVF_RenderThreadSafe);

	static TAutoConsoleVariable<int32> CVarLog(TEXT("r.Water.Profiling.Log"), -1,
		TEXT("Log water timings every N seconds. 0 logs every frame, -1 disables logging."), ECVF_RenderThreadSafe);

	bool IsEnabled()
	{
		return CVarOverlay.GetValueOnRenderThread() || CVarLog.GetValueOnRenderThread() >= 0;
	}

	bool IsOverlayEnabled()
	{
		return CVarOverlay.GetValueOnGameThread();
	}

	bool IsLoggingEnabled()
	{
		return CVarLog.GetValueOnGameThread() >= 0;
	}

	FString InputLabel(const FWaterInputProxy& Input)
	{
		return FString::Printf(TEXT("%s (%s)"), *Input.GetDebugLabel(), Input.GetInputTypeName());
	}
}

namespace WaterProfiling
{
	enum class EDisplaySection : uint8 { Pipeline, FFTSpectra, WaveInputsShape, WaveInputsNormals, HeightfieldSim, FoamSim, Uncategorized, Num };

	static EDisplaySection GetSection(const FWaterProfilingId& Id)
	{
		switch (Id.Category)
		{
			case EWaterProfilingCategory::HeightfieldInput:
			case EWaterProfilingCategory::HeightfieldUpdate: return EDisplaySection::HeightfieldSim;
			case EWaterProfilingCategory::FoamUpdate:
			case EWaterProfilingCategory::FoamInput:        return EDisplaySection::FoamSim;
			case EWaterProfilingCategory::FFTSpectrum:
			case EWaterProfilingCategory::FFTSpectrumInit:
			case EWaterProfilingCategory::FFTInverse:
			case EWaterProfilingCategory::FFTMips:
			case EWaterProfilingCategory::FFTVariance:      return EDisplaySection::FFTSpectra;
			case EWaterProfilingCategory::WaveInputShape:   return EDisplaySection::WaveInputsShape;
			case EWaterProfilingCategory::WaveInputNormals: return EDisplaySection::WaveInputsNormals;
			case EWaterProfilingCategory::UncategorizedInput: return EDisplaySection::Uncategorized;
			default:                                          return EDisplaySection::Pipeline;
		}
	}

	static FString GetRowLabel(const FWaterProfilingId& Id, int32& OutIndent)
	{
		OutIndent = 1;
		switch (Id.Category)
		{
			case EWaterProfilingCategory::WaterDisplacements: OutIndent = 0; return TEXT("Water Displacements");
			case EWaterProfilingCategory::PageTableUpdate:    return FString::Printf(TEXT("Page Table Update (View %d)"), Id.ViewIndex);
			case EWaterProfilingCategory::PageRequests:       return TEXT("Page Requests");
			case EWaterProfilingCategory::WaterInputs:        return TEXT("Water Inputs");
			case EWaterProfilingCategory::CullInputsCPU:      OutIndent = 2; return TEXT("Cull Inputs (CPU)");
			case EWaterProfilingCategory::AtlasClear:         OutIndent = 2; return TEXT("Atlas Clear");
			case EWaterProfilingCategory::InputCull:          OutIndent = 2; return TEXT("Input Cull Setup");
			case EWaterProfilingCategory::WaterQueries:       OutIndent = 0; return TEXT("Water Height Queries");
			case EWaterProfilingCategory::HeightfieldUpdate: OutIndent = 1; return TEXT("Heightfield Update");
			case EWaterProfilingCategory::FoamUpdate:         OutIndent = 1; return TEXT("Foam Update");
			case EWaterProfilingCategory::FFTSpectrumInit:   OutIndent = 2; return TEXT("Spectrum Initialization");
			case EWaterProfilingCategory::FFTInverse:        OutIndent = 2; return TEXT("Inverse FFT");
			case EWaterProfilingCategory::FFTMips:           OutIndent = 2; return TEXT("Mip Generation");
			case EWaterProfilingCategory::FFTVariance:       OutIndent = 2; return TEXT("Variance Lookup (rebuild)");
			default:                                            return Id.Label;
		}
	}

	// Empty string = section renders without a header (the Pipeline tree's root row is its own heading).
	static const TCHAR* const SectionNames[] =
	{
		TEXT(""), TEXT("FFT Spectra"), TEXT("Wave Inputs (shape)"), TEXT("Wave Inputs (normals)"),
		TEXT("Heightfield Sim"), TEXT("Foam Sim"), TEXT("Uncategorized")
	};

	static_assert(UE_ARRAY_COUNT(SectionNames) == (int32)EDisplaySection::Num, "Section display names out of sync with EDisplaySection");

	static const TCHAR* GetStatus(bool bEmpty)
	{
#if HAS_GPU_STATS && RDG_EVENTS
		if (!GSupportsTimestampRenderQueries)
		{
			return TEXT("(GPU timestamp queries unsupported on this RHI)");
		}

		return bEmpty ? TEXT("(no water inputs generating)") : nullptr;
#else
		return TEXT("(Water GPU profiling compiled out in this build)");
#endif
	}
}

void FWaterProfilingCollector::ReportTiming(const FWaterProfilingId& Id, double BusyMs, uint64 Frame)
{
	FScopeLock Guard(&Lock);
	FEntry& Entry = Entries.FindOrAdd(Id);
	if (Entry.Frame > Frame)
	{
		return;
	}

	if (Entry.LastUpdateSeconds == 0.0)
	{
		Entry.Id = Id;
		Entry.SmoothedMs = BusyMs;
		Entry.Frame = Frame;
	}
	else if (Entry.Frame != Frame)
	{
		Entry.SmoothedMs = Entry.SmoothedMs > 0.0 ? FMath::Lerp(Entry.SmoothedMs, Entry.BusyMs, 0.1) : Entry.BusyMs;
		Entry.BusyMs = 0.0;
		Entry.Frame = Frame;
	}

	Entry.BusyMs += BusyMs;
	Entry.LastUpdateSeconds = FPlatformTime::Seconds();
}

TArray<FWaterProfilingCollector::FEntry> FWaterProfilingCollector::GetEntries(double NowSeconds)
{
	// Inputs can disappear or be culled while their last result is still in flight.
	const double Cutoff = NowSeconds - 1.0;
	TArray<FEntry> Result;
	{
		FScopeLock Guard(&Lock);
		for (auto It = Entries.CreateIterator(); It; ++It)
		{
			if (It.Value().LastUpdateSeconds < Cutoff)
			{
				It.RemoveCurrent();
			}
		}

		Entries.GenerateValueArray(Result);
	}

	using namespace WaterProfiling;

	// Show zero for a cached lookup, even if a previous rebuild is still in the recent history.
	const int32 NumMeasured = Result.Num();
	for (int32 Index = 0; Index < NumMeasured; ++Index)
	{
		const FEntry& Spectrum = Result[Index];
		if (Spectrum.Id.Category != EWaterProfilingCategory::FFTSpectrum)
		{
			continue;
		}

		const FWaterProfilingId VarianceId{EWaterProfilingCategory::FFTVariance, Spectrum.Id.Label};
		FEntry* Variance = Result.FindByPredicate([&VarianceId](const FEntry& Entry) { return Entry.Id == VarianceId; });
		if (!Variance || Variance->Frame < Spectrum.Frame)
		{
			FEntry Cached{VarianceId, 0.0, 0.0, Spectrum.Frame, Spectrum.LastUpdateSeconds};
			if (Variance)
			{
				*Variance = MoveTemp(Cached);
			}
			else
			{
				Result.Add(MoveTemp(Cached));
			}
		}
	}

	// Group by section (in enum order). Pipeline is a fixed-order tree (category enum order, then view index);
	// input sections rank most expensive first, sorting on the smoothed cost (label as tie-break) so rows
	// don't reorder with noise.
	Result.Sort([](const FWaterProfilingCollector::FEntry& A, const FWaterProfilingCollector::FEntry& B)
	{
		const EDisplaySection SectionA = GetSection(A.Id);
		const EDisplaySection SectionB = GetSection(B.Id);
		if (SectionA != SectionB)
		{
			return SectionA < SectionB;
		}

		if (SectionA == EDisplaySection::Pipeline)
		{
			if (A.Id.Category != B.Id.Category)
			{
				return A.Id.Category < B.Id.Category;
			}

			return A.Id.ViewIndex < B.Id.ViewIndex;
		}

		if (SectionA == EDisplaySection::FFTSpectra)
		{
			// Keep each spectrum total and its subpasses together; their durations are inclusive, not additive rows.
			return A.Id.Label != B.Id.Label ? A.Id.Label < B.Id.Label : A.Id.Category < B.Id.Category;
		}

		// Keep simulation housekeeping first, followed by inputs ranked by cost.
		if ((SectionA == EDisplaySection::FoamSim || SectionA == EDisplaySection::HeightfieldSim) && A.Id.Category != B.Id.Category)
		{
			return A.Id.Category < B.Id.Category;
		}

		if (A.SmoothedMs != B.SmoothedMs)
		{
			return A.SmoothedMs > B.SmoothedMs;
		}

		return A.Id.Label < B.Id.Label;
	});

	return Result;
}

void FWaterProfilingCollector::LogTimings(const UWorld& World)
{
	const int32 Interval = WaterProfiling::CVarLog.GetValueOnGameThread();
	const double Now = FPlatformTime::Seconds();
	if (PreviousInterval != Interval)
	{
		PreviousInterval = Interval;
		NextLogTime = Now;
	}

	if (Interval < 0 || Now < NextLogTime)
	{
		return;
	}

	NextLogTime = Now + Interval;
	const TArray<FEntry> Rows = GetEntries(Now);
	const FString Title = FString::Printf(TEXT("Water Input CPU/GPU Timings [%s] (ms)"), *World.GetName());
	int32 LabelWidth = FMath::Max(88, Title.Len() - 11);
	for (const FWaterProfilingCollector::FEntry& Entry : Rows)
	{
		int32 Indent = 0;
		const FString Label = WaterProfiling::GetRowLabel(Entry.Id, Indent);
		LabelWidth = FMath::Max(LabelWidth, Label.Len() + Indent * 2);
	}

	const FString Separator = FString::ChrN(LabelWidth + 11, TEXT('-'));
	UE_LOGF(LogWater, Log, "  %ls", *Separator);
	UE_LOGF(LogWater, Log, "  %ls", *Title);
	UE_LOGF(LogWater, Log, "  %ls", *Separator);
	if (const TCHAR* Status = WaterProfiling::GetStatus(Rows.IsEmpty()))
	{
		UE_LOGF(LogWater, Log, "  %ls", Status);
		if (Rows.IsEmpty())
		{
			UE_LOGF(LogWater, Log, "  %ls", *Separator);
			return;
		}
	}

	const FString ColumnHeader = FString(TEXT("Scope")) + FString::ChrN(LabelWidth - 5, TEXT(' '));
	UE_LOGF(LogWater, Log, "  %ls  Time (ms)", *ColumnHeader);
	UE_LOGF(LogWater, Log, "  %ls", *Separator);

	TOptional<WaterProfiling::EDisplaySection> CurrentSection;
	for (const FWaterProfilingCollector::FEntry& Entry : Rows)
	{
		const WaterProfiling::EDisplaySection Section = WaterProfiling::GetSection(Entry.Id);
		if (!CurrentSection.IsSet() || Section != CurrentSection.GetValue())
		{
			CurrentSection = Section;
			const TCHAR* SectionName = WaterProfiling::SectionNames[(int32)Section];
			if (SectionName[0] != TEXT('\0'))
			{
				UE_LOGF(LogWater, Log, "  %ls", *Separator);
				UE_LOGF(LogWater, Log, "  %ls", SectionName);
			}
		}

		int32 Indent = 0;
		const FString Label = WaterProfiling::GetRowLabel(Entry.Id, Indent);
		const FString IndentedLabel = FString::ChrN(Indent * 2, TEXT(' ')) + Label;
		const FString PaddedLabel = IndentedLabel + FString::ChrN(LabelWidth - IndentedLabel.Len(), TEXT(' '));
		UE_LOGF(LogWater, Log, "  %ls  %9.3f", *PaddedLabel, Entry.BusyMs);
	}

	UE_LOGF(LogWater, Log, "  %ls", *Separator);
}

void FWaterProfilingCollector::DrawTimings(UCanvas& Canvas)
{
	const UFont* Font = GEngine ? GEngine->GetSmallFont() : nullptr;
	if (!Font)
	{
		return;
	}

	const float RowHeight = Font->GetMaxCharHeight() + 2.0f;

	// Right-align the block: X is the left edge of the label column; the value column sits at
	// X + SectionIndent + ValueColumnOffset, so reserve room for both plus the widest value text.
	const float SectionIndent = 16.0f;
	const float ValueColumnOffset = 300.0f;
	float ValueTextWidth = 0.0f, UnusedHeight = 0.0f;
	Canvas.TextSize(Font, TEXT("000.000 ms"), ValueTextWidth, UnusedHeight);
	const float BlockWidth = SectionIndent + ValueColumnOffset + ValueTextWidth;
	// Keep clear of the engine's stat text (stat unit / GPU stats), which draws in the top-right corner.
	const float RightMargin = 175.0f;
	const float X = FMath::Max(60.0f, Canvas.ClipX - RightMargin - BlockWidth);
	float Y = 48.0f;

	Canvas.Canvas->DrawShadowedString(X, Y, TEXT("Water Input GPU Timings"), Font, FLinearColor::White);
	Y += RowHeight * 1.5f;

	const TArray<FEntry> Rows = GetEntries(FPlatformTime::Seconds());
	if (const TCHAR* Status = WaterProfiling::GetStatus(Rows.IsEmpty()))
	{
		Canvas.Canvas->DrawShadowedString(X, Y, Status, Font, FLinearColor::Gray);
		Y += RowHeight;
	}

	const FLinearColor SectionColor(1.0f, 0.5f, 0.0f);

	// Cap rows per section to keep the overlay readable with many inputs; the sort above means only the cheapest are clipped.
	constexpr int32 MaxRowsPerSection = 10;

	TOptional<WaterProfiling::EDisplaySection> CurrentSection;
	int32 RowsInSection = 0;
	for (const FWaterProfilingCollector::FEntry& Entry : Rows)
	{
		const WaterProfiling::EDisplaySection Section = WaterProfiling::GetSection(Entry.Id);
		if (!CurrentSection.IsSet() || Section != CurrentSection.GetValue())
		{
			// Blank line between sections.
			if (CurrentSection.IsSet())
			{
				Y += RowHeight;
			}

			CurrentSection = Section;
			RowsInSection = 0;

			const TCHAR* SectionName = WaterProfiling::SectionNames[(int32)Section];
			if (SectionName[0] != TEXT('\0'))
			{
				Canvas.Canvas->DrawShadowedString(X, Y, SectionName, Font, SectionColor);
				Y += RowHeight;
			}
		}

		if (RowsInSection >= MaxRowsPerSection)
		{
			if (RowsInSection == MaxRowsPerSection)
			{
				Canvas.Canvas->DrawShadowedString(X + SectionIndent, Y, TEXT("..."), Font, FLinearColor::Gray);
				Y += RowHeight;
			}

			++RowsInSection;
			continue;
		}

		// Indent pipeline children and FFT subpasses beneath their parent timings.
		int32 Indent = 1;
		const FString RowLabel = WaterProfiling::GetRowLabel(Entry.Id, Indent);
		const bool bPipeline = Section == WaterProfiling::EDisplaySection::Pipeline;
		const float RowX = X + Indent * SectionIndent;
		const FLinearColor RowColor = (bPipeline && Indent == 0) ? SectionColor : FLinearColor::Yellow;

		Canvas.Canvas->DrawShadowedString(RowX, Y, *RowLabel, Font, RowColor);
		Canvas.Canvas->DrawShadowedString(X + SectionIndent + ValueColumnOffset, Y, *FString::Printf(TEXT("%6.3f ms"), Entry.BusyMs), Font, RowColor);
		Y += RowHeight;
		++RowsInSection;
	}
}

#if HAS_GPU_STATS && RDG_EVENTS

void WaterProfiling::AddTimingMarker(FRDGBuilder& GraphBuilder)
{
	// An input hook may submit no passes, or all its passes may be culled. A parameterless pass is never culled,
	// so the profiler always receives the breadcrumb and takes ownership of its dynamic stat.
	GraphBuilder.AddPass(RDG_EVENT_NAME("Water.TimingMarker"), ERDGPassFlags::None, [](FRHICommandList&) {});
}

FWaterProfilingGPUStat::FWaterProfilingGPUStat(TSharedPtr<FWaterProfilingCollector> InCollector, FWaterProfilingId InId)
	: FGPUStat(TEXT("WaterProfiling"), TEXT("Water Profiling"), nullptr)
	, Collector(MoveTemp(InCollector))
	, Id(MoveTemp(InId))
	, Frame(GFrameCounterRenderThread)
{
	bEmitToEngineStats = false;
}

UE::RHI::GPUProfiler::FGPUStat::EOnTimingResultsAction FWaterProfilingGPUStat::OnTimingResults(
	UE::RHI::GPUProfiler::FQueue Queue, double BusyMs, double IdleMs, double WaitMs)
{
	// A scope can be reported on several queues. Count only the primary graphics queue.
	if (Queue.GPU == 0 && Queue.Type == UE::RHI::GPUProfiler::FQueue::EType::Graphics && Queue.Index == 0)
	{
		Collector->ReportTiming(Id, BusyMs, Frame);
	}

	return EOnTimingResultsAction::Delete;
}

#endif
