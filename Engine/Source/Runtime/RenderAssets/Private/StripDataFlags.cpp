// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StripDataFlags.h"

#include "Serialization/Archive.h"

#if WITH_EDITORONLY_DATA
#include "Interfaces/ITargetPlatform.h"

// The target platform only answers this WITH_ENGINE. A program cooks audio and visual data for every platform.
static bool AllowAudioVisualData(const ITargetPlatformControls& Controls)
{
#if WITH_ENGINE
	return Controls.AllowAudioVisualData();
#else
	return true;
#endif
}
#endif // WITH_EDITORONLY_DATA

/*-----------------------------------------------------------------------------
	Serialized data stripping.
-----------------------------------------------------------------------------*/
FStripDataFlags::FStripDataFlags( class FArchive& Ar, uint8 InClassFlags /*= 0*/, const FPackageFileVersion& InVersion /*= GOldestLoadablePackageFileUEVersion */ )
{
	check(InVersion >= VER_UE4_OLDEST_LOADABLE_PACKAGE);
	if (Ar.UEVer().IsCompatible(InVersion))
	{
#if WITH_EDITORONLY_DATA
		if (Ar.IsCooking())
		{
			// When cooking GlobalStripFlags are automatically generated based on the current target
			// platform's properties.
			GlobalStripFlags |= Ar.CookingTarget()->HasEditorOnlyData() ? static_cast<uint8>(FStripDataFlags::EStrippedData::None) : static_cast<uint8>(FStripDataFlags::EStrippedData::EditorOnly);
			GlobalStripFlags |= AllowAudioVisualData(*Ar.CookingTarget()) ? static_cast<uint8>(FStripDataFlags::EStrippedData::None) : static_cast<uint8>(FStripDataFlags::EStrippedData::AudioVisual);
			GlobalStripFlags |= Ar.CookingTarget()->SupportsFeature(ETargetPlatformFeatures::CanCookPackages) ? static_cast<uint8>(FStripDataFlags::EStrippedData::None) : static_cast<uint8>(FStripDataFlags::EStrippedData::NeededForCooking);
			ClassStripFlags = InClassFlags;
		}
#endif
		Ar << GlobalStripFlags;
		Ar << ClassStripFlags;
	}
}

FStripDataFlags::FStripDataFlags( class FArchive& Ar, uint8 InGlobalFlags, uint8 InClassFlags, const FPackageFileVersion& InVersion /*= GOldestLoadablePackageFileUEVersion */)
{
	check(InVersion >= VER_UE4_OLDEST_LOADABLE_PACKAGE);
	if (Ar.UEVer().IsCompatible(InVersion))
	{
		if (Ar.IsCooking())
		{
			// Don't generate global strip flags and use the ones passed in by the caller.
			GlobalStripFlags = InGlobalFlags;
			ClassStripFlags = InClassFlags;
		}
		Ar << GlobalStripFlags;
		Ar << ClassStripFlags;
	}
}

/*-----------------------------------------------------------------------------
Serialized data stripping.
-----------------------------------------------------------------------------*/
FStripDataFlags::FStripDataFlags(FStructuredArchive::FSlot Slot, uint8 InClassFlags /*= 0*/, const FPackageFileVersion& InVersion /*= GOldestLoadablePackageFileUEVersion */)
{
	FArchive& UnderlyingArchive = Slot.GetUnderlyingArchive();
	FStructuredArchive::FRecord Record = Slot.EnterRecord();

	check(InVersion >= VER_UE4_OLDEST_LOADABLE_PACKAGE);
	if (UnderlyingArchive.UEVer().IsCompatible(InVersion))
	{
#if WITH_EDITORONLY_DATA
		if (UnderlyingArchive.IsCooking())
		{
			// When cooking GlobalStripFlags are automatically generated based on the current target
			// platform's properties.
			GlobalStripFlags |= UnderlyingArchive.IsFilterEditorOnly() ? static_cast<uint8>(FStripDataFlags::EStrippedData::EditorOnly) : static_cast<uint8>(FStripDataFlags::EStrippedData::None);
			GlobalStripFlags |= !AllowAudioVisualData(*UnderlyingArchive.CookingTarget()) ? static_cast<uint8>(FStripDataFlags::EStrippedData::AudioVisual) : static_cast<uint8>(FStripDataFlags::EStrippedData::None);
			GlobalStripFlags |= UnderlyingArchive.CookingTarget()->SupportsFeature(ETargetPlatformFeatures::CanCookPackages) ? static_cast<uint8>(FStripDataFlags::EStrippedData::None) : static_cast<uint8>(FStripDataFlags::EStrippedData::NeededForCooking);
			ClassStripFlags = InClassFlags;
		}
#endif
		Record << SA_VALUE(TEXT("GlobalStripFlags"), GlobalStripFlags);
		Record << SA_VALUE(TEXT("ClassStripFlags"), ClassStripFlags);
	}
}

FStripDataFlags::FStripDataFlags(FStructuredArchive::FSlot Slot, uint8 InGlobalFlags, uint8 InClassFlags, const FPackageFileVersion& InVersion /*= GOldestLoadablePackageFileUEVersion */)
{
	FArchive& UnderlyingArchive = Slot.GetUnderlyingArchive();
	FStructuredArchive::FRecord Record = Slot.EnterRecord();

	check(InVersion >= VER_UE4_OLDEST_LOADABLE_PACKAGE);
	if (UnderlyingArchive.UEVer().IsCompatible(InVersion))
	{
		if (UnderlyingArchive.IsCooking())
		{
			// Don't generate global strip flags and use the ones passed in by the caller.
			GlobalStripFlags = InGlobalFlags;
			ClassStripFlags = InClassFlags;
		}
		Record << SA_VALUE(TEXT("GlobalStripFlags"), GlobalStripFlags);
		Record << SA_VALUE(TEXT("ClassStripFlags"), ClassStripFlags);
	}
}
