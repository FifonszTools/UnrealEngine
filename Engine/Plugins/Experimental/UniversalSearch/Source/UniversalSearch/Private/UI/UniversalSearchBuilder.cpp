// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UI/UniversalSearchBuilder.h"

#include "Styling/AppStyle.h"
#include "ToolMenus.h"
#include "UniversalSearchCommands.h"

#define LOCTEXT_NAMESPACE "UniversalSearchModule"

namespace UE::UniversalSearch::UI
{
	void SUniversalSearchBuilder::Shutdown()
	{
		// Remove the tool menu sections/entries this builder registered (owned by `this`).
		UToolMenus::UnregisterOwner(this);
	}

	void SUniversalSearchBuilder::Initialize()
	{
		// Every editor's main menu is followed by this toolbar.
		FToolMenuOwnerScoped OwnerScoped(this);
		UToolMenu* TitleBar = UToolMenus::Get()->ExtendMenu("MainFrame.TitleBar");
		TitleBar->FindOrAddSection(NAME_None).AddEntry(FToolMenuEntry::InitToolBarButton(FUniversalSearchCommands::Get().OpenSearch,
			LOCTEXT("SearchButton", "Search..."), LOCTEXT("SearchButtonToolTip", "Search entities, prefabs, assets and Verse."),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Search"), NAME_None, FName(TEXT("UniversalSearchButton"))));
	}
} // namespace UE::UniversalSearch::UI

#undef LOCTEXT_NAMESPACE
