// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GaussianSplatEditorStyle.h"

#include "Interfaces/IPluginManager.h"
#include "Misc/Paths.h"
#include "Brushes/SlateColorBrush.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Styling/SlateStyle.h"
#include "Styling/SlateStyleMacros.h"
#include "Styling/SlateStyleRegistry.h"
#include "Styling/StyleColors.h"
#include "Styling/ToolBarStyle.h"

TSharedPtr<FSlateStyleSet> FGaussianSplatEditorStyle::StyleSet = nullptr;

void FGaussianSplatEditorStyle::Initialize()
{
	if (StyleSet.IsValid())
	{
		return;
	}

	StyleSet = MakeShared<FSlateStyleSet>(GetStyleSetName());

	// Brush macros resolve paths against the content root
#define RootToContentDir StyleSet->RootToContentDir
	StyleSet->SetContentRoot(IPluginManager::Get().FindPlugin(TEXT("GaussianSplat"))->GetBaseDir() / TEXT("Resources/Icons"));
	StyleSet->Set("GaussianSplatEditor.BoxSelection", new IMAGE_BRUSH_SVG("BoxSelection", CoreStyleConstants::Icon20x20));
	StyleSet->Set("GaussianSplatEditor.PolygonalSelection", new IMAGE_BRUSH_SVG("PolySelection", CoreStyleConstants::Icon20x20));
	StyleSet->Set("GaussianSplatEditor.LassoSelection", new IMAGE_BRUSH_SVG("Lasso", CoreStyleConstants::Icon20x20));

	StyleSet->SetContentRoot(FPaths::EngineContentDir() / TEXT("Editor/Slate"));
	StyleSet->Set("GaussianSplatEditor.ObjectSelection", new IMAGE_BRUSH_SVG("Starship/MainToolbar/select", CoreStyleConstants::Icon20x20));
	StyleSet->Set("GaussianSplatEditor.PaintSelection", new IMAGE_BRUSH_SVG("Starship/Common/Paintbrush", CoreStyleConstants::Icon20x20));
	StyleSet->Set("GaussianSplatEditor.InvertSelection", new IMAGE_BRUSH_SVG("Starship/Common/SelectInvert_16", CoreStyleConstants::Icon20x20));

	StyleSet->SetContentRoot(FPaths::EngineContentDir() / TEXT("Slate"));
	StyleSet->Set("GaussianSplatEditor.HideSelected", new IMAGE_BRUSH_SVG("Starship/Common/hidden", CoreStyleConstants::Icon20x20));
#undef RootToContentDir

	// The palette background and separator brushes share a color, so the separator is recolored
	FToolBarStyle PaletteToolBarStyle = FAppStyle::Get().GetWidgetStyle<FToolBarStyle>("PaletteToolBar");
	PaletteToolBarStyle.SetSeparatorBrush(FSlateColorBrush(FStyleColors::Hover));
	PaletteToolBarStyle.SetSeparatorPadding(FMargin(4.0f, 4.0f));
	StyleSet->Set(GetPaletteToolBarStyleName(), PaletteToolBarStyle);

	FSlateStyleRegistry::RegisterSlateStyle(*StyleSet);
}

void FGaussianSplatEditorStyle::Shutdown()
{
	if (StyleSet.IsValid())
	{
		FSlateStyleRegistry::UnRegisterSlateStyle(*StyleSet);
		ensure(StyleSet.IsUnique());
		StyleSet.Reset();
	}
}

const ISlateStyle& FGaussianSplatEditorStyle::Get()
{
	check(StyleSet.IsValid());
	return *StyleSet;
}

FName FGaussianSplatEditorStyle::GetStyleSetName()
{
	static const FName StyleSetName(TEXT("GaussianSplatEditorStyle"));
	return StyleSetName;
}

FName FGaussianSplatEditorStyle::GetPaletteToolBarStyleName()
{
	static const FName PaletteToolBarStyleName(TEXT("GaussianSplatEditor.PaletteToolBar"));
	return PaletteToolBarStyleName;
}
