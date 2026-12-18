// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rack/AudioToolkitAnalyzerRackUnitRegistry.h"

#include "Misc/AssertionMacros.h"

namespace UE::Audio::WidgetToolkit
{
	FAudioToolkitAnalyzerRackUnitRegistry& FAudioToolkitAnalyzerRackUnitRegistry::Get()
	{
		static FAudioToolkitAnalyzerRackUnitRegistry Registry;

		return Registry;
	}

	FAudioToolkitAnalyzerRackUnitTypeHandle FAudioToolkitAnalyzerRackUnitRegistry::RegisterUnitType(FAudioToolkitAnalyzerRackUnitType InUnitType)
	{
		const bool bNameTaken = UnitTypes.ContainsByPredicate([&InUnitType](const FAudioToolkitAnalyzerRackUnitType& InRegistered)
		{
			return InRegistered.Name == InUnitType.Name;
		});

		if (!ensureMsgf(!bNameTaken, TEXT("Analyzer rack unit type '%s' is already registered."), *InUnitType.Name.ToString()))
		{
			return FAudioToolkitAnalyzerRackUnitTypeHandle();
		}

		// A rack's layout name joins the unit type names with underscores, so a name holding one would make it ambiguous.
		const FString NameString = InUnitType.Name.ToString();

		if (!ensureMsgf(!NameString.Contains(TEXT("_")), TEXT("Analyzer rack unit type name '%s' contains an underscore."), *NameString))
		{
			return FAudioToolkitAnalyzerRackUnitTypeHandle();
		}

		FAudioToolkitAnalyzerRackUnitTypeHandle Handle;
		Handle.Id = NextUnitTypeId++;

		UnitTypes.Add(MoveTemp(InUnitType));
		UnitTypeIds.Add(Handle.Id);

		return Handle;
	}

	void FAudioToolkitAnalyzerRackUnitRegistry::UnregisterUnitType(FAudioToolkitAnalyzerRackUnitTypeHandle InHandle)
	{
		const int32 Index = UnitTypeIds.Find(InHandle.Id);

		if (Index != INDEX_NONE)
		{
			UnitTypes.RemoveAt(Index);
			UnitTypeIds.RemoveAt(Index);
		}
	}

	TConstArrayView<FAudioToolkitAnalyzerRackUnitType> FAudioToolkitAnalyzerRackUnitRegistry::GetUnitTypes() const
	{
		return UnitTypes;
	}
}
