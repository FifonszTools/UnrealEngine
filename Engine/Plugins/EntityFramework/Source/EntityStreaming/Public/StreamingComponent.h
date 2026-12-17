// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Component.h"
#include "StreamingFilter.h"
#include "SceneGraph.streaming_component.gen.h"
#include "SceneGraph.entity_streaming_policy.gen.h"
#include "SceneGraph.children_streaming_policy.gen.h"

using EEntityStreamingPolicy = Eentity_streaming_policy;
using EChildrenStreamingPolicy = Echildren_streaming_policy;

namespace verse
{

class streaming_component : public component
{
	STREAMING_COMPONENT_DEF();

public:
	/** The streaming component is streaming configuration only and does not need to be replicated. */
	ENTITYSTREAMING_API virtual ELifetimeCondition GetReplicationCondition() const override;

	/** Streaming configuration is compiled into UEntityStreamingAssetUserData at cook time and has no runtime behavior. */
	virtual bool IsEditorOnly() const override { return true; }

	inline TOptional<EEntityStreamingPolicy> GetStreamingEntityPolicy() const
	{
		return EntityStreamingPolicy.Get();
	}

	inline TOptional<EChildrenStreamingPolicy> GetStreamingChildrenPolicy() const
	{
		return ChildrenStreamingPolicy.Get();
	}

	inline TOptional<double> GetStreamingDistance() const
	{
		return StreamingDistance.Get();
	}

	/** The classes of the streaming filters the entity lists. See EntityStreamingFilters.h. */
	inline TArray<UClass*> GetFilters() const
	{
		TArray<UClass*> FilterClasses;
		for (const verse::concrete_subtype<verse::streaming_filter>& FilterClass : Filters.Get())
		{
			// An entry can be empty: one just added in the editor, or one whose class is gone.
			if (UClass* Class = FilterClass.AsUEClassNullableUnsafeDoNotUse())
			{
				FilterClasses.Add(Class);
			}
		}
		return FilterClasses;
	}

	/** The number of entries of the list of filters, the empty ones included. */
	inline int32 GetNumFilterEntries() const
	{
		return Filters.Get().Num();
	}

#if WITH_EDITOR
	/**
	 * Sets the streaming settings of a component from code, for tools that author entities (a map converter, for one).
	 * An unset value is inherited from the entity above. The distance is in world units.
	 * Under overridable serialization the caller also records the fields it sets as overridden, or a save drops them.
	 */
	inline void InitStreamingSettings(const TOptional<EEntityStreamingPolicy>& InEntityStreamingPolicy,
		const TOptional<EChildrenStreamingPolicy>& InChildrenStreamingPolicy, const TOptional<double>& InStreamingDistance,
		TConstArrayView<UClass*> InFilters = {})
	{
		if (EntityStreamingPolicy.Get() != InEntityStreamingPolicy)
		{
			EntityStreamingPolicy.Init(InEntityStreamingPolicy, this);
		}
		if (ChildrenStreamingPolicy.Get() != InChildrenStreamingPolicy)
		{
			ChildrenStreamingPolicy.Init(InChildrenStreamingPolicy, this);
		}
		if (StreamingDistance.Get() != InStreamingDistance)
		{
			StreamingDistance.Init(InStreamingDistance, this);
		}

		TArray<verse::concrete_subtype<verse::streaming_filter>> FilterSubtypes;
		FilterSubtypes.Reserve(InFilters.Num());
		for (UClass* FilterClass : InFilters)
		{
			if (FilterClass && FilterClass->IsChildOf(verse::streaming_filter::StaticClass()))
			{
				FilterSubtypes.Emplace(FilterClass);
			}
		}
		const TArray<verse::concrete_subtype<verse::streaming_filter>>& CurrentFilters = Filters.Get();
		bool bFiltersDiffer = CurrentFilters.Num() != FilterSubtypes.Num();
		for (int32 Index = 0; !bFiltersDiffer && Index < CurrentFilters.Num(); ++Index)
		{
			if (CurrentFilters[Index].AsUEClassNullableUnsafeDoNotUse() != FilterSubtypes[Index].AsUEClassNullableUnsafeDoNotUse())
			{
				bFiltersDiffer = true;
			}
		}
		if (bFiltersDiffer)
		{
			Filters.Init(MoveTemp(FilterSubtypes), this);
		}
	}
#endif

protected:
	TVal<TOptional<EEntityStreamingPolicy>> EntityStreamingPolicy;
	TVal<TOptional<EChildrenStreamingPolicy>> ChildrenStreamingPolicy;
	TVal<TOptional<double>> StreamingDistance;
	TVal<TArray<verse::concrete_subtype<verse::streaming_filter>>> Filters;
};

} // verse