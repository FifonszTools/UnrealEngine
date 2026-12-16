// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Misc/CoreMiscDefines.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#define UE_API SOUNDCONTAINEREDITOR_API

class UStruct;
struct FSoundContainer;
struct FSoundContainerRules;

// What the sound container editors ask of the code that holds a container: the rules a container plays under, and a
// preview that plays one of its waves. A module that holds containers registers its own at startup and removes them at
// shutdown; without a registration, the editors fall back to the default rules and offer no preview.
namespace UE::SoundContainer::Editor
{
	// The rules of a container no registration names, as a parameter's value or a Blueprint variable holds one: the
	// built-in playback data types, and every value applied.
	UE_INTERNAL UE_API const FSoundContainerRules& GetDefaultRules();

	// Makes Rules the rules of the container a value of HolderStruct holds at ContainerPath, a binding path relative to the
	// value, e.g. "Context.Sound.Container", replacing any registration of the pair. A UStruct derived from HolderStruct
	// takes it too, unless it has one of its own; a details panel finds rules only through the UStruct that declares the
	// path's first property, though, and stops at an instanced struct, so a container inside one registers on the
	// instanced UStruct, with a path relative to it (see FPropertySoundContainerSource::GetRules). Rules must outlive the
	// registration.
	UE_INTERNAL UE_API void RegisterRules(const UStruct& HolderStruct, FName ContainerPath, const FSoundContainerRules& Rules);

	// Removes the registration of Rules for the pair, if it is the one registered, so a registration that replaced it stays.
	UE_INTERNAL UE_API void UnregisterRules(const UStruct& HolderStruct, FName ContainerPath, const FSoundContainerRules& Rules);

	// The rules registered for the container a value of HolderStruct, or of the nearest UStruct it derives from that has a
	// registration, holds at ContainerPath; the default rules when none has. A UStruct inside another UObject, as the
	// UFunction that holds a Blueprint function's local variables is, has no registration.
	UE_INTERNAL UE_API const FSoundContainerRules& FindRules(const UStruct& HolderStruct, FName ContainerPath);

	/**
	 * Plays one wave of a sound container for an editor, as a lane's Play button does. One preview plays at a time; a
	 * preview's id tells the one a lane started from a later one.
	 */
	class ISoundContainerPreview
	{
	public:
		virtual ~ISoundContainerPreview() = default;

		// Plays the entry at EntryIndex of Sounds alone, a preview already playing stopping first. Returns the new preview's
		// id, or INDEX_NONE when nothing plays.
		virtual int32 Play(const FSoundContainer& Sounds, int32 EntryIndex) = 0;

		// Whether PreviewId is the last preview played, and it has not ended or been stopped.
		virtual bool IsPlaying(int32 PreviewId) const = 0;

		// Brings the preview PreviewId, while it plays, in line with the same entry of Sounds, as edits reach a playing wave.
		virtual void Update(int32 PreviewId, const FSoundContainer& Sounds) = 0;

		// Stops the preview playing.
		virtual void Stop() = 0;
	};

	// Makes Preview the preview the lanes play through, replacing any registered before.
	UE_INTERNAL UE_API void RegisterPreview(const TSharedRef<ISoundContainerPreview>& Preview);

	// Removes Preview, if it is the one registered.
	UE_INTERNAL UE_API void UnregisterPreview(const TSharedRef<ISoundContainerPreview>& Preview);

	// The preview registered; null while none is, and then a lane has no Play button.
	UE_INTERNAL UE_API TSharedPtr<ISoundContainerPreview> FindPreview();
} // namespace UE::SoundContainer::Editor

#undef UE_API
