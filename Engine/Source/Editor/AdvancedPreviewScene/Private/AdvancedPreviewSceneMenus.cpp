// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AdvancedPreviewSceneMenus.h"

#include "AdvancedPreviewScene.h"
#include "AdvancedPreviewSceneCommands.h"
#include "AssetViewerSettings.h"
#include "EditorViewportClient.h"
#include "ToolMenus.h"

#define LOCTEXT_NAMESPACE "AdvancedPreviewSceneMenus"

namespace UE::AdvancedPreviewScene::Menus
{

void ExtendAdvancedPreviewSceneSettings(FName InAssetViewerProfileSubmenuName, const FSettingsOptions& InSettingsOptions)
{
	UToolMenu* const Submenu = UToolMenus::Get()->ExtendMenu(InAssetViewerProfileSubmenuName);
	if (!Submenu)
	{
		return;
	}

	FToolMenuSection& Section = Submenu->FindOrAddSection(
		"PreviewSceneSettings",
		LOCTEXT("PreviewProfileSceneSettingsSectionLabel", "Preview Scene Options")
	);

	if (InSettingsOptions.bShowToggleEnvironment)
	{
		Section.AddMenuEntry(
			FAdvancedPreviewSceneCommands::Get().ToggleEnvironment,
			LOCTEXT("ToggleEnvironmentLabel", "Background"),
			LOCTEXT("ToggleEnvironmentTooltip", "Set the visibility of the preview scene's background.")
		);
	}
	
	if (InSettingsOptions.bShowToggleFloor)
	{
		Section.AddMenuEntry(
    		FAdvancedPreviewSceneCommands::Get().ToggleFloor,
    		LOCTEXT("ToggleFloorLabel", "Floor"),
    		LOCTEXT("ToggleFloorTooltip", "Set the visibility of the preview scene's floor.")
    	);
	}
	
	if (InSettingsOptions.bShowTogglePostProcessing)
	{
		Section.AddMenuEntry(
        	FAdvancedPreviewSceneCommands::Get().TogglePostProcessing,
        	LOCTEXT("TogglePostProcessingLabel", "Post Processing"),
        	LOCTEXT("TogglePostProcessingTooltip", "Set whether the preview scene includes post processing.")
        );
	}
}

}

namespace UE::AdvancedPreviewScene
{

void BindDefaultOnSettingsChangedHandler(const TSharedPtr<FAdvancedPreviewScene>& Scene, const TSharedPtr<FEditorViewportClient>& Client)
{
	Scene->OnProfileChanged().AddStatic(&DefaultOnSettingsChangedHandler, Client.ToWeakPtr());
	
	if (FPreviewSceneProfile* Profile = Scene->GetCurrentProfile())
	{
		// Do the initial sync of profile settings to client settings
		DefaultOnSettingsChangedHandler(*Profile, NAME_None, Client);
	}
}

namespace Private
{
	/**
	 * Whether a profile change should copy the profile's show flags to the viewport (see FPreviewSceneProfile::SetShowFlags).
	 * Only a full sync (no property, a profile switch or the whole profile list) or a change to a setting the show flags come
	 * from (FPreviewSceneProfile::IsShowFlagProperty) does. Anything else, such as turning the floor or environment on or off,
	 * leaves the viewport's show flags alone, so flags toggled in the viewport (like Mesh Edges with Alt+9) stay as they are.
	 */
	static bool IsFullProfileSync(FName PropertyName)
	{
		return PropertyName.IsNone()
			|| PropertyName == GET_MEMBER_NAME_CHECKED(FPreviewSceneProfile, ProfileName)
			|| PropertyName == GET_MEMBER_NAME_CHECKED(UAssetViewerSettings, Profiles);
	}

	static bool ShouldApplyProfileShowFlags(FName PropertyName)
	{
		return IsFullProfileSync(PropertyName) || FPreviewSceneProfile::IsShowFlagProperty(PropertyName);
	}
}

void DefaultOnSettingsChangedHandler(const FPreviewSceneProfile& Profile, FName PropertyName, TWeakPtr<FEditorViewportClient> Client)
{
	if (TSharedPtr<FEditorViewportClient> ViewportClient = Client.Pin())
	{
		if (Private::ShouldApplyProfileShowFlags(PropertyName))
		{
			// SetShowFlags writes every profile flag at once. When only Post Processing or Tone Mapping changed, keep the
			// viewport's Mesh Edges (it may have been toggled with Alt+9) instead of resetting it to the profile's value.
			const bool bKeepMeshEdges = !Private::IsFullProfileSync(PropertyName)
				&& PropertyName != GET_MEMBER_NAME_CHECKED(FPreviewSceneProfile, bShowMeshEdges);
			const bool bMeshEdges = ViewportClient->EngineShowFlags.As<FEditorShowFlags>().MeshEdges;

			Profile.SetShowFlags(ViewportClient->EngineShowFlags);

			if (bKeepMeshEdges)
			{
				ViewportClient->EngineShowFlags.AsMutable<FEditorShowFlags>().SetMeshEdges(bMeshEdges);
			}
		}
		
		if (Profile.bRotateLightingRig && !ViewportClient->IsRealtime())
		{
			ViewportClient->SetRealtime(true);
		}
		
		ViewportClient->Invalidate();
	}
}

}

#undef LOCTEXT_NAMESPACE
