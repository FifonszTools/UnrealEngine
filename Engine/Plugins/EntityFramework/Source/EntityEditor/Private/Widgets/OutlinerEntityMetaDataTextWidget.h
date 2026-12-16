// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Attribute.h"
#include "Styling/SlateColor.h"
#include "Widgets/OutlinerEntityTextWidget.h"

#include "OutlinerEntityMetaDataTextWidget.generated.h"

//! The colors of the outliner row of an entity that is not loaded. The label and the icon of the row share them.
namespace UE::EntityEditor::NotLoadedEntityLook
{
	//! The color of the name and of the icon: the subdued foreground, as the outliner shows an unloaded actor.
	//! The subdued foreground follows the row, so a selected row needs no color of its own.
	FSlateColor GetNameAndIconColor();

	//! The color of the unique id suffix: dark, so that the name stands out next to it.
	//! A selected row uses the subdued foreground instead, so that the suffix stays readable on the highlight.
	TAttribute<FSlateColor> MakeSuffixColor(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::RowHandle WidgetRow);
}

//! Label of an entity metadata row (FEntityMetaDataTag): the entity's name and its unique id suffix, shown as a loaded entity's label is,
//! but never editable, as there is no object to rename. The name is shown subdued and the suffix dark, since the entity is not loaded.
USTRUCT()
struct FOutlinerEntityMetaDataTextWidgetConstructor : public FOutlinerEntityTextWidgetConstructor
{
	GENERATED_BODY()

public:
	FOutlinerEntityMetaDataTextWidgetConstructor();
	virtual ~FOutlinerEntityMetaDataTextWidgetConstructor() override = default;

	//! Always routes to the non-editable widget, and gives the name and the suffix the colors of an entity that is not loaded.
	virtual TSharedPtr<SWidget> CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::IUiProvider* DataStorageUi, UE::Editor::DataStorage::RowHandle TargetRow, UE::Editor::DataStorage::RowHandle WidgetRow, const UE::Editor::DataStorage::FMetaDataView& Arguments) override;
};
