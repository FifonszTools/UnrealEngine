// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "VerbToolsetTypes.h"

class UScriptStruct;

namespace UE::VerbToolset
{
	/** Per-world broadcast counters, fed by the recorder and not bounded by its ring. Game thread only. */
	class FVerbBroadcastStats
	{
	public:
		static constexpr int32 MaxTypes = 1024;
		static constexpr int32 MaxAuthors = 4096;

		/** VerbToolset.Stats != 0. */
		static bool IsEnabled();

		/** Counts one broadcast. Returns the key to pass to OnDispatched. */
		FObjectKey OnBroadcast(const UScriptStruct* MessageType, const UObject* Author, double WorldTime, bool bHasBucket);

		/** Adds the delivered count of the broadcast OnBroadcast returned TypeKey for. */
		void OnDispatched(const FObjectKey& TypeKey, int32 NumDelivered);

		/** Fills the counters of the result; types by count descending, then authors by count descending. */
		void Fill(FVerbBroadcastStatsResult& Result, double NowWorldTime, int32 MaxTypesOut, int32 MaxAuthorsOut) const;

		int64 GetTotalBroadcasts() const { return TotalBroadcasts; }

	private:
		struct FTypeCounter
		{
			FString MessageType;
			int64 Count = 0;
			int64 NumDelivered = 0;
			int64 NumWithNoBucket = 0;
			double FirstWorldTime = 0.0;
			double LastWorldTime = 0.0;
		};

		struct FAuthorCounter
		{
			FString AuthorName;
			FString AuthorClass;
			TWeakObjectPtr<const UObject> Author;
			int64 Count = 0;
			TMap<FObjectKey, int64> CountByType;
		};

		/** Key under which overflowing types and authors are counted. */
		static const FObjectKey& GetOtherKey();

		TMap<FObjectKey, FTypeCounter> Types;
		TMap<FObjectKey, FAuthorCounter> Authors;
		int64 TotalBroadcasts = 0;
		double StartWorldTime = 0.0;
		bool bOverflowed = false;
	};
}
