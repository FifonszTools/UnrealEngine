// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SoundContainerEditorHooks.h"

#include "Containers/Map.h"
#include "SoundContainer.h"
#include "Templates/Tuple.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/TopLevelAssetPath.h"

namespace UE::SoundContainer::Editor
{
	namespace SoundContainerEditorHooksPrivate
	{
		// Each registration by its holder's path and the container's path within it, which a type Live Coding reinstances
		// keeps. Game thread only.
		TMap<TPair<FTopLevelAssetPath, FName>, const FSoundContainerRules*>& GetRegisteredRules()
		{
			static TMap<TPair<FTopLevelAssetPath, FName>, const FSoundContainerRules*> RegisteredRules;
			return RegisteredRules;
		}

		TSharedPtr<ISoundContainerPreview>& GetRegisteredPreview()
		{
			static TSharedPtr<ISoundContainerPreview> RegisteredPreview;
			return RegisteredPreview;
		}
	} // namespace SoundContainerEditorHooksPrivate

	const FSoundContainerRules& GetDefaultRules()
	{
		static const FSoundContainerRules Rules
		{
			.ContainerDataType = FSoundContainerPlaybackData::StaticStruct(),
			.EntryDataType = FSoundContainerEntryPlaybackData::StaticStruct()
		};
		return Rules;
	}

	void RegisterRules(const UStruct& HolderStruct, const FName ContainerPath, const FSoundContainerRules& Rules)
	{
		SoundContainerEditorHooksPrivate::GetRegisteredRules().Add({ HolderStruct.GetStructPathName(), ContainerPath }, &Rules);
	}

	void UnregisterRules(const UStruct& HolderStruct, const FName ContainerPath, const FSoundContainerRules& Rules)
	{
		TMap<TPair<FTopLevelAssetPath, FName>, const FSoundContainerRules*>& RegisteredRules = SoundContainerEditorHooksPrivate::GetRegisteredRules();
		const TPair<FTopLevelAssetPath, FName> Key(HolderStruct.GetStructPathName(), ContainerPath);
		const FSoundContainerRules* const* Registered = RegisteredRules.Find(Key);
		if (Registered && *Registered == &Rules)
		{
			RegisteredRules.Remove(Key);
		}
	}

	const FSoundContainerRules& FindRules(const UStruct& HolderStruct, const FName ContainerPath)
	{
		for (const UStruct* Struct = &HolderStruct; Struct; Struct = Struct->GetSuperStruct())
		{
			// If the UStruct sits inside another UObject, as the UFunction that holds a Blueprint function's local variables sits
			// in its class, then it has no registration, since only a UStruct directly inside its package has a path name.
			if (Struct->GetOuter() != Struct->GetPackage())
			{
				continue;
			}

			if (const FSoundContainerRules* const* Rules = SoundContainerEditorHooksPrivate::GetRegisteredRules().Find({ Struct->GetStructPathName(), ContainerPath }))
			{
				return **Rules;
			}
		}
		return GetDefaultRules();
	}

	void RegisterPreview(const TSharedRef<ISoundContainerPreview>& Preview)
	{
		SoundContainerEditorHooksPrivate::GetRegisteredPreview() = Preview;
	}

	void UnregisterPreview(const TSharedRef<ISoundContainerPreview>& Preview)
	{
		TSharedPtr<ISoundContainerPreview>& Registered = SoundContainerEditorHooksPrivate::GetRegisteredPreview();
		if (Registered.Get() == &Preview.Get())
		{
			Registered.Reset();
		}
	}

	TSharedPtr<ISoundContainerPreview> FindPreview()
	{
		return SoundContainerEditorHooksPrivate::GetRegisteredPreview();
	}
} // namespace UE::SoundContainer::Editor
