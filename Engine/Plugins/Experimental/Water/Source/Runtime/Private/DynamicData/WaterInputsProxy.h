// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "WaterStageType.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "DynamicData/WaterStageDisplacement.h"
#include "Inputs/WaterInputRegistration.h"
#include "Templates/SharedPointer.h"

class FWaterInputProxy;

/** Render-thread ownership and stage routing for registered inputs. Construct with MakeShared before registering inputs. */
class FWaterInputsProxy : public TSharedFromThis<FWaterInputsProxy>
{
public:
	/** Borrow the sorted inputs supporting StageType; valid until input membership changes. */
	TConstArrayView<const FWaterInputProxy*> GetInputs(FWaterStageTypeId StageType) const;

	/** Borrow all registered inputs in registration order, rebuilding derived lists if dirty. */
	TConstArrayView<const FWaterInputProxy*> GetAllInputs() const { SortInputs(); return AllInputs; }

	/** Borrow displacement inputs and cached culling bounds, rebuilding if membership changed. */
	const FWaterStageDisplacement::FInputList& GetDisplacementInputs() const { SortInputs(); return DisplacementInputs; }

	/** Refresh culling bounds after changing inputs' bounds or zones. Requires no active generation. */
	void RefreshInputBounds() const;

	/** Register outside input consumption; the returned handle owns removal. SortOrder preserves ordering across replacement. */
	[[nodiscard]] FWaterInputHandle RegisterInput(TSharedRef<FWaterInputProxy> Input, uint64 SortOrder = MAX_uint64);

	/** Freeze membership while borrowed lists are consumed. Pair each call with EndInputConsumption on the render thread. */
	void BeginInputConsumption();

	/** Apply deferred removals when the outermost consumer finishes. */
	void EndInputConsumption();

private:
	friend class FWaterStageInputRoutingTest;
	friend class FWaterSceneExtension;
	friend class FWaterInputComponentLifetimeTest;
	friend class FWaterInputPublicationTest;

	void SortInputs() const;
	void BuildInputLists(TConstArrayView<const FWaterInputProxy*> InInputs) const;
	void UnregisterInput(uint64 Id);

	struct FRegisteredInput
	{
		uint64 Id = 0;
		uint64 SortOrder = MAX_uint64;
		TSharedRef<FWaterInputProxy> Input;
	};

	TArray<FRegisteredInput, TInlineAllocator<4>> RegisteredInputs;

	/** Never reuse IDs: a stale token must not remove a later registration. */
	uint64 NextRegistrationId = 1;
	uint32 InputConsumptionDepth = 0;
	mutable bool bInputListsDirty = false;

	/** Retain proxies and their borrowed lists until all active consumers have finished. */
	TArray<uint64, TInlineAllocator<4>> PendingRemovals;
	mutable TArray<const FWaterInputProxy*> AllInputs;
	mutable TMap<FWaterStageTypeId, TArray<const FWaterInputProxy*>> StageInputs;

	/** Cached displacement bounds; refreshed separately from compositing order. */
	mutable FWaterStageDisplacement::FInputList DisplacementInputs;
};
