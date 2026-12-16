// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosVDToolset.h"

#include "ChaosVDRecordingReader.h"
#include "ChaosVDToolsetShared.h"
#include "Dom/JsonObject.h"
#include "Series/ChaosVDSeriesQueries.h"

namespace UE::ChaosVDToolset::SeriesTools
{
	/** A loaded recording resolved for a query, with the walk request for one particle or one solver's frame scope. */
	struct FResolvedTarget
	{
		TSharedPtr<FLoadedRecording> Loaded;
		FChaosVDRecording* Recording = nullptr;
		/** A copy: resolving another target can rebuild the catalog while analysis is still running. */
		TOptional<FParticleCatalogEntry> Particle;
		Series::FWalkRequest Request;
	};

	bool ResolveTarget(const TSharedPtr<FLoadedRecording>& Loaded, int32 RecordingId, const FString& Particle, int32 SolverId, int32 FrameStart, int32 FrameEnd, FResolvedTarget& Out, FString& OutError)
	{
		if (!Loaded.IsValid())
		{
			OutError = FString::Printf(TEXT("Unknown RecordingId %d; call CvdLoadRecording first."), RecordingId);
			return false;
		}

		Out.Loaded = Loaded;
		const FParticleCatalog* Catalog = Loaded->ResolveCatalog();
		Out.Recording = Loaded->ResolveRecording();
		if (!Catalog || !Out.Recording)
		{
			OutError = FString::Printf(TEXT("Recording %d has no CVD data yet."), RecordingId);
			return false;
		}

		Out.Request.FrameStart = FrameStart;
		Out.Request.FrameEnd = FrameEnd;

		if (Particle.IsEmpty())
		{
			if (SolverId < 0)
			{
				OutError = TEXT("Pass a Particle, or a SolverId to describe that solver's frame scope.");
				return false;
			}
			Out.Request.SolverId = SolverId;
			return true;
		}

		const FParticleCatalogEntry* Entry = Private::ResolveParticle(*Catalog, Particle, SolverId, OutError);
		if (!Entry)
		{
			return false;
		}
		Out.Particle = *Entry;
		Out.Request.SolverId = Entry->SolverId;
		Out.Request.ParticleIndex = Entry->ParticleIndex;
		return true;
	}

	bool DumpRows(const FString& DumpName, const TArray<TSharedPtr<FJsonValue>>& Rows, const TSharedRef<FJsonObject>& Result, FString& OutError)
	{
		if (DumpName.IsEmpty())
		{
			return true;
		}

		FString NormalizedPath;
		if (!Private::ResolveDumpFile(DumpName, NormalizedPath, OutError))
		{
			return false;
		}

		const TSharedRef<FJsonObject> Root = MakeShared<FJsonObject>();
		Root->SetArrayField(TEXT("Rows"), Rows);
		if (!Private::SaveDumpFile(NormalizedPath, Private::SerializeJsonObject(Root), OutError))
		{
			return false;
		}
		Result->SetStringField(TEXT("DumpPath"), NormalizedPath);
		return true;
	}

	void AddTargetFields(const FResolvedTarget& Target, int32 RecordingId, const TSharedRef<FJsonObject>& Result)
	{
		Result->SetNumberField(TEXT("RecordingId"), RecordingId);
		Result->SetNumberField(TEXT("SolverId"), Target.Request.SolverId);
		if (Target.Particle.IsSet())
		{
			Result->SetObjectField(TEXT("Particle"), Private::MakeParticleJson(Target.Particle.GetValue()));
		}
	}
}

FString UChaosVDToolset::CvdDescribeData(int32 RecordingId, const FString& Particle, int32 SolverId, int32 FrameStart, int32 FrameEnd, int32 ValuesAtFrame, const FString& SourceFilter)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::SeriesTools;

	UChaosVDToolset* Toolset = Get();
	FResolvedTarget Target;
	FString Error;
	if (!ResolveTarget(Toolset ? Toolset->FindRecording(RecordingId) : nullptr, RecordingId, Particle, SolverId, FrameStart, FrameEnd, Target, Error))
	{
		return Private::MakeErrorJson(Error);
	}

	const TSharedRef<FJsonObject> Result = Series::DescribeData(*Target.Recording, Target.Request, Target.Loaded->IsAnalysisComplete(), ValuesAtFrame, SourceFilter);
	AddTargetFields(Target, RecordingId, Result);
	return Private::SerializeJsonObject(Result);
}

FString UChaosVDToolset::CvdQuerySeries(
	int32 RecordingId,
	const FString& Particle,
	const TArray<FString>& Paths,
	int32 SolverId,
	int32 FrameStart,
	int32 FrameEnd,
	const FString& Stage,
	bool bOnlyChanges,
	double Tolerance,
	int32 MaxRows,
	const FString& DumpName,
	int32 CompareRecordingId,
	const FString& CompareParticle,
	int32 CompareSolverId)
{
	using namespace UE::ChaosVDToolset;
	using namespace UE::ChaosVDToolset::SeriesTools;

	if (Paths.IsEmpty())
	{
		return Private::MakeErrorJson(TEXT("Paths is empty; call CvdDescribeData to list the paths that exist."));
	}

	UChaosVDToolset* Toolset = Get();
	FResolvedTarget Target;
	FString Error;
	if (!ResolveTarget(Toolset ? Toolset->FindRecording(RecordingId) : nullptr, RecordingId, Particle, SolverId, FrameStart, FrameEnd, Target, Error))
	{
		return Private::MakeErrorJson(Error);
	}
	Target.Request.Stage = Stage;

	TArray<TSharedPtr<FJsonValue>> AllRows;

	if (CompareRecordingId >= 0)
	{
		FResolvedTarget CompareTarget;
		const FString& CompareParticleSpec = CompareParticle.IsEmpty() ? Particle : CompareParticle;
		if (!ResolveTarget(Toolset ? Toolset->FindRecording(CompareRecordingId) : nullptr, CompareRecordingId, CompareParticleSpec, CompareSolverId, FrameStart, FrameEnd, CompareTarget, Error))
		{
			return Private::MakeErrorJson(FString::Printf(TEXT("Compare side: %s"), *Error));
		}
		CompareTarget.Request.Stage = Stage;

		const bool bComplete = Target.Loaded->IsAnalysisComplete() && CompareTarget.Loaded->IsAnalysisComplete();
		const TSharedRef<FJsonObject> CompareResult = Series::CompareSeries(*Target.Recording, Target.Request, *CompareTarget.Recording, CompareTarget.Request, Paths, Tolerance, MaxRows, bComplete, AllRows);

		const TSharedRef<FJsonObject> SideA = MakeShared<FJsonObject>();
		AddTargetFields(Target, RecordingId, SideA);
		const TSharedRef<FJsonObject> SideB = MakeShared<FJsonObject>();
		AddTargetFields(CompareTarget, CompareRecordingId, SideB);
		CompareResult->SetObjectField(TEXT("SideA"), SideA);
		CompareResult->SetObjectField(TEXT("SideB"), SideB);

		if (!DumpRows(DumpName, AllRows, CompareResult, Error))
		{
			return Private::MakeErrorJson(Error);
		}
		return Private::SerializeJsonObject(CompareResult);
	}

	const TSharedRef<FJsonObject> Result = Series::QuerySeries(*Target.Recording, Target.Request, Paths, bOnlyChanges, Tolerance, MaxRows, Target.Loaded->IsAnalysisComplete(), AllRows);
	AddTargetFields(Target, RecordingId, Result);

	if (!DumpRows(DumpName, AllRows, Result, Error))
	{
		return Private::MakeErrorJson(Error);
	}
	return Private::SerializeJsonObject(Result);
}
