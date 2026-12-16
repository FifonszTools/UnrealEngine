// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Widgets/OutlinerIconWidget.h"

#include "OutlinerEntityMetaDataIconWidget.generated.h"

//! Registers the icon of an entity metadata row.
UCLASS()
class UOutlinerEntityMetaDataIconWidgetFactory : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	virtual void RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage, UE::Editor::DataStorage::IUiProvider& DataStorageUi) const override;
};

//! Icon of an entity metadata row (FEntityMetaDataTag): the icon of the generic outliner row, shown subdued as the name is,
//! since the entity is not loaded.
USTRUCT()
struct FOutlinerEntityMetaDataIconWidgetConstructor : public FOutlinerIconWidgetConstructor
{
	GENERATED_BODY()

public:
	FOutlinerEntityMetaDataIconWidgetConstructor();
	virtual ~FOutlinerEntityMetaDataIconWidgetConstructor() override = default;

	//! Makes the generic icon, then gives it the color of an entity that is not loaded.
	virtual TSharedPtr<SWidget> CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::IUiProvider* DataStorageUi, UE::Editor::DataStorage::RowHandle TargetRow, UE::Editor::DataStorage::RowHandle WidgetRow, const UE::Editor::DataStorage::FMetaDataView& Arguments) override;

protected:
	//! The generic logic of the override badge. It is given here because the generic constructor does not export its own.
	virtual const FOutlinerIconWidgetLogic& GetLogic() const override;
};
