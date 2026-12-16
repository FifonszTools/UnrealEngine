// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Widgets/OutlinerTextWidget.h"

#include "ActorEditorUtils.h"
#include "ISceneOutliner.h"
#include "ITedsTableViewer.h"
#include "SSceneOutliner.h"
#include "TedsOutlinerHelpers.h"
#include "TedsTableViewerUtils.h"
#include "TedsTableViewerWidgetColumns.h"
#include "Columns/SceneOutlinerColumns.h"
#include "Columns/SlateDelegateColumns.h"
#include "Columns/TedsOutlinerColumns.h"
#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Columns/TypedElementSlateWidgetColumns.h"
#include "Elements/Framework/TypedElementAttributeBinding.h"
#include "Settings/EditorStyleSettings.h"
#include "Widgets/Text/SInlineEditableTextBlock.h"
#include "Widgets/Text/STextBlock.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(OutlinerTextWidget)

#define LOCTEXT_NAMESPACE "OutlinerTextWidget"

namespace UE::Editor::Outliner::TextWidget::Private
{
	// Actions to take after the label is renamed
	void OnPostRename(DataStorage::ICoreProvider* DataStorage, DataStorage::RowHandle WidgetRow, DataStorage::RowHandle Row)
	{
		using namespace UE::Editor::DataStorage;
		
		const RowHandle ViewerRow = TableViewerUtils::GetTableViewerUiRow(DataStorage, WidgetRow);
		if (ViewerRow != InvalidRowHandle)
		{
			if (const FTableViewerReferenceColumn* ReferenceColumn = DataStorage->GetColumn<FTableViewerReferenceColumn>(ViewerRow))
			{
				if (TSharedPtr<ITableViewer> TableViewer = ReferenceColumn->TableViewerWeak.Pin())
				{
					TableViewer->ScrollIntoViewAfterRefresh(Row);
				}
			}
			// The Outliner applies pending item actions when it processes the rename
			else if (const FTedsOutlinerPendingItemActionsColumn* PendingActionsColumn = DataStorage->GetColumn<FTedsOutlinerPendingItemActionsColumn>(ViewerRow))
			{
				if (PendingActionsColumn->OnRegisterPendingItemActions)
				{
					PendingActionsColumn->OnRegisterPendingItemActions->Broadcast(Row, SceneOutliner::ENewItemAction::ScrollIntoView);
				}
			}
		}
	}

	// We are using an inheritance based model with a custom SWidget class just so we can manage lifetimes of delegates easier using BindSP
	class SOutlinerEditableTextWidget : public SInlineEditableTextBlock
	{
	public:
		SLATE_BEGIN_ARGS(SOutlinerEditableTextWidget)
			: _DataStorage(nullptr)
			, _DataRow(DataStorage::InvalidRowHandle)
			, _WidgetRow(DataStorage::InvalidRowHandle)
		{}

		SLATE_ARGUMENT(DataStorage::ICoreProvider*, DataStorage)
		SLATE_ARGUMENT(DataStorage::RowHandle, DataRow)
		SLATE_ARGUMENT(DataStorage::RowHandle, WidgetRow)
	SLATE_END_ARGS()
		
		void Construct(const FArguments& InArgs)
		{
			DataStorage = InArgs._DataStorage;
			DataRow = InArgs._DataRow;
			WidgetRow = InArgs._WidgetRow;
			
			using namespace UE::Editor::DataStorage;

			FAttributeBinder DataRowBinder(DataRow, DataStorage);
			FAttributeBinder WidgetRowBinder(WidgetRow, DataStorage);

			

			const bool bShouldUseMiddleEllipsis = GetDefault<UEditorStyleSettings>()->bEnableMiddleEllipsis;

			SInlineEditableTextBlock::Construct(
				SInlineEditableTextBlock::FArguments()
				.OnTextCommitted_Static(&FOutlinerTextWidgetConstructor::OnCommitText, DataStorage, DataRow, WidgetRow)
				.OnVerifyTextChanged_Static(&FOutlinerTextWidgetConstructor::OnVerifyText)
				.Text(DataRowBinder.BindText(&FTypedElementLabelColumn::Label))
				.ToolTipText(DataRowBinder.BindText(&FTypedElementLabelColumn::Label))
				.OverflowPolicy(bShouldUseMiddleEllipsis ? ETextOverflowPolicy::MiddleEllipsis : TOptional<ETextOverflowPolicy>())
				.IsSelected(WidgetRowBinder.BindEvent(&FExternalWidgetSelectionColumn::IsSelected))
				.HighlightText(UE::Editor::Outliner::Helpers::GetHighlightTextAttribute(DataStorage, WidgetRow))
				.ColorAndOpacity(Helpers::GetLabelWidgetForegroundColor(DataStorage, DataRow, WidgetRow))
				.DoubleSelectDelay(0.0f)
			);

			Helpers::BindLabelEnterEditMode(DataStorage, DataRow, WidgetRow, SharedThis(this));
		}

		virtual ~SOutlinerEditableTextWidget() override = default;

	protected:

		DataStorage::ICoreProvider* DataStorage;
		DataStorage::RowHandle WidgetRow;
		DataStorage::RowHandle DataRow;
	};
}

template<>
struct TWidgetTypeTraits<UE::Editor::Outliner::TextWidget::Private::SOutlinerEditableTextWidget>
{
	static constexpr bool SupportsInvalidation() { return true; }
};

void UOutlinerTextWidgetFactory::RegisterWidgetConstructors(UE::Editor::DataStorage::ICoreProvider& DataStorage,
	UE::Editor::DataStorage::IUiProvider& DataStorageUi) const
{
	using namespace UE::Editor::DataStorage::Queries;

	DataStorageUi.RegisterWidgetFactory<FOutlinerTextWidgetConstructor>(DataStorageUi.FindPurpose(
		IUiProvider::FPurposeInfo("SceneOutliner", "RowLabel", "Text").GeneratePurposeID()),
		TColumn<FTypedElementLabelColumn>());
}

FOutlinerTextWidgetConstructor::FOutlinerTextWidgetConstructor()
	: Super(FOutlinerTextWidgetConstructor::StaticStruct())
{
}

FOutlinerTextWidgetConstructor::FOutlinerTextWidgetConstructor(const UScriptStruct* InTypeInfo)
	: Super(InTypeInfo)
{
}

TSharedPtr<SWidget> FOutlinerTextWidgetConstructor::CreateWidget(UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow, const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	using namespace UE::Editor::DataStorage;
	if (!DataStorage->IsRowAvailable(TargetRow))
	{
		return SNew(STextBlock)
			.Text(LOCTEXT("MissingRowReferenceColumn", "Unable to retrieve row reference."));
	}

	TSharedPtr<SWidget> Result = SNullWidget::NullWidget;

	bool bEditable = false;

	FMetaDataEntryView MetaDataEntryView = Arguments.FindForColumn<FTypedElementLabelColumn>(IsEditableName);

	if (MetaDataEntryView.IsSet())
	{
		if (const bool* EditableMetaDataPtr = MetaDataEntryView.TryGetExact<bool>())
		{
			bEditable = *EditableMetaDataPtr;
		}
	}

	if (bEditable)
	{
		Result = CreateEditableWidget(DataStorage, DataStorageUi, TargetRow, WidgetRow, Arguments);
	}
	else
	{
		Result = CreateNonEditableWidget(DataStorage, DataStorageUi, TargetRow, WidgetRow, Arguments);
	}

	return Result;
}

void FOutlinerTextWidgetConstructor::OnCommitText(
	const FText& NewText,
	ETextCommit::Type,
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow)
{
	FString NewLabelText = NewText.ToString();
	bool bLabelChanged = false;

	// This callback happens on the game thread so it's safe to directly call into the data storage.
	if (FTypedElementLabelHashColumn* LabelHashColumn = DataStorage->GetColumn<FTypedElementLabelHashColumn>(TargetRow))
	{
		LabelHashColumn->LabelHash = CityHash64(reinterpret_cast<const char*>(*NewLabelText), NewLabelText.Len() * sizeof(**NewLabelText));
	}
	if (FTypedElementLabelColumn* LabelColumn = DataStorage->GetColumn<FTypedElementLabelColumn>(TargetRow))
	{
		bLabelChanged = !LabelColumn->Label.Equals(NewLabelText, ESearchCase::CaseSensitive);
		LabelColumn->Label = MoveTemp(NewLabelText);
	}
	DataStorage->AddColumn<FTypedElementSyncBackToWorldTag>(TargetRow);
	
	if (bLabelChanged)
	{
		UE::Editor::Outliner::TextWidget::Private::OnPostRename(DataStorage, WidgetRow, TargetRow);
	}
}

bool FOutlinerTextWidgetConstructor::OnVerifyText(const FText& Label, FText& ErrorMessage)
{
	// Note: The use of actor specific functionality should be minimized, but this function acts generic enough that the 
	// use of actor is just in names.
	return FActorEditorUtils::ValidateActorName(Label, ErrorMessage);
}

TSharedPtr<SWidget> FOutlinerTextWidgetConstructor::CreateEditableWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	return CreateEditableTextBlock(DataStorage, TargetRow, WidgetRow);
}

TSharedPtr<SWidget> FOutlinerTextWidgetConstructor::CreateNonEditableWidget(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::IUiProvider* DataStorageUi,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow,
	const UE::Editor::DataStorage::FMetaDataView& Arguments)
{
	return CreateNonEditableTextBlock(DataStorage, TargetRow, WidgetRow);
}

TSharedPtr<SInlineEditableTextBlock> FOutlinerTextWidgetConstructor::CreateEditableTextBlock(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow) const
{

	return SNew(UE::Editor::Outliner::TextWidget::Private::SOutlinerEditableTextWidget)
		.DataStorage(DataStorage)
		.DataRow(TargetRow)
		.WidgetRow(WidgetRow);
}

TSharedPtr<STextBlock> FOutlinerTextWidgetConstructor::CreateNonEditableTextBlock(
	UE::Editor::DataStorage::ICoreProvider* DataStorage,
	UE::Editor::DataStorage::RowHandle TargetRow,
	UE::Editor::DataStorage::RowHandle WidgetRow) const
{
	using namespace UE::Editor::DataStorage;
	FAttributeBinder TargetRowBinder(TargetRow, DataStorage);

	const RowHandle OutlinerWidgetRowHandle = TableViewerUtils::GetTableViewerUiRow(DataStorage, WidgetRow);
	FAttributeBinder OutlinerWidgetRowBinder(OutlinerWidgetRowHandle, DataStorage);

	TSharedPtr<STextBlock> TextBlock = SNew(STextBlock)
		.Text(TargetRowBinder.BindText(&FTypedElementLabelColumn::Label))
		.ToolTipText(TargetRowBinder.BindText(&FTypedElementLabelColumn::Label))
		.HighlightText(OutlinerWidgetRowBinder.BindData(&FHighlightTextColumn::HighlightText))
		.ColorAndOpacity(UE::Editor::Outliner::Helpers::GetLabelWidgetForegroundColor(DataStorage, TargetRow, WidgetRow));

	return TextBlock;
}

#undef LOCTEXT_NAMESPACE
