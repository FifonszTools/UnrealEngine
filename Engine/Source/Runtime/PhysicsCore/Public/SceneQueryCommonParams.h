// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "PhysicsInterfaceTypesCore.h"
#include "ChaosInterfaceWrapperCore.h"
#include "Chaos/CollisionFilterData.h"
#include "Chaos/CollisionFilterPolicy.h"

class ICollisionQueryFilterCallback;

namespace ChaosInterface
{
	/**
	 * The table must be the one of the solver whose acceleration structure is queried (FPBDRigidsSolver::GetFilterFunctions).
	 * The params point at the callback and the table without owning them, so both must outlive the params.
	 */
	struct FSceneQueryCommonParams
	{
		using FQueryFilterData = Chaos::Filter::FQueryFilterData;
		using FCollisionFilterFunctions = Chaos::Filter::FCollisionFilterFunctions;

		PHYSICSCORE_API explicit FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback, const FCollisionFilterFunctions& InFilterFunctions);
		PHYSICSCORE_API explicit FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback, const FCollisionFilterFunctions& InFilterFunctions, const FQueryFilterData& InFilterData, FChaosQueryFlags InFlags, const FQueryDebugParams& InDebugParams = {});
		PHYSICSCORE_API explicit FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback, const FCollisionFilterFunctions& InFilterFunctions, const FQueryFilterData& InFilterData, EQueryFlags InFlags, const FQueryDebugParams& InDebugParams = {});

		// A temporary table would dangle
		FSceneQueryCommonParams(ICollisionQueryFilterCallback&, const FCollisionFilterFunctions&&) = delete;
		FSceneQueryCommonParams(ICollisionQueryFilterCallback&, const FCollisionFilterFunctions&&, const FQueryFilterData&, FChaosQueryFlags, const FQueryDebugParams& = {}) = delete;
		FSceneQueryCommonParams(ICollisionQueryFilterCallback&, const FCollisionFilterFunctions&&, const FQueryFilterData&, EQueryFlags, const FQueryDebugParams& = {}) = delete;

		// The constructors that take no table use the default collision filter functions
		PHYSICSCORE_API explicit FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback);
		PHYSICSCORE_API explicit FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback, const FQueryFilterData& InFilterData, FChaosQueryFlags InFlags, const FQueryDebugParams& InDebugParams = {});
		PHYSICSCORE_API explicit FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback, const FQueryFilterData& InFilterData, EQueryFlags InFlags, const FQueryDebugParams& InDebugParams = {});

		PRAGMA_DISABLE_DEPRECATION_WARNINGS
		// Temporary constructor for deprecated code.
		UE_INTERNAL PHYSICSCORE_API explicit FSceneQueryCommonParams(ICollisionQueryFilterCallback& InQueryCallback, const FChaosQueryFilterData& InFilterData, const FQueryDebugParams& InDebugParams = {});
		PRAGMA_ENABLE_DEPRECATION_WARNINGS

		PHYSICSCORE_API ICollisionQueryFilterCallback& GetQueryCallback() const;

		PHYSICSCORE_API const FCollisionFilterFunctions& GetFilterFunctions() const;

		FQueryFilterData FilterData;
		FChaosQueryFlags Flags;
		FQueryDebugParams DebugParams;

	private:
		ICollisionQueryFilterCallback* QueryCallback = nullptr;
		const FCollisionFilterFunctions* FilterFunctions = nullptr;
	};
} // namespace ChaosInterface
