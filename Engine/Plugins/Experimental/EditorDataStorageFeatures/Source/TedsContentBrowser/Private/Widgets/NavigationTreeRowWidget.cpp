// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NavigationTreeRowWidget.h"

#include "ContentBrowserItemWidgetFactory.h"
#include "ContentBrowserItemWidgets.h"
#include "ContentSourceFavorites.h"
#include "TedsTableViewerUtils.h"
#include "ContentSources/Columns/ContentSourcesColumns.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Columns/TypedElementSlateWidgetColumns.h"
#include "Elements/Framework/TypedElementAttributeBinding.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Styling/AppStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NavigationTreeRowWidget)

#define LOCTEXT_NAMESPACE "NavigationTreeRowWidget"

UE::Editor::DataStorage::IUiProvider::FPurposeID UNavigationTreeRowWidgetFactory::GetWidgetPurpose()
{
	using namespace UE::Editor::DataStorage;
	return IUiProvider::FPurposeInfo("ContentBrowser", "NavigationTreeRow", NAME_None).GeneratePurposeID();
}

const FName UNavigationTreeRowWidgetFactory::SectionTableName(TEXT("Editor_SourcesTreeSectionTable"));

void UNavigationTreeRowWidgetFactory::RegisterTables(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	DataStorage.RegisterTable(UE::Editor::DataStorage::TTypedElementColumnTypeList<FSourcesTreeSectionColumn>(), SectionTableName);
}

void UNavigationTreeRowWidgetFactory::RegisterWidgetPurposes(UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::Editor::DataStorage;
	DataStorageUi.RegisterWidgetPurpose(
		IUiProvider::FPurposeInfo("ContentBrowser", "NavigationTreeRow", NAME_None,
			IUiProvider::EPurposeType::UniqueByName,
			LOCTEXT("NavigationTreeRow_PurposeDescription", "Widget that displays a row in the navigation tree of a Content Browser content source")));
}

void UNavigationTreeRowWidgetFactory::RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	// No row conditions, because the navigable rows of a content source can have any columns
	DataStorageUi.RegisterWidgetFactory<FNavigationTreeRowWidgetConstructor>(DataStorageUi.FindPurpose(GetWidgetPurpose()));
}

FNavigationTreeRowWidgetConstructor::FNavigationTreeRowWidgetConstructor()
	: FSimpleWidgetConstructor(StaticStruct())
{
}

TSharedPtr<SWidget> FNavigationTreeRowWidgetConstructor::CreateWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	using namespace UE::Editor::DataStorage;

	if (!DataStorage->IsRowAvailable(TargetRow))
	{
		return SNullWidget::NullWidget;
	}

	// The heading of a section, in the look of the headers of the details panel
	if (const FSourcesTreeSectionColumn* Section = DataStorage->GetColumn<FSourcesTreeSectionColumn>(TargetRow))
	{
		return SNew(SBox)
			.HeightOverride(TedsContentBrowser::Private::SourcesSectionHeadingHeight)
			.VAlign(VAlign_Center)
			[
				TedsContentBrowser::Private::MakeSourcesSectionHeading(*Section)
			];
	}

	const RowHandle TableViewerRow = TableViewerUtils::GetTableViewerUiRow(DataStorage, WidgetRow);
	const FContentSourceViewParamsColumn* ViewParamsColumn = DataStorage->GetColumn<FContentSourceViewParamsColumn>(TableViewerRow);
	const FNavigationTreeFolderOpenColumn* FolderOpenColumn = DataStorage->GetColumn<FNavigationTreeFolderOpenColumn>(TableViewerRow);

	// A favorite shows its item: a folder, or the icon of the item
	if (DataStorage->HasColumns<FContentSourceFavoriteColumn>(TargetRow))
	{
		const FTypedElementRowReferenceColumn* Reference = DataStorage->GetColumn<FTypedElementRowReferenceColumn>(TargetRow);
		const RowHandle ItemRow = Reference ? Reference->Row : InvalidRowHandle;
		if (!DataStorage->IsRowAvailable(ItemRow) || !DataStorageUi)
		{
			return SNullWidget::NullWidget;
		}
		const bool bIsNavigable = FolderOpenColumn && FolderOpenColumn->IsNavigable && (*FolderOpenColumn->IsNavigable)(ItemRow);
		const TSharedPtr<SWidget> Label = TedsContentBrowser::Private::ConstructItemLabelWidget(*DataStorage, *DataStorageUi, ItemRow, WidgetRow,
			TedsContentBrowser::Private::FItemLabelLook{ .Font = FAppStyle::GetFontStyle("NormalFont") });
		return SNew(SHorizontalBox)
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.f, 0.f, 2.f, 0.f)
			[
				SNew(SBox)
				.WidthOverride(16.f)
				.HeightOverride(16.f)
				[
					TedsContentBrowser::Private::ConstructItemIconWidget(*DataStorage, *DataStorageUi, ItemRow, bIsNavigable,
						ViewParamsColumn ? ViewParamsColumn->NavigableRowColor : FSlateColor::UseForeground())
				]
			]
			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				Label ? Label.ToSharedRef() : SNullWidget::NullWidget
			];
	}

	FAttributeBinder TargetRowBinder(TargetRow, DataStorage);
	const TSharedPtr<const TFunction<bool(RowHandle)>> IsFolderOpen = FolderOpenColumn ? FolderOpenColumn->IsFolderOpen : nullptr;
	const FSlateColor FolderColor = ViewParamsColumn ? ViewParamsColumn->NavigableRowColor : FSlateColor::UseForeground();
	// The root is the All folder of SPathView, with the name which the view gives the root
	TSharedPtr<SWidget> Label;
	if (ViewParamsColumn && TargetRow == ViewParamsColumn->RootRow)
	{
		Label = SNew(STextBlock).Text(ViewParamsColumn->RootDisplayName);
	}
	else if (DataStorageUi)
	{
		Label = TedsContentBrowser::Private::ConstructItemLabelWidget(
			*DataStorage,
			*DataStorageUi,
			TargetRow,
			WidgetRow,
			TedsContentBrowser::Private::FItemLabelLook{
				.Font = FAppStyle::GetFontStyle("NormalFont"),
				.OnGetColor = FOnGetWidgetColorAndOpacity::CreateLambda([DataStorage, TargetRow]()
				{
					return DataStorage->HasColumns<FReadOnlyNavigableRowTag>(TargetRow)
						? FSlateColor::UseSubduedForeground()
						: FSlateColor::UseForeground();
				}) });
	}

	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		// The padding of the folder icon of SAssetTreeItem
		.Padding(0.f, 0.f, 2.f, 0.f)
		[
			SNew(SImage)
			.Image_Lambda([IsFolderOpen, TargetRow]()
			{
				return FAppStyle::GetBrush((IsFolderOpen && (*IsFolderOpen)(TargetRow)) ? "Icons.FolderOpen" : "Icons.FolderClosed");
			})
			.ColorAndOpacity(TargetRowBinder.BindData(&FSlateColorColumn::Color, FolderColor))
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			Label ? Label.ToSharedRef() : SNullWidget::NullWidget
		];
}

TSharedRef<SWidget> TedsContentBrowser::Private::MakeSourcesSectionHeading(const FSourcesTreeSectionColumn& Section)
{
	const TSharedPtr<const TFunction<FText()>> GetTitle = Section.GetTitle;
	auto MakeIcon = [](FName IconName, float Size)
	{
		return SNew(SImage)
			.Visibility(IconName.IsNone() ? EVisibility::Collapsed : EVisibility::Visible)
			.Image(IconName.IsNone() ? nullptr : FAppStyle::GetBrush(IconName))
			.DesiredSizeOverride(FVector2D(Size, Size))
			.ColorAndOpacity(FSlateColor::UseSubduedForeground());
	};
	return SNew(SHorizontalBox)
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(0.f, 0.f, Section.LeadingIconName.IsNone() ? 0.f : 6.f, 0.f)
		[
			MakeIcon(Section.LeadingIconName, 16.f)
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text_Lambda([GetTitle]()
			{
				return GetTitle ? (*GetTitle)().ToUpper() : FText::GetEmpty();
			})
			.Font(FAppStyle::GetFontStyle("SmallFontBold"))
			.ColorAndOpacity(FSlateColor::UseSubduedForeground())
		]
		+ SHorizontalBox::Slot()
		.AutoWidth()
		.VAlign(VAlign_Center)
		.Padding(4.f, 0.f, 0.f, 0.f)
		[
			MakeIcon(Section.IconName, 12.f)
		];
}

#undef LOCTEXT_NAMESPACE
