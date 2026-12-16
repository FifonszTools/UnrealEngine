// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Entity/EntityTickUpdates.h"

namespace UE::StateStream::Private
{
	uint64 FProducerTickUpdates::GetAllocatedSize() const
	{
		uint64 AllocatedSize = TickComponents.GetAllocatedSize() + GetEntitySize();
		for (const TUniquePtr<FTickBaseState>& ComponentValues : TickComponents)
		{
			if (ComponentValues)
			{
				AllocatedSize += ComponentValues->GetAllocatedSize();
			}
		}
		return AllocatedSize;
	}

	uint64 FProducerTickUpdates::GetEntitySize() const
	{
		return CreatedEntities.GetAllocatedSize() + DeletedEntities.GetAllocatedSize() + TaggedEntities.GetAllocatedSize() + (JoinEntities ? sizeof(FChunkedBitArray) + JoinEntities->GetAllocatedSize() : 0);
	}
}
