// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/CommonTypes.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "Widgets/UObjectLabelWidget.h"

#include "TedsObjectInstanceLabelWidget.generated.h"

class ISceneOutliner;

UCLASS()
class UTedsObjectInstanceLabelWidgetFactory : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	virtual ~UTedsObjectInstanceLabelWidgetFactory() override = default;

	virtual void RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
		UE::Editor::DataStorage::IUiProvider& DataStorageUi) const override;
};

USTRUCT(meta = (DisplayName = "Label for instanced objects"))
struct FTedsObjectInstanceLabelWidgetTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FTedsObjectInstanceLabelWidgetConstructor : public FUObjectLabelWidgetConstructor
{
	GENERATED_BODY()

public:
	FTedsObjectInstanceLabelWidgetConstructor();
	virtual ~FTedsObjectInstanceLabelWidgetConstructor() override = default;

	/** The name only: the result's thumbnail column shows the icon. */
	virtual TSharedPtr<SWidget> CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::IUiProvider* DataStorageUi,
		UE::Editor::DataStorage::RowHandle TargetRow, UE::Editor::DataStorage::RowHandle WidgetRow,
		const UE::Editor::DataStorage::FMetaDataView& Arguments) override;

protected:
	virtual TConstArrayView<const UScriptStruct*> GetAdditionalColumnsList() const override;
	virtual bool SetColumns(UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::RowHandle WidgetRow) override;

private:
	static void SelectInOutliner(const UE::Editor::DataStorage::ICoreProvider* DataStorage, TWeakPtr<ISceneOutliner> Outliner, UE::Editor::DataStorage::RowHandle DataRow);
	static void SelectInMostRecentOutliner(const UE::Editor::DataStorage::ICoreProvider* DataStorage, UE::Editor::DataStorage::RowHandle DataRow);
};
