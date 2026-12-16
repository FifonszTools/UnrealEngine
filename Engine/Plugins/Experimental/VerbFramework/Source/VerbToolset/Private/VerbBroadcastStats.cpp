// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerbBroadcastStats.h"

#include "HAL/IConsoleManager.h"
#include "UObject/Class.h"

namespace UE::VerbToolset
{
	namespace Private
	{
		static int32 GStatsEnabled = 1;
		static FAutoConsoleVariableRef CVarStats(
			TEXT("VerbToolset.Stats"),
			GStatsEnabled,
			TEXT("Count verb broadcasts per message type and author in PIE/Game worlds for GetVerbBroadcastStats (0 = off). Editor only."));

		static const TCHAR* OtherName = TEXT("(other)");
	}

	bool FVerbBroadcastStats::IsEnabled()
	{
		return Private::GStatsEnabled != 0;
	}

	const FObjectKey& FVerbBroadcastStats::GetOtherKey()
	{
		static const FObjectKey OtherKey;
		return OtherKey;
	}

	FObjectKey FVerbBroadcastStats::OnBroadcast(const UScriptStruct* MessageType, const UObject* Author, const double WorldTime, const bool bHasBucket)
	{
		if (TotalBroadcasts == 0)
		{
			StartWorldTime = WorldTime;
		}
		++TotalBroadcasts;

		FObjectKey TypeKey(MessageType);
		FTypeCounter* Type = Types.Find(TypeKey);
		if (!Type)
		{
			if (Types.Num() >= MaxTypes)
			{
				bOverflowed = true;
				TypeKey = GetOtherKey();
				Type = Types.Find(TypeKey);
			}
			if (!Type)
			{
				Type = &Types.Add(TypeKey);
				Type->MessageType = TypeKey == GetOtherKey() ? FString(Private::OtherName) : GetPathNameSafe(MessageType);
				Type->FirstWorldTime = WorldTime;
			}
		}
		++Type->Count;
		Type->LastWorldTime = WorldTime;
		if (!bHasBucket)
		{
			++Type->NumWithNoBucket;
		}

		FObjectKey AuthorKey(Author);
		FAuthorCounter* AuthorCounter = Authors.Find(AuthorKey);
		if (!AuthorCounter)
		{
			if (Authors.Num() >= MaxAuthors)
			{
				bOverflowed = true;
				AuthorKey = GetOtherKey();
				AuthorCounter = Authors.Find(AuthorKey);
			}
			if (!AuthorCounter)
			{
				AuthorCounter = &Authors.Add(AuthorKey);
				if (AuthorKey == GetOtherKey())
				{
					AuthorCounter->AuthorName = Private::OtherName;
				}
				else
				{
					AuthorCounter->AuthorName = GetNameSafe(Author);
					AuthorCounter->AuthorClass = Author ? GetNameSafe(Author->GetClass()) : FString();
					AuthorCounter->Author = Author;
				}
			}
		}
		++AuthorCounter->Count;
		++AuthorCounter->CountByType.FindOrAdd(TypeKey);

		return TypeKey;
	}

	void FVerbBroadcastStats::OnDispatched(const FObjectKey& TypeKey, const int32 NumDelivered)
	{
		if (FTypeCounter* Type = Types.Find(TypeKey))
		{
			Type->NumDelivered += FMath::Max(0, NumDelivered);
		}
	}

	void FVerbBroadcastStats::Fill(FVerbBroadcastStatsResult& Result, const double NowWorldTime, const int32 MaxTypesOut, const int32 MaxAuthorsOut) const
	{
		Result.StatsStartWorldTime = StartWorldTime;
		Result.NowWorldTime = NowWorldTime;
		Result.TotalBroadcasts = TotalBroadcasts;
		Result.bOverflowed = bOverflowed;

		for (const TPair<FObjectKey, FTypeCounter>& Pair : Types)
		{
			const FTypeCounter& Counter = Pair.Value;
			FVerbTypeStats& Stats = Result.Types.AddDefaulted_GetRef();
			Stats.MessageType = Counter.MessageType;
			Stats.Count = Counter.Count;
			Stats.NumDelivered = Counter.NumDelivered;
			Stats.NumWithNoBucket = Counter.NumWithNoBucket;
			Stats.FirstWorldTime = Counter.FirstWorldTime;
			Stats.LastWorldTime = Counter.LastWorldTime;
			const double Seconds = NowWorldTime - Counter.FirstWorldTime;
			Stats.RatePerSecond = Seconds > UE_KINDA_SMALL_NUMBER ? static_cast<double>(Counter.Count) / Seconds : 0.0;
		}
		Result.Types.Sort([](const FVerbTypeStats& A, const FVerbTypeStats& B)
		{
			return A.Count != B.Count ? A.Count > B.Count : A.MessageType < B.MessageType;
		});
		Result.bTypesTruncated = Result.Types.Num() > MaxTypesOut;
		if (Result.bTypesTruncated)
		{
			Result.Types.SetNum(MaxTypesOut);
		}

		for (const TPair<FObjectKey, FAuthorCounter>& Pair : Authors)
		{
			const FAuthorCounter& Counter = Pair.Value;
			FVerbAuthorStats& Stats = Result.Authors.AddDefaulted_GetRef();
			Stats.AuthorName = Counter.AuthorName;
			Stats.AuthorClass = Counter.AuthorClass;
			Stats.bAlive = Counter.Author.IsValid();
			Stats.Count = Counter.Count;

			const FObjectKey* TopType = nullptr;
			int64 TopCount = -1;
			for (const TPair<FObjectKey, int64>& TypeCount : Counter.CountByType)
			{
				if (TypeCount.Value > TopCount)
				{
					TopCount = TypeCount.Value;
					TopType = &TypeCount.Key;
				}
			}
			if (TopType)
			{
				if (const FTypeCounter* Type = Types.Find(*TopType))
				{
					Stats.TopMessageType = Type->MessageType;
				}
			}
		}
		Result.Authors.Sort([](const FVerbAuthorStats& A, const FVerbAuthorStats& B)
		{
			return A.Count != B.Count ? A.Count > B.Count : A.AuthorName < B.AuthorName;
		});
		Result.bAuthorsTruncated = Result.Authors.Num() > MaxAuthorsOut;
		if (Result.bAuthorsTruncated)
		{
			Result.Authors.SetNum(MaxAuthorsOut);
		}
	}
}
