// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceReports.h"

#include "CadenceLog.h"
#include "HAL/IConsoleManager.h"
#include "UObject/Object.h"

namespace UE::Cadence::Reports
{
	static int32 GCadenceReports = 0;
	static FAutoConsoleVariableRef CVarCadenceReports(
		TEXT("cadence.Debug.Reports"),
		GCadenceReports,
		TEXT("1 = broadcast UE::Cadence::Reports: each authoritative state a client compares with its prediction (position and rotation\n")
		TEXT("error, or whether opaque state matched) and each game-thread resim (rewind frame, frames replayed, CPU time).\n")
		TEXT("2 = also log every resim with how far it moved each tracked object's head pose. 3 = also log every compare. 0 = off."),
		ECVF_Default);

	bool IsEnabled()
	{
		return GCadenceReports != 0;
	}

	FOnCorrection& OnCorrection()
	{
		static FOnCorrection Delegate;
		return Delegate;
	}

	FOnResim& OnResim()
	{
		static FOnResim Delegate;
		return Delegate;
	}

	void BroadcastCorrection(const FCadenceCorrectionReport& Report)
	{
		if (!IsEnabled())
		{
			return;
		}
		if (GCadenceReports >= 3)
		{
			const TCHAR* Opaque = Report.bOpaque ? (Report.bOpaqueMatched ? TEXT(" opaque matched") : TEXT(" opaque MISMATCH")) : TEXT("");
			UE_LOGF(LogCadence, Log, "[reports] %ls compare %ls lf=%llu sf=%d pos=%.2f cm rot=%.2f deg scale=%.3f%ls%ls",
				*CadenceWorldTag(Report.World), *GetNameSafe(Report.Object), (unsigned long long)Report.LocalFrame, Report.ServerFrame,
				Report.PosErrCm, Report.RotErrDeg, Report.ScaleErr, Opaque, Report.bAboveThreshold ? TEXT(" above threshold") : TEXT(""));
		}
		OnCorrection().Broadcast(Report);
	}

	void BroadcastResim(const FCadenceResimReport& Report)
	{
		if (!IsEnabled())
		{
			return;
		}
		if (GCadenceReports >= 2)
		{
			FString Heads;
			for (const FCadenceHeadCorrection& Head : Report.HeadCorrections)
			{
				Heads += FString::Printf(TEXT("%s%s %.2f cm %.2f deg"), Heads.IsEmpty() ? TEXT("") : TEXT(", "), *GetNameSafe(Head.Object), Head.PosCm, Head.RotDeg);
			}
			UE_LOGF(LogCadence, Log, "[reports] %ls resim lf=%llu..%llu %ls targets=%d maxHead=%.2f cm cpu=%.2f ms | %ls",
				*CadenceWorldTag(Report.World), (unsigned long long)Report.RewindFrame, (unsigned long long)Report.HeadFrame,
				Report.bSkipped ? TEXT("skipped") : *FString::Printf(TEXT("replayed=%d"), Report.ResimulatedFrames),
				Report.NumTargets, Report.MaxHeadCorrectionCm, Report.CpuSeconds * 1000.0, *Heads);
		}
		OnResim().Broadcast(Report);
	}
}
