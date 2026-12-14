// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NavigableContentViewPanels.h"

#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "SContentSourceDetailsPanel.h"
#include "SContentSourceFiltersPanel.h"
#include "SContentSourceNavigationBarPanel.h"
#include "SContentSourceNavigationTree.h"
#include "SContentSourceSearchPanel.h"
#include "SNavigableContentView.h"
#include "Widgets/SNullWidget.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NavigableContentViewPanels)

#define LOCTEXT_NAMESPACE "NavigableContentViewPanels"

namespace TedsContentBrowser::Private
{
	// Returns the view of the panel of WidgetRow, from its FNavigableContentViewColumn
	static TSharedPtr<SNavigableContentView> FindPanelView(const UE::Editor::DataStorage::ICoreProvider& DataStorage, UE::Editor::DataStorage::RowHandle WidgetRow)
	{
		const FNavigableContentViewColumn* ViewColumn = DataStorage.GetColumn<FNavigableContentViewColumn>(WidgetRow);
		return ViewColumn ? ViewColumn->View.Pin() : nullptr;
	}
}

UE::Editor::DataStorage::IUiProvider::FPurposeID UNavigableContentViewPanelFactory::GetDetailsPanelPurpose()
{
	using namespace UE::Editor::DataStorage;
	return IUiProvider::FPurposeInfo("ContentBrowser", "NavigableView", "Details").GeneratePurposeID();
}

UE::Editor::DataStorage::IUiProvider::FPurposeID UNavigableContentViewPanelFactory::GetFiltersPanelPurpose()
{
	using namespace UE::Editor::DataStorage;
	return IUiProvider::FPurposeInfo("ContentBrowser", "NavigableView", "Filters").GeneratePurposeID();
}

UE::Editor::DataStorage::IUiProvider::FPurposeID UNavigableContentViewPanelFactory::GetNavigationBarPanelPurpose()
{
	using namespace UE::Editor::DataStorage;
	return IUiProvider::FPurposeInfo("ContentBrowser", "NavigableView", "NavigationBar").GeneratePurposeID();
}

UE::Editor::DataStorage::IUiProvider::FPurposeID UNavigableContentViewPanelFactory::GetNavigationTreePanelPurpose()
{
	using namespace UE::Editor::DataStorage;
	return IUiProvider::FPurposeInfo("ContentBrowser", "NavigableView", "NavigationTree").GeneratePurposeID();
}

UE::Editor::DataStorage::IUiProvider::FPurposeID UNavigableContentViewPanelFactory::GetSearchPanelPurpose()
{
	using namespace UE::Editor::DataStorage;
	return IUiProvider::FPurposeInfo("ContentBrowser", "NavigableView", "Search").GeneratePurposeID();
}

void UNavigableContentViewPanelFactory::RegisterWidgetPurposes(UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::Editor::DataStorage;
	DataStorageUi.RegisterWidgetPurpose(IUiProvider::FPurposeInfo("ContentBrowser", "NavigableView", "Details",
		IUiProvider::EPurposeType::UniqueByName,
		LOCTEXT("DetailsPanel_PurposeDescription", "The details panel of the view of a content source, which shows the selected items")));
	DataStorageUi.RegisterWidgetPurpose(IUiProvider::FPurposeInfo("ContentBrowser", "NavigableView", "Filters",
		IUiProvider::EPurposeType::UniqueByName,
		LOCTEXT("FiltersPanel_PurposeDescription", "The Filters panel of the view of a content source")));
	DataStorageUi.RegisterWidgetPurpose(IUiProvider::FPurposeInfo("ContentBrowser", "NavigableView", "NavigationBar",
		IUiProvider::EPurposeType::UniqueByName,
		LOCTEXT("NavigationBarPanel_PurposeDescription", "The navigation bar of the view of a content source: the breadcrumb and the editable path")));
	DataStorageUi.RegisterWidgetPurpose(IUiProvider::FPurposeInfo("ContentBrowser", "NavigableView", "NavigationTree",
		IUiProvider::EPurposeType::UniqueByName,
		LOCTEXT("NavigationTreePanel_PurposeDescription", "The navigation tree of the view of a content source")));
	DataStorageUi.RegisterWidgetPurpose(IUiProvider::FPurposeInfo("ContentBrowser", "NavigableView", "Search",
		IUiProvider::EPurposeType::UniqueByName,
		LOCTEXT("SearchPanel_PurposeDescription", "The search box of the view of a content source")));
}

void UNavigableContentViewPanelFactory::RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	// No row conditions, because a panel shows the view, not a row
	DataStorageUi.RegisterWidgetFactory<FNavigableContentViewDetailsPanelConstructor>(DataStorageUi.FindPurpose(GetDetailsPanelPurpose()));
	DataStorageUi.RegisterWidgetFactory<FNavigableContentViewFiltersPanelConstructor>(DataStorageUi.FindPurpose(GetFiltersPanelPurpose()));
	DataStorageUi.RegisterWidgetFactory<FNavigableContentViewNavigationBarPanelConstructor>(DataStorageUi.FindPurpose(GetNavigationBarPanelPurpose()));
	DataStorageUi.RegisterWidgetFactory<FNavigableContentViewNavigationTreePanelConstructor>(DataStorageUi.FindPurpose(GetNavigationTreePanelPurpose()));
	DataStorageUi.RegisterWidgetFactory<FNavigableContentViewSearchPanelConstructor>(DataStorageUi.FindPurpose(GetSearchPanelPurpose()));
}

FNavigableContentViewDetailsPanelConstructor::FNavigableContentViewDetailsPanelConstructor()
	: FSimpleWidgetConstructor(StaticStruct())
{
}

TSharedPtr<SWidget> FNavigableContentViewDetailsPanelConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	const TSharedPtr<SNavigableContentView> View = TedsContentBrowser::Private::FindPanelView(*DataStorage, WidgetRow);
	if (!View)
	{
		return SNullWidget::NullWidget;
	}
	return SNew(TedsContentBrowser::Private::SContentSourceDetailsPanel, View.ToSharedRef());
}

FNavigableContentViewFiltersPanelConstructor::FNavigableContentViewFiltersPanelConstructor()
	: FSimpleWidgetConstructor(StaticStruct())
{
}

TSharedPtr<SWidget> FNavigableContentViewFiltersPanelConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	const TSharedPtr<SNavigableContentView> View = TedsContentBrowser::Private::FindPanelView(*DataStorage, WidgetRow);
	if (!View)
	{
		return SNullWidget::NullWidget;
	}
	return SNew(TedsContentBrowser::Private::SContentSourceFiltersPanel, View.ToSharedRef());
}

FNavigableContentViewNavigationBarPanelConstructor::FNavigableContentViewNavigationBarPanelConstructor()
	: FSimpleWidgetConstructor(StaticStruct())
{
}

TSharedPtr<SWidget> FNavigableContentViewNavigationBarPanelConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	const TSharedPtr<SNavigableContentView> View = TedsContentBrowser::Private::FindPanelView(*DataStorage, WidgetRow);
	if (!View)
	{
		return SNullWidget::NullWidget;
	}
	return SNew(TedsContentBrowser::Private::SContentSourceNavigationBarPanel, View.ToSharedRef());
}

FNavigableContentViewNavigationTreePanelConstructor::FNavigableContentViewNavigationTreePanelConstructor()
	: FSimpleWidgetConstructor(StaticStruct())
{
}

TSharedPtr<SWidget> FNavigableContentViewNavigationTreePanelConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	const TSharedPtr<SNavigableContentView> View = TedsContentBrowser::Private::FindPanelView(*DataStorage, WidgetRow);
	if (!View)
	{
		return SNullWidget::NullWidget;
	}
	return SNew(TedsContentBrowser::Private::SContentSourceNavigationTree, View.ToSharedRef());
}

FNavigableContentViewSearchPanelConstructor::FNavigableContentViewSearchPanelConstructor()
	: FSimpleWidgetConstructor(StaticStruct())
{
}

TSharedPtr<SWidget> FNavigableContentViewSearchPanelConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	const TSharedPtr<SNavigableContentView> View = TedsContentBrowser::Private::FindPanelView(*DataStorage, WidgetRow);
	if (!View)
	{
		return SNullWidget::NullWidget;
	}
	return SNew(TedsContentBrowser::Private::SContentSourceSearchPanel, View.ToSharedRef());
}

#undef LOCTEXT_NAMESPACE
