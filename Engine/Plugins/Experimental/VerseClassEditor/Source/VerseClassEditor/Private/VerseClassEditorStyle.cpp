// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseClassEditorStyle.h"

#include "Interfaces/IPluginManager.h"
#include "Styling/SlateStyle.h"
#include "Brushes/SlateImageBrush.h"
#include "Styling/SlateStyleRegistry.h"
#include "TedsNavigationContextStyle.h"
#include "Widgets/NavigationBarStyle.h"

const FName FVerseClassEditorStyle::OpenTabsIconName("VerseClassEditor.OpenTabs");
const FName FVerseClassEditorStyle::NavigationBarStyleName("VerseClassEditor.NavigationBar");

TSharedPtr<FSlateStyleSet> FVerseClassEditorStyle::StyleSet;

void FVerseClassEditorStyle::Register()
{
	if (StyleSet.IsValid())
	{
		return;
	}

	StyleSet = MakeShared<FSlateStyleSet>(GetStyleSetName());

	if (const TSharedPtr<IPlugin> Plugin = IPluginManager::Get().FindPlugin(TEXT("VerseClassEditor")))
	{
		StyleSet->SetContentRoot(Plugin->GetContentDir() / TEXT("Slate"));
	}

	const FVector2f Icon20x20(20.0f, 20.0f);
	StyleSet->Set(OpenTabsIconName, new FSlateVectorImageBrush(StyleSet->RootToContentDir(TEXT("Icons/OpenTabs"), TEXT(".svg")), Icon20x20));

	// Registered by TedsNavigationContext, which this module depends on, so it is up before this is.
	FNavigationBarStyle NavigationBarStyle = FSlateStyleRegistry::FindSlateStyle(UE::Editor::DataStorage::NavigationContext::FTedsNavigationContextStyle::GetStyleSetName())
		? UE::Editor::DataStorage::NavigationContext::FTedsNavigationContextStyle::GetLargeNavigationBarStyle()
		: FNavigationBarStyle::GetDefault();
	NavigationBarStyle.SetBackgroundBrush(FSlateNoResource());
	StyleSet->Set(NavigationBarStyleName, NavigationBarStyle);

	FSlateStyleRegistry::RegisterSlateStyle(*StyleSet);
}

void FVerseClassEditorStyle::Unregister()
{
	if (StyleSet.IsValid())
	{
		FSlateStyleRegistry::UnRegisterSlateStyle(*StyleSet);
		StyleSet.Reset();
	}
}

FName FVerseClassEditorStyle::GetStyleSetName()
{
	static const FName StyleSetName("VerseClassEditorStyle");
	return StyleSetName;
}
