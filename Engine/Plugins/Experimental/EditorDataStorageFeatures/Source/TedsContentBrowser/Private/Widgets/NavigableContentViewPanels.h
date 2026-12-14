// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/CommonTypes.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectMacros.h"

#include "NavigableContentViewPanels.generated.h"

class SNavigableContentView;

/**
 * Registers the purposes of the panels of SNavigableContentView, and their default constructors. The view makes each panel
 * through its purpose, on a widget row with an FNavigableContentViewColumn. The column is private to this module, so only a
 * panel constructor of this module can read the view
 */
UCLASS()
class UNavigableContentViewPanelFactory : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	~UNavigableContentViewPanelFactory() override = default;

	/** Returns the purpose of the details panel, on the right of the table viewer, which shows the last selected item */
	static UE::Editor::DataStorage::IUiProvider::FPurposeID GetDetailsPanelPurpose();

	/** Returns the purpose of the Filters panel of the sources panel */
	static UE::Editor::DataStorage::IUiProvider::FPurposeID GetFiltersPanelPurpose();

	/** Returns the purpose of the navigation bar above the search panel: the breadcrumb and the editable path */
	static UE::Editor::DataStorage::IUiProvider::FPurposeID GetNavigationBarPanelPurpose();

	/** Returns the purpose of the navigation tree of the sources panel */
	static UE::Editor::DataStorage::IUiProvider::FPurposeID GetNavigationTreePanelPurpose();

	/** Returns the purpose of the search panel above the table viewer: the search box */
	static UE::Editor::DataStorage::IUiProvider::FPurposeID GetSearchPanelPurpose();

	virtual void RegisterWidgetPurposes(UE::Editor::DataStorage::IUiProvider& DataStorageUi) const override;

	virtual void RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
		UE::Editor::DataStorage::IUiProvider& DataStorageUi) const override;
};

/** Column added to the widget row of each panel of SNavigableContentView and of its table viewer, with the view */
USTRUCT(meta = (DisplayName = "Navigable Content View"))
struct FNavigableContentViewColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	TWeakPtr<SNavigableContentView> View;
};

/** The default details panel of SNavigableContentView, an SContentSourceDetailsPanel */
USTRUCT()
struct FNavigableContentViewDetailsPanelConstructor : public FSimpleWidgetConstructor
{
	GENERATED_BODY()

public:
	FNavigableContentViewDetailsPanelConstructor();

	virtual TSharedPtr<SWidget> CreateWidget(
		UE::Editor::DataStorage::ICoreProvider* DataStorage,
		UE::Editor::DataStorage::IUiProvider* DataStorageUi,
		UE::Editor::DataStorage::RowHandle TargetRow,
		UE::Editor::DataStorage::RowHandle WidgetRow,
		const UE::Editor::DataStorage::FMetaDataView& Arguments) override;
};

/** The default search panel of SNavigableContentView, an SContentSourceSearchPanel */
USTRUCT()
struct FNavigableContentViewSearchPanelConstructor : public FSimpleWidgetConstructor
{
	GENERATED_BODY()

public:
	FNavigableContentViewSearchPanelConstructor();

	virtual TSharedPtr<SWidget> CreateWidget(
		UE::Editor::DataStorage::ICoreProvider* DataStorage,
		UE::Editor::DataStorage::IUiProvider* DataStorageUi,
		UE::Editor::DataStorage::RowHandle TargetRow,
		UE::Editor::DataStorage::RowHandle WidgetRow,
		const UE::Editor::DataStorage::FMetaDataView& Arguments) override;
};

/** The default Filters panel of SNavigableContentView, an SContentSourceFiltersPanel */
USTRUCT()
struct FNavigableContentViewFiltersPanelConstructor : public FSimpleWidgetConstructor
{
	GENERATED_BODY()

public:
	FNavigableContentViewFiltersPanelConstructor();

	virtual TSharedPtr<SWidget> CreateWidget(
		UE::Editor::DataStorage::ICoreProvider* DataStorage,
		UE::Editor::DataStorage::IUiProvider* DataStorageUi,
		UE::Editor::DataStorage::RowHandle TargetRow,
		UE::Editor::DataStorage::RowHandle WidgetRow,
		const UE::Editor::DataStorage::FMetaDataView& Arguments) override;
};

/** The default navigation bar of SNavigableContentView, an SContentSourceNavigationBarPanel */
USTRUCT()
struct FNavigableContentViewNavigationBarPanelConstructor : public FSimpleWidgetConstructor
{
	GENERATED_BODY()

public:
	FNavigableContentViewNavigationBarPanelConstructor();

	virtual TSharedPtr<SWidget> CreateWidget(
		UE::Editor::DataStorage::ICoreProvider* DataStorage,
		UE::Editor::DataStorage::IUiProvider* DataStorageUi,
		UE::Editor::DataStorage::RowHandle TargetRow,
		UE::Editor::DataStorage::RowHandle WidgetRow,
		const UE::Editor::DataStorage::FMetaDataView& Arguments) override;
};

/** The default navigation tree of SNavigableContentView, an SContentSourceNavigationTree */
USTRUCT()
struct FNavigableContentViewNavigationTreePanelConstructor : public FSimpleWidgetConstructor
{
	GENERATED_BODY()

public:
	FNavigableContentViewNavigationTreePanelConstructor();

	virtual TSharedPtr<SWidget> CreateWidget(
		UE::Editor::DataStorage::ICoreProvider* DataStorage,
		UE::Editor::DataStorage::IUiProvider* DataStorageUi,
		UE::Editor::DataStorage::RowHandle TargetRow,
		UE::Editor::DataStorage::RowHandle WidgetRow,
		const UE::Editor::DataStorage::FMetaDataView& Arguments) override;
};
