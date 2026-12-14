// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Physics/MassPhysicsBodyInstanceOwnership.h"
#include "Templates/SharedPointer.h"

struct FBodyInstance;
struct FMassExecutionContext;

namespace UE::MassEngine::Physics
{
	/** One result to report. The shared pointer keeps the body alive until the report runs. */
	struct FBodyInstanceInitializationNotification
	{
		/** Checked again when the report runs: made off the game thread, a report can name an owner that is dying. */
		FMassPhysicsBodyInstanceOwnership Ownership;
		TSharedPtr<FBodyInstance> BodyInstance;
		EMassPhysicsBodyInstanceInitializationResult Result = EMassPhysicsBodyInstanceInitializationResult::Skipped;
	};

	/**
	 * Reports each result to its delegate. A body whose owner is gone, or whose delegate is unbound because it was reported to no
	 * one, is terminated: nothing else would.
	 * Game thread only, outside the physics write lock.
	 */
	void NotifyBodyInstanceOwners(TConstArrayView<FBodyInstanceInitializationNotification> Notifications);

	/** Reports now on the game thread, else at the next command flush of Context, which runs on the game thread. */
	void NotifyBodyInstanceOwners(FMassExecutionContext& Context, TArray<FBodyInstanceInitializationNotification>&& Notifications);
}
