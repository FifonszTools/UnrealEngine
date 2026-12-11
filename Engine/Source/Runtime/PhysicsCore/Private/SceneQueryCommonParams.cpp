// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SceneQueryCommonParams.h"

namespace ChaosInterface
{
	FSceneQueryCommonParams::FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback, const FCollisionFilterFunctions& InFilterFunctions)
		: QueryCallback(&InQueryCallback)
		, FilterFunctions(&InFilterFunctions)
	{
	}

	FSceneQueryCommonParams::FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback, const FCollisionFilterFunctions& InFilterFunctions, const FQueryFilterData& InFilterData, FChaosQueryFlags InFlags, const FQueryDebugParams& InDebugParams)
		: FilterData(InFilterData)
		, Flags(InFlags)
		, DebugParams(InDebugParams)
		, QueryCallback(&InQueryCallback)
		, FilterFunctions(&InFilterFunctions)
	{
	}

	FSceneQueryCommonParams::FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback, const FCollisionFilterFunctions& InFilterFunctions, const FQueryFilterData& InFilterData, EQueryFlags InFlags, const FQueryDebugParams& InDebugParams)
		: FSceneQueryCommonParams(InQueryCallback, InFilterFunctions, InFilterData, U2CQueryFlags(InFlags), InDebugParams)
	{
	}

	FSceneQueryCommonParams::FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback)
		: FSceneQueryCommonParams(InQueryCallback, Chaos::Filter::GetDefaultFilterFunctions())
	{
	}

	FSceneQueryCommonParams::FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback, const FQueryFilterData& InFilterData, FChaosQueryFlags InFlags, const FQueryDebugParams& InDebugParams)
		: FSceneQueryCommonParams(InQueryCallback, Chaos::Filter::GetDefaultFilterFunctions(), InFilterData, InFlags, InDebugParams)
	{
	}

	FSceneQueryCommonParams::FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback, const FQueryFilterData& InFilterData, EQueryFlags InFlags, const FQueryDebugParams& InDebugParams)
		: FSceneQueryCommonParams(InQueryCallback, Chaos::Filter::GetDefaultFilterFunctions(), InFilterData, U2CQueryFlags(InFlags), InDebugParams)
	{
	}

	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	FSceneQueryCommonParams::FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback, const FChaosQueryFilterData& InFilterData, const FQueryDebugParams& InDebugParams)
		: DebugParams(InDebugParams)
		, QueryCallback(&InQueryCallback)
		, FilterFunctions(&Chaos::Filter::GetDefaultFilterFunctions())
	{
		FCollisionFilterData CollisionFilterData;
		CollisionFilterData.Word0 = InFilterData.data.word0;
		CollisionFilterData.Word1 = InFilterData.data.word1;
		CollisionFilterData.Word2 = InFilterData.data.word2;
		CollisionFilterData.Word3 = InFilterData.data.word3;

		FilterData = Chaos::Filter::FQueryFilterBuilder::BuildFromLegacyQueryFilter(CollisionFilterData);
		Flags = InFilterData.flags;
	}
	PRAGMA_ENABLE_DEPRECATION_WARNINGS

	ICollisionQueryFilterCallback& FSceneQueryCommonParams::GetQueryCallback() const
	{
		return *QueryCallback;
	}

	const FSceneQueryCommonParams::FCollisionFilterFunctions& FSceneQueryCommonParams::GetFilterFunctions() const
	{
		return *FilterFunctions;
	}
} // namespace ChaosInterface
