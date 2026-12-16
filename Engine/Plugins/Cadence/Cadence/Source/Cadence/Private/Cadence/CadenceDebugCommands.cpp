// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceSubsystem.h"
#include "CadenceLog.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "Misc/StringBuilder.h"
#include "Templates/Function.h"

#if !UE_BUILD_SHIPPING

namespace UE::Cadence::Private::DebugCommands
{
	void AppendField(FStringBuilderBase& Out, const TCHAR* Name, const bool Value)
	{
		Out.Appendf(TEXT("%s%s=%d"), Out.Len() > 0 ? TEXT(" ") : TEXT(""), Name, Value ? 1 : 0);
	}

	void AppendField(FStringBuilderBase& Out, const TCHAR* Name, const uint8 Value)
	{
		Out.Appendf(TEXT("%s%s=%u"), Out.Len() > 0 ? TEXT(" ") : TEXT(""), Name, static_cast<uint32>(Value));
	}

	void AppendField(FStringBuilderBase& Out, const TCHAR* Name, const int32 Value)
	{
		Out.Appendf(TEXT("%s%s=%d"), Out.Len() > 0 ? TEXT(" ") : TEXT(""), Name, Value);
	}

	void AppendField(FStringBuilderBase& Out, const TCHAR* Name, const uint64 Value)
	{
		Out.Appendf(TEXT("%s%s=%llu"), Out.Len() > 0 ? TEXT(" ") : TEXT(""), Name, static_cast<unsigned long long>(Value));
	}

	void AppendField(FStringBuilderBase& Out, const TCHAR* Name, const double Value)
	{
		Out.Appendf(TEXT("%s%s=%.17g"), Out.Len() > 0 ? TEXT(" ") : TEXT(""), Name, Value);
	}

	/** Every field of Snapshot as space-separated Name=Value pairs, in declaration order. */
	FString FormatAnalyticsSnapshot(const FCadenceAnalyticsSnapshot& Snapshot);

	/** Calls Visit for every world that has a Cadence subsystem. */
	void ForEachCadenceWorld(TFunctionRef<void(const UWorld&, const UCadenceSubsystem&)> Visit)
	{
		if (GEngine == nullptr)
		{
			return;
		}
		for (const FWorldContext& Context : GEngine->GetWorldContexts())
		{
			const UWorld* World = Context.World();
			if (const UCadenceSubsystem* Cadence = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr)
			{
				Visit(*World, *Cadence);
			}
		}
	}

	FAutoConsoleCommand GCadenceDumpAnalyticsCommand(
		TEXT("cadence.Debug.DumpAnalytics"),
		TEXT("Log one line per world with Cadence: the world tag, then every field of the world's analytics snapshot as Name=Value pairs. Resets nothing."),
		FConsoleCommandDelegate::CreateLambda([]()
		{
			ForEachCadenceWorld([](const UWorld& World, const UCadenceSubsystem& Cadence)
			{
				UE_LOGF(LogCadence, Display, "Cadence analytics | %ls | %ls", *CadenceWorldTag(&World), *FormatAnalyticsSnapshot(Cadence.GetAnalyticsSnapshot()));
			});
		}));
}

FString UE::Cadence::Private::DebugCommands::FormatAnalyticsSnapshot(const FCadenceAnalyticsSnapshot& Snapshot)
{
	static_assert(sizeof(FCadenceAnalyticsSnapshot) == 192, "FCadenceAnalyticsSnapshot changed: list its new field below, then update this size");

	TStringBuilder<1024> Out;
#define UE_CADENCE_APPEND_SNAPSHOT_FIELD(Field) AppendField(Out, TEXT(#Field), Snapshot.Field)
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(bEverEngaged);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(bServerConfigRefused);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(FrameModel);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(ValidityVerdict);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(PeakClientManagers);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(FixedDeltaTime);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumClampedFrames);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(DiscardedSeconds);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(PeakFullResimObjects);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumCompares);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumAboveThreshold);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumPositionCompares);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(MaxPosErrCm);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(SumPosErrCm);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumOpaqueCompares);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumOpaqueMismatches);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumPhysicsResims);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumGameThreadResims);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumHeadGameThreadResims);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumSkippedGameThreadResims);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumAbortedGameThreadResims);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumAgedOutCorrections);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumResimulatedFrames);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(MaxResimSpanFrames);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(SumResimSpanFrames);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumTickOffsetChanges);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(MaxTickOffsetChangeFrames);
	UE_CADENCE_APPEND_SNAPSHOT_FIELD(NumVisualSnaps);
#undef UE_CADENCE_APPEND_SNAPSHOT_FIELD
	return FString(Out.ToView());
}

#endif // !UE_BUILD_SHIPPING
