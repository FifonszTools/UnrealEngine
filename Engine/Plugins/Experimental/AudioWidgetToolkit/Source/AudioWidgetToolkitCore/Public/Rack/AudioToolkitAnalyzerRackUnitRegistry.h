// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "CoreTypes.h"
#include "Misc/CoreMiscDefines.h"
#include "Rack/AudioToolkitAnalyzerRackUnit.h"

#define UE_API AUDIOWIDGETTOOLKITCORE_API

namespace UE::Audio::WidgetToolkit
{
	// Identifies one successful unit type registration; only the registry can make a valid one.
	class FAudioToolkitAnalyzerRackUnitTypeHandle
	{
	public:
		bool IsValid() const
		{
			return Id != INDEX_NONE;
		}

	private:
		friend class FAudioToolkitAnalyzerRackUnitRegistry;

		int32 Id = INDEX_NONE;
	};

	/**
	 * The unit types an analyzer rack can show, in registration order, which is the order of the rack's default layout.
	 * A module registers its unit types at startup and unregisters them at shutdown. Game thread only.
	 */
	class FAudioToolkitAnalyzerRackUnitRegistry
	{
	public:
		// The registry every analyzer rack reads.
		UE_API static FAudioToolkitAnalyzerRackUnitRegistry& Get();

		// Adds a unit type after the ones registered before it; a second type with a name already registered is refused.
		// A name containing an underscore is refused too.
		// Returns the handle that unregisters the unit type, or an invalid handle when it was refused.
		[[nodiscard]] UE_API FAudioToolkitAnalyzerRackUnitTypeHandle RegisterUnitType(FAudioToolkitAnalyzerRackUnitType InUnitType);

		// Removes the unit type the handle registered; an invalid or already unregistered handle removes nothing.
		UE_API void UnregisterUnitType(FAudioToolkitAnalyzerRackUnitTypeHandle InHandle);

		// Valid until the next registration or unregistration.
		UE_API TConstArrayView<FAudioToolkitAnalyzerRackUnitType> GetUnitTypes() const;

	private:
		TArray<FAudioToolkitAnalyzerRackUnitType> UnitTypes;

		// The registration id of each entry in UnitTypes, at the same index.
		TArray<int32> UnitTypeIds;

		int32 NextUnitTypeId = 0;
	};
}

#undef UE_API
