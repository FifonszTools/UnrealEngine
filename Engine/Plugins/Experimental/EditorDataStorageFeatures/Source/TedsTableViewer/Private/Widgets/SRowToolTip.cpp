// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/SRowToolTip.h"

#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Framework/TypedElementMetaData.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "Framework/Application/SlateApplication.h"
#include "Layout/Margin.h"
#include "Styling/AppStyle.h"
#include "TedsTableViewerUtils.h"
#include "TedsTableViewerWidgetColumns.h"
#include "Widgets/SNullWidget.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(SRowToolTip)

#define LOCTEXT_NAMESPACE "SRowToolTip"

namespace UE::Editor::DataStorage
{
	void SRowToolTip::Construct(const FArguments& InArgs)
	{
		DataRowHandle = InArgs._DataRowHandle;
		ParentWidgetRowHandle = InArgs._ParentWidgetRowHandle;

		if (AreEditorDataStorageFeaturesEnabled())
		{
			DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
			DataStorageUi = GetMutableDataStorageFeature<IUiProvider>(UiFeatureName);
		}

		SToolTip::Construct(
			SToolTip::FArguments()
			.TextMargin(FMargin(0.f))
			.BorderImage(FAppStyle::GetBrush("AssetThumbnail.Tooltip.Border"))
			.Content()
			[
				SNullWidget::NullWidget
			]);
	}

	SRowToolTip::~SRowToolTip()
	{
		ReleaseWidgetRows();
	}

	bool SRowToolTip::IsEmpty() const
	{
		if (!DataStorage || !DataStorageUi || !DataStorage->IsRowAssigned(DataRowHandle))
		{
			return true;
		}

		const RowHandle PurposeRow = DataStorageUi->FindPurpose(RowToolTipPurposeID);
		if (!DataStorage->IsRowAvailable(PurposeRow))
		{
			return true;
		}

		// Slate skips an empty tooltip before OnOpening, so a row no factory matches shows none. The factories match the columns
		// of the row, so the result holds until they change
		uint32 ColumnsHash = 0;
		DataStorage->ListColumns(DataRowHandle, [&ColumnsHash](const UScriptStruct& ColumnType)
		{
			ColumnsHash ^= ::GetTypeHash(&ColumnType);
		});
		if (!bHasMatchingWidget.IsSet() || MatchedColumnsHash != ColumnsHash)
		{
			MatchedColumnsHash = ColumnsHash;
			static const FMetaData EmptyToolTipMetaData;
			bool bMatches = false;
			DataStorageUi->CreateWidgetConstructors(PurposeRow, IUiProvider::EMatchApproach::LongestMatch, DataRowHandle,
				FGenericMetaDataView(EmptyToolTipMetaData),
				[&bMatches](IUiProvider::FWidgetConstructorPtr, TConstArrayView<TWeakObjectPtr<const UScriptStruct>>)
				{
					bMatches = true;
					return false;
				});
			bHasMatchingWidget = bMatches;
		}
		return !*bHasMatchingWidget;
	}

	void SRowToolTip::OnOpening()
	{
		BuildContent();
	}

	void SRowToolTip::OnClosed()
	{
		ResetContentWidget();
		ReleaseWidgetRows();
	}

	bool SRowToolTip::IsInteractive() const
	{
		// Mirrors SAssetThumbnailToolTip: a collapsed tooltip stays in place while Ctrl+Alt reveals its extended content.
		if (!AreToolTipsExpanded())
		{
			const FModifierKeysState ModifierKeys = FSlateApplication::Get().GetModifierKeys();
			return ModifierKeys.IsAltDown() && ModifierKeys.IsControlDown();
		}
		return SToolTip::IsInteractive();
	}

	bool SRowToolTip::AreToolTipsExpanded() const
	{
		return !(DataStorage && DataStorage->HasColumns<FCollapsedRowToolTipsTag>(TableViewerRowHandle));
	}

	void SRowToolTip::ReleaseWidgetRows()
	{
		if (CreatedWidgetRows.IsEmpty())
		{
			return;
		}

		if (DataStorage && AreEditorDataStorageFeaturesEnabled())
		{
			for (const RowHandle Row : CreatedWidgetRows)
			{
				if (DataStorage->IsRowAvailable(Row))
				{
					DataStorage->RemoveRow(Row);
				}
			}
		}
		CreatedWidgetRows.Reset();
	}

	void SRowToolTip::BuildContent()
	{
		ReleaseWidgetRows();

		if (!DataStorage || !DataStorageUi || !DataStorage->IsRowAssigned(DataRowHandle))
		{
			return;
		}

		const RowHandle PurposeRow = DataStorageUi->FindPurpose(RowToolTipPurposeID);
		if (!DataStorage->IsRowAvailable(PurposeRow))
		{
			return;
		}

		static const FMetaData EmptyToolTipMetaData;
		FGenericMetaDataView GenericMeta(EmptyToolTipMetaData);

		TableViewerRowHandle = InvalidRowHandle;

		RowHandle CapturedWidgetRow = InvalidRowHandle;
		auto ConfigureRow = [this, &CapturedWidgetRow](
			const FTypedElementWidgetConstructor& Constructor,
			RowHandle UiRow,
			TConstArrayView<TWeakObjectPtr<const UScriptStruct>> MatchedColumns)
		{
			CapturedWidgetRow = UiRow;
			if (MatchedColumns.Num() > 0 && Constructor.GetAdditionalColumnsList().Contains(FTypedElementScriptStructTypeInfoColumn::StaticStruct()))
			{
				DataStorage->AddColumn(UiRow, FTypedElementScriptStructTypeInfoColumn
					{
						.TypeInfo = MatchedColumns[0]
					});
			}

			if (DataStorage->IsRowAvailable(ParentWidgetRowHandle))
			{
				const FHierarchyHandle WidgetHierarchy = DataStorage->FindHierarchyByName(TableViewerUtils::GetWidgetHierarchyName());
				DataStorage->SetParentRow(WidgetHierarchy, UiRow, ParentWidgetRowHandle);

				TableViewerRowHandle = TableViewerUtils::GetTableViewerUiRow(DataStorage, UiRow);
			}
		};

		TSharedPtr<SWidget> Widget = DataStorageUi->ConstructWidget(PurposeRow, IUiProvider::EMatchApproach::LongestMatch,
			DataRowHandle, GenericMeta, ConfigureRow);
		if (!Widget.IsValid())
		{
			return;
		}

		if (DataStorage->IsRowAvailable(CapturedWidgetRow))
		{
			CreatedWidgetRows.Add(CapturedWidgetRow);
		}

		SetContentWidget(Widget.ToSharedRef());
	}
} // namespace UE::Editor::DataStorage

void URowToolTipWidgetFactory::RegisterWidgetPurposes(UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::Editor::DataStorage;

	DataStorageUi.RegisterWidgetPurpose(
		IUiProvider::FPurposeInfo(
			SRowToolTip::PurposeNamespace, SRowToolTip::PurposeName, NAME_None,
			IUiProvider::EPurposeType::UniqueByNameAndColumn,
			LOCTEXT("RowToolTipPurpose_Description",
				"Widget shown inside a row-level tooltip for one or more columns.")));
}

#undef LOCTEXT_NAMESPACE // SRowToolTip
