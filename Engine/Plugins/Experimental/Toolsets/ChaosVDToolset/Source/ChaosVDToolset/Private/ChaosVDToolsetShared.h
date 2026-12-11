// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ChaosVDRecording.h"
#include "ChaosVDRecordingReader.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Math/Vector.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Trace/ChaosVDTraceProvider.h"
#include "TraceServices/Model/AnalysisSession.h"

class FJsonObject;
class FJsonValue;
struct FChaosVDConstraint;

namespace UE::ChaosVDToolset
{

/** A recording loaded through this toolset. It holds its analysis session, which keeps the recording alive. */
struct FLoadedRecording
{
	int32 RecordingId = INDEX_NONE;
	FString FilePath;
	FString SessionName;
	TSharedPtr<const TraceServices::IAnalysisSession> Session;
	TSharedPtr<FChaosVDRecording> Recording;
	TOptional<FParticleCatalog> Catalog;
	bool bCatalogBuiltFromCompleteAnalysis = false;

	/** Whether this load was made with Safe Loading Mode bypassed. */
	bool bAllowUnsafeData = false;

	/** Whether Load Particle Extra Data was on when the load started. */
	bool bLoadParticleExtraData = true;

	bool IsAnalysisComplete() const
	{
		return Session.IsValid() && Session->IsAnalysisComplete();
	}

	/** What analysis skipped or loaded without guarantees. Unset until analysis is complete. */
	TOptional<FChaosVDTraceLoadReport> GetLoadReport() const
	{
		if (!IsAnalysisComplete())
		{
			return {};
		}
		TraceServices::FAnalysisSessionReadScope ReadScope(*Session);
		const FChaosVDTraceProvider* Provider = Session->ReadProvider<FChaosVDTraceProvider>(FChaosVDTraceProvider::ProviderName);
		return Provider ? TOptional<FChaosVDTraceLoadReport>(Provider->GetLoadReport()) : TOptional<FChaosVDTraceLoadReport>();
	}

	/** The provider creates its recording from the analysis thread, so it may appear after the load call returns. */
	FChaosVDRecording* ResolveRecording()
	{
		if (!Recording.IsValid() && Session.IsValid())
		{
			// The analysis thread creates the recording under the session's edit scope.
			TraceServices::FAnalysisSessionReadScope ReadScope(*Session);
			if (const FChaosVDTraceProvider* Provider = Session->ReadProvider<FChaosVDTraceProvider>(FChaosVDTraceProvider::ProviderName))
			{
				Recording = Provider->GetRecordingForSession();
			}
		}
		return Recording.Get();
	}

	/** Rebuilds the catalog while analysis is still adding frames, then keeps the one built from complete data. */
	const FParticleCatalog* ResolveCatalog()
	{
		FChaosVDRecording* ResolvedRecording = ResolveRecording();
		if (!ResolvedRecording)
		{
			return nullptr;
		}

		const bool bAnalysisComplete = IsAnalysisComplete();
		if (!Catalog.IsSet() || !bCatalogBuiltFromCompleteAnalysis)
		{
			FParticleCatalog& NewCatalog = Catalog.Emplace();
			BuildParticleCatalog(*ResolvedRecording, NewCatalog);
			bCatalogBuiltFromCompleteAnalysis = bAnalysisComplete;
		}
		return &Catalog.GetValue();
	}
};

/** JSON and lookup helpers shared by the toolset implementation files. Defined in ChaosVDToolset.cpp. */
namespace Private
{
	FString SerializeJsonObject(const TSharedRef<FJsonObject>& JsonObject);
	FString MakeErrorJson(const FString& Message);
	double RoundToDecimals(double Value, int32 Decimals);
	TSharedRef<FJsonValue> MakeVectorJson(FVector Vector, int32 Decimals);
	TSharedRef<FJsonValue> MakeRangeJson(int32 First, int32 Last);
	TArray<TSharedPtr<FJsonValue>> MakeStringArrayJson(TConstArrayView<FString> Strings);
	bool TryNormalizeAbsolutePath(const FString& InPath, FString& OutPath, FString& OutError);
	/** The file a dump of this name is written to: a plain file name in the toolset's dump directory under the project's
	 * Saved folder, with .json added when missing. Paths are refused, so read-only tools cannot write anywhere else. */
	bool ResolveDumpFile(const FString& DumpName, FString& OutPath, FString& OutError);
	const FParticleCatalogEntry* ResolveParticle(const FParticleCatalog& Catalog, const FString& ParticleSpec, int32 SolverId, FString& OutError);
	TSharedRef<FJsonObject> MakeParticleJson(const FParticleCatalogEntry& Entry);
	bool SaveDumpFile(const FString& DumpPath, const FString& Contents, FString& OutError);
}

/** Helpers of the inspection tools. Defined in ChaosVDToolsetInspection.cpp. */
namespace Inspection
{
	/** Collision constraints with manifold points that involve a particle, read from the mid-phases the stage recorded,
	 * which is where CVD finds the contacts it draws. */
	TArray<const FChaosVDConstraint*> CollectParticleContacts(const FChaosVDFrameStageData& Stage, int32 ParticleIndex);

	/** Resolves a caller frame range against the solver's recorded frames. An end past the last frame stops at it; a start
	 * past the last frame, or an end before the start, is an error. FrameEnd < 0 means the last frame. */
	bool ResolveFrameRange(FChaosVDRecording& Recording, int32 SolverId, int32 FrameStart, int32 FrameEnd, int32& OutFirst, int32& OutLast, FString& OutError);
}

} // namespace UE::ChaosVDToolset
