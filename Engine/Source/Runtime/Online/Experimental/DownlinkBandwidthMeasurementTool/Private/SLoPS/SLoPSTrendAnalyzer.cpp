// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SLoPS/SLoPSTrendAnalyzer.h"


FSLoPSTrendResult FSLoPSTrendAnalyzer::Classify(const FSLoPSStreamRecord& Record, const FSLoPSLimits& Limits)
{
	const FSLoPSConfig& Config = Limits.GetConfig();

	FSLoPSTrendResult Result;
	Result.LossRate = Record.GetLossRate();

	if (Result.LossRate > Config.StreamLossAbort)
	{
		Result.DiscardReason = ESLoPSDiscardReason::ExcessiveLoss;
		return Result;
	}

	// Sort by sequence number and keep the first arrival of each. Ignore values outside the stream.
	TArray<FSLoPSPacketSample> Samples;
	Samples.Reserve(Record.Packets.Num());
	for (const FSLoPSPacketSample& Packet : Record.Packets)
	{
		if (Packet.Seq < Record.Params.NumPackets)
		{
			Samples.Add(Packet);
		}
	}

	Samples.StableSort([](const FSLoPSPacketSample& A, const FSLoPSPacketSample& B) { return A.Seq < B.Seq; });

	int32 NumUnique = 0;
	for (int32 Index = 0; Index < Samples.Num(); ++Index)
	{
		if (NumUnique == 0 || Samples[Index].Seq != Samples[NumUnique - 1].Seq)
		{
			Samples[NumUnique++] = Samples[Index];
		}
	}

	Samples.RemoveAt(NumUnique, Samples.Num() - NumUnique, EAllowShrinking::No);

	// Need at least half the packets and at least 3 median groups
	const int32 Gamma = FMath::FloorToInt32(FMath::Sqrt(static_cast<double>(NumUnique)));
	if (NumUnique * 2 < Record.Params.NumPackets || Gamma < 3)
	{
		Result.DiscardReason = ESLoPSDiscardReason::TooFewPackets;
		return Result;
	}

	// Sender spacing: a context switch on the sender shows as a gap that differs from the expected period
	const double PeriodUs = Record.Params.PeriodSeconds * 1e6;
	if (!ensureMsgf(PeriodUs > 0.0, TEXT("SLoPS stream record has no period")))
	{
		Result.DiscardReason = ESLoPSDiscardReason::SenderSpacing;
		return Result;
	}

	int32 BadGaps = 0;
	for (int32 Index = 1; Index < NumUnique; ++Index)
	{
		// Lost packets between two samples widen the expected gap
		const double ExpectedUs = (Samples[Index].Seq - Samples[Index - 1].Seq) * PeriodUs;
		const double ActualUs = static_cast<double>(Samples[Index].SenderTimeUs - Samples[Index - 1].SenderTimeUs);
		if (FMath::Abs(ActualUs - ExpectedUs) > Config.SenderSpacingTolerance * ExpectedUs)
		{
			++BadGaps;
		}
	}
	if (static_cast<float>(BadGaps) > Config.MaxBadSpacingFraction * static_cast<float>(NumUnique - 1))
	{
		Result.DiscardReason = ESLoPSDiscardReason::SenderSpacing;
		return Result;
	}

	// Relative one-way delays: the constant clock offset between sender and receiver cancels in the trend
	TArray<double> OWDs;
	OWDs.Reserve(NumUnique);
	for (const FSLoPSPacketSample& Sample : Samples)
	{
		OWDs.Add(static_cast<double>(Sample.ReceiveTimeUs - Sample.SenderTimeUs));
	}

	// Group medians, PCT and PDT, then the trend
	const TArray<double> Medians = ComputeGroupMedians(OWDs);
	Result.PCT = ComputePCT(Medians);
	Result.PDT = ComputePDT(Medians);
	Result.Trend = (Result.PCT > Config.PCTThreshold || Result.PDT > Config.PDTThreshold)
		? ESLoPSStreamTrend::Increasing
		: ESLoPSStreamTrend::NonIncreasing;
	return Result;
}

TArray<double> FSLoPSTrendAnalyzer::ComputeGroupMedians(TConstArrayView<double> OWDs)
{
	TArray<double> Medians;
	const int32 Num = OWDs.Num();
	const int32 Gamma = FMath::FloorToInt32(FMath::Sqrt(static_cast<double>(Num)));
	if (Gamma < 1)
	{
		return Medians;
	}

	// Gamma groups that cover every sample. When Num is not a square, some groups get one more sample.
	Medians.Reserve(Gamma);
	TArray<double> Group;
	for (int32 GroupIndex = 0; GroupIndex < Gamma; ++GroupIndex)
	{
		const int32 Begin = static_cast<int32>(static_cast<int64>(GroupIndex) * Num / Gamma);
		const int32 End = static_cast<int32>((static_cast<int64>(GroupIndex) + 1) * Num / Gamma);

		Group.Reset();
		Group.Append(OWDs.GetData() + Begin, End - Begin);
		Group.Sort();

		const int32 Mid = Group.Num() / 2;
		Medians.Add((Group.Num() % 2 != 0) ? Group[Mid] : 0.5 * (Group[Mid - 1] + Group[Mid]));
	}
	return Medians;
}

float FSLoPSTrendAnalyzer::ComputePCT(TConstArrayView<double> Medians)
{
	if (Medians.Num() < 2)
	{
		return 0.f;
	}

	int32 Increases = 0;
	for (int32 Index = 1; Index < Medians.Num(); ++Index)
	{
		if (Medians[Index] > Medians[Index - 1])
		{
			++Increases;
		}
	}
	return static_cast<float>(Increases) / static_cast<float>(Medians.Num() - 1);
}

float FSLoPSTrendAnalyzer::ComputePDT(TConstArrayView<double> Medians)
{
	if (Medians.Num() < 2)
	{
		return 0.f;
	}

	double SumAbsDiff = 0.0;
	for (int32 Index = 1; Index < Medians.Num(); ++Index)
	{
		SumAbsDiff += FMath::Abs(Medians[Index] - Medians[Index - 1]);
	}

	// Flat delays have no trend
	if (SumAbsDiff <= 0.0)
	{
		return 0.f;
	}
	return static_cast<float>((Medians.Last() - Medians[0]) / SumAbsDiff);
}
