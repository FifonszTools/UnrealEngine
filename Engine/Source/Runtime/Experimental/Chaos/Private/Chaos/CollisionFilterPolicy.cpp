// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Chaos/CollisionFilterPolicy.h"

namespace Chaos::Filter
{
	// Interim: the default table as wrappers over today's channel-mask filter functions, with an FShapeUnionFilterData
	// in the union. Slice 2 of the collision filtering re-cut replaces this block with the channel-mask policy.
	namespace
	{
		ENarrowFilterResult InterimChannelMaskSimNarrow(const void* /*UserData*/, const FShapeFilterData& Shape0, const FShapeFilterData& Shape1)
		{
			return Shape0.NarrowFilter(Shape1);
		}

		ENarrowFilterResult InterimChannelMaskQueryNarrow(const void* /*UserData*/, const FQueryFilterData& Query, const FShapeFilterData& Shape)
		{
			return Query.NarrowFilter(Shape);
		}

		void InterimChannelMaskAccumulateUnion(const void* /*UserData*/, FParticleFilterUnion& Union, const FShapeFilterData& Shape, bool bQueryEnabled, bool bSimOrProbe)
		{
			FShapeUnionFilterData UnionData = Union.ReadPolicyData<FShapeUnionFilterData>();
			UnionData.Combine(Shape, bQueryEnabled, bSimOrProbe);
			Union.WritePolicyData(UnionData);
		}

		EBroadFilterResult InterimChannelMaskSimBroad(const void* /*UserData*/, const FParticleFilterUnion& Union0, const FParticleFilterUnion& Union1)
		{
			return Union0.ReadPolicyData<FShapeUnionFilterData>().BroadFilter(Union1.ReadPolicyData<FShapeUnionFilterData>());
		}

		EBroadFilterResult InterimChannelMaskQueryBroad(const void* /*UserData*/, const FParticleFilterUnion& Union, const FQueryFilterData& Query)
		{
			return Union.ReadPolicyData<FShapeUnionFilterData>().BroadFilter(Query);
		}

		constinit const FCollisionFilterFunctions InterimChannelMaskFilterFunctions =
		{
			.SimNarrow = &InterimChannelMaskSimNarrow,
			.QueryNarrow = &InterimChannelMaskQueryNarrow,
			.AccumulateUnion = &InterimChannelMaskAccumulateUnion,
			.SimBroad = &InterimChannelMaskSimBroad,
			.QueryBroad = &InterimChannelMaskQueryBroad,
			.DebugName = TEXT("ChannelMask"),
		};
	}

	const FCollisionFilterFunctions& GetDefaultFilterFunctions()
	{
		return InterimChannelMaskFilterFunctions;
	}
} // namespace Chaos::Filter
