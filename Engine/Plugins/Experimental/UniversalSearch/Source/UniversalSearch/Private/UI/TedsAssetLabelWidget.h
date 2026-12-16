// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/CommonTypes.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "Widgets/AssetDataLabelWidget.h"

#include "TedsAssetLabelWidget.generated.h"

class ISceneOutliner;

UCLASS()
class UTedsAssetLabelWidgetFactory : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	virtual ~UTedsAssetLabelWidgetFactory() override = default;

	virtual void RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
		UE::Editor::DataStorage::IUiProvider& DataStorageUi) const override;
};

USTRUCT(meta = (DisplayName = "Label for assets"))
struct FTedsAssetLabelWidgetTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FTedsAssetLabelWidgetConstructor : public FAssetDataLabelWidgetConstructor
{
	GENERATED_BODY()

public:
	FTedsAssetLabelWidgetConstructor();
	virtual ~FTedsAssetLabelWidgetConstructor() override = default;

	/** The name only: the result's thumbnail column shows the icon. */
	virtual TSharedPtr<SWidget> CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::IUiProvider* DataStorageUi,
		UE::Editor::DataStorage::RowHandle TargetRow, UE::Editor::DataStorage::RowHandle WidgetRow,
		const UE::Editor::DataStorage::FMetaDataView& Arguments) override;

protected:
	virtual TConstArrayView<const UScriptStruct*> GetAdditionalColumnsList() const override;
	virtual bool SetColumns(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::RowHandle WidgetRow) override;

private:
	static void OpenInContentBrowser(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::RowHandle DataRow);
};
