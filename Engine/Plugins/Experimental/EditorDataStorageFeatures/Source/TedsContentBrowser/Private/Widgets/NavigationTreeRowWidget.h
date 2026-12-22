// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CollectionManagerTypes.h"
#include "DataStorage/CommonTypes.h"
#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "Internationalization/Text.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/ObjectMacros.h"

#include "NavigationTreeRowWidget.generated.h"

class ICollectionContainer;
class SWidget;

UCLASS()
class UNavigationTreeRowWidgetFactory : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	~UNavigationTreeRowWidgetFactory() override = default;

	/** Returns the widget purpose of the rows in the navigation tree of SNavigableContentView */
	static UE::Editor::DataStorage::IUiProvider::FPurposeID GetWidgetPurpose();

	/** The table of the heading rows of the navigation tree, with FSourcesTreeSectionColumn */
	static const FName SectionTableName;

	/** The table of the collection rows of the navigation tree, with FSourcesTreeCollectionColumn */
	static const FName CollectionTableName;

	virtual void RegisterTables(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;

	virtual void RegisterWidgetPurposes(UE::Editor::DataStorage::IUiProvider& DataStorageUi) const override;

	virtual void RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
		UE::Editor::DataStorage::IUiProvider& DataStorageUi) const override;
};

/** Column added to the widget row of the navigation tree of SNavigableContentView */
USTRUCT(meta = (DisplayName = "Navigation Tree Folder Open"))
struct FNavigationTreeFolderOpenColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	/** Returns true for a row which the tree shows expanded, and for a current folder of the view. In a shared pointer so TEDS can move the column */
	TSharedPtr<const TFunction<bool(UE::Editor::DataStorage::RowHandle)>> IsFolderOpen;

	/** Returns true for a navigable row, which a favorite shows as a folder */
	TSharedPtr<const TFunction<bool(UE::Editor::DataStorage::RowHandle)>> IsNavigable;
};

/** A heading row of the navigation tree, such as Favorites, above the rows of its section */
USTRUCT(meta = (DisplayName = "Sources Tree Section"))
struct FSourcesTreeSectionColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	/** Returns the heading, with the number of matches while the tree is searched. In a shared pointer so TEDS can move the column */
	TSharedPtr<const TFunction<FText()>> GetTitle;

	/** The icon before the heading */
	FName LeadingIconName;

	/** The icon after the heading, such as the lock of the read-only rows */
	FName IconName;

	/** The place of the row in the tree */
	int32 Order = 0;
};

/** A collection row of the navigation tree, or the heading row of a collection container while the tree shows several containers */
USTRUCT(meta = (DisplayName = "Sources Tree Collection"))
struct FSourcesTreeCollectionColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	TSharedPtr<ICollectionContainer> Container;

	/** The name of the collection, or none for the heading row of the container */
	FName Name;

	ECollectionShareType::Type ShareType = ECollectionShareType::CST_All;

	/** The row of the parent collection or of the heading of the container, or no row for a collection right below the Collections heading */
	UE::Editor::DataStorage::RowHandle ParentRow = UE::Editor::DataStorage::InvalidRowHandle;

	/** The place of the row in the order of the collection rows of its tree */
	int32 Order = 0;

	/** The warning of the revision control status of the collection, empty while the collection is up to date */
	FText StatusWarning;

	/** The color of the icon of the collection */
	FLinearColor Color = FLinearColor::White;
};

namespace TedsContentBrowser::Private
{
	/** The height of a heading row, taller than a folder row to separate the sections. The tree centers its arrow in it */
	inline constexpr float SourcesSectionHeadingHeight = 28.f;

	/** The icon, the title and the trailing icon of a heading, for its row and for its copy pinned above or below the tree */
	TSharedRef<SWidget> MakeSourcesSectionHeading(const FSourcesTreeSectionColumn& Section);

	/** Returns the collection of a row of the navigation tree. Unset for the heading of a container, another row or a removed row */
	TOptional<FCollectionRef> FindSourcesTreeCollection(const UE::Editor::DataStorage::ICoreProvider& DataStorage, UE::Editor::DataStorage::RowHandle Row);
}

/** The tooltip of a collection row of the navigation tree, in the look of the tooltips of the items of the Content Browser */
USTRUCT()
struct FSourcesTreeCollectionToolTipConstructor : public FSimpleWidgetConstructor
{
	GENERATED_BODY()

public:
	FSourcesTreeCollectionToolTipConstructor();

	virtual TSharedPtr<SWidget> CreateWidget(
		UE::Editor::DataStorage::ICoreProvider* DataStorage,
		UE::Editor::DataStorage::IUiProvider* DataStorageUi,
		UE::Editor::DataStorage::RowHandle TargetRow,
		UE::Editor::DataStorage::RowHandle WidgetRow,
		const UE::Editor::DataStorage::FMetaDataView& Arguments) override;
};

/**
 * A folder icon and the label of the row. The icon shows open while FNavigationTreeFolderOpenColumn::IsFolderOpen returns true. A
 * heading row shows its heading, a favorite row the icon and the label of its item, and a collection row its collection
 */
USTRUCT()
struct FNavigationTreeRowWidgetConstructor : public FSimpleWidgetConstructor
{
	GENERATED_BODY()

public:
	FNavigationTreeRowWidgetConstructor();

	virtual TSharedPtr<SWidget> CreateWidget(
		UE::Editor::DataStorage::ICoreProvider* DataStorage,
		UE::Editor::DataStorage::IUiProvider* DataStorageUi,
		UE::Editor::DataStorage::RowHandle TargetRow,
		UE::Editor::DataStorage::RowHandle WidgetRow,
		const UE::Editor::DataStorage::FMetaDataView& Arguments) override;
};
