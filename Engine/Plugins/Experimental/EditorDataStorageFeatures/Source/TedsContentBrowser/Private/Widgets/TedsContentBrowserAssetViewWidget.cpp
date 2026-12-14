// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TedsContentBrowserAssetViewWidget.h"

#include "SNavigableContentView.h"
#include "ContentSourceSync.h"
#include "ContentSources/IContentSource.h"
#include "ContentSources/Columns/ContentSourcesColumns.h"
#include "Widgets/SNullWidget.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(TedsContentBrowserAssetViewWidget)

#define LOCTEXT_NAMESPACE "ContentBrowserAssetViewWidget"

namespace TedsContentBrowser::Private
{
	static const UE::Editor::DataStorage::IUiProvider::FPurposeID
		Purpose(UE::Editor::DataStorage::IUiProvider::FPurposeInfo("ContentBrowser", "AssetView", NAME_None).GeneratePurposeID());
}

void UContentBrowserAssetViewWidgetFactory::RegisterWidgetPurposes(UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	DataStorageUi.RegisterWidgetPurpose(
		UE::Editor::DataStorage::IUiProvider::FPurposeInfo("ContentBrowser", "AssetView", NAME_None,
			UE::Editor::DataStorage::IUiProvider::EPurposeType::UniqueByName,
			LOCTEXT("ContentBrowserAssetView_PurposeDescription", "Widget that displays a table viewer in the content browser")));
}

void UContentBrowserAssetViewWidgetFactory::RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::Editor::DataStorage::Queries;
	DataStorageUi.RegisterWidgetFactory<FContentBrowserAssetViewWidgetConstructor>(DataStorageUi.FindPurpose(TedsContentBrowser::Private::Purpose));
}

FContentBrowserAssetViewWidgetConstructor::FContentBrowserAssetViewWidgetConstructor()
	: FSimpleWidgetConstructor(StaticStruct())
{
}

FContentBrowserAssetViewWidgetConstructor::FContentBrowserAssetViewWidgetConstructor(const UScriptStruct* TypeInfo)
	: FSimpleWidgetConstructor(TypeInfo)
{
}

TSharedPtr<SWidget> FContentBrowserAssetViewWidgetConstructor::CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi, UE::Editor::DataStorage::RowHandle TargetRow, UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	using namespace UE::Editor::DataStorage::Queries;

	if (FContentSourceColumn* ContentSourceColumn = DataStorage->GetColumn<FContentSourceColumn>(WidgetRow))
	{
		if (TSharedPtr<UE::Editor::ContentBrowser::IContentSource> ContentSourcePtr = ContentSourceColumn->ContentSource.Pin())
		{
			// Read before the call into the content source, which can add or remove columns and move the column
			const FName ContentBrowserName = ContentSourceColumn->ContentBrowserName;
			UE::Editor::ContentBrowser::FTableViewerInitParams InitParams;
			ContentSourcePtr->GetAssetViewInitParams(InitParams);
			// Reads the deprecated members, which a content source written before ColumnParams and InitialViewMode sets
			PRAGMA_DISABLE_DEPRECATION_WARNINGS
			if (InitParams.ColumnParams.IsEmpty())
			{
				for (const TWeakObjectPtr<const UScriptStruct>& Column : InitParams.Columns)
				{
					InitParams.ColumnParams.Add({ .Type = Column });
				}
			}
			// TableViewMode is the setting of a content source written before InitialViewMode. List is the Column view, the default of
			// InitialViewMode. Tile takes CellWidgetPurpose for its tiles, but does not match the tile constructor to Columns
			if (InitParams.TableViewMode == ETableViewMode::Tile)
			{
				InitParams.InitialViewMode = EAssetViewType::Tile;
				InitParams.TileWidgetPurpose = InitParams.CellWidgetPurpose;
			}
			PRAGMA_ENABLE_DEPRECATION_WARNINGS

			// Each Content Browser keeps its own settings for each content source, as SContentBrowser saves its settings by
			// its instance name
			const FName SettingsName = ContentBrowserName.IsNone()
				? ContentSourcePtr->GetName()
				: FName(ContentBrowserName.ToString() + TEXT(".") + ContentSourcePtr->GetName().ToString());

			const TSharedRef<SNavigableContentView> View = SNew(SNavigableContentView)
				.InitialViewType(InitParams.InitialViewMode)
				.Columns(InitParams.ColumnParams)
				.NameColumn(InitParams.NameColumn)
				.ShowViewSettings(InitParams.bShowViewSettings)
				.SettingsName(SettingsName)
				.ContentBrowserName(ContentBrowserName)
				.CellWidgetPurpose(InitParams.CellWidgetPurpose)
				.TileWidgetPurpose(InitParams.TileWidgetPurpose)
				.Storage(DataStorage)
				.QueryDescription(InitParams.QueryDescription)
				.ExcludedItems(InitParams.ExcludedItems)
				.Hierarchy(InitParams.Hierarchy)
				.ContentSource(ContentSourcePtr);
			// IContentBrowserSingleton::SyncBrowserToContentSourceRows asks the view to show rows through its widget row
			TedsContentBrowser::Private::WatchSyncRequests(WidgetRow, View);
			return View;
		}

	}

	return SNullWidget::NullWidget;
}

#undef LOCTEXT_NAMESPACE
