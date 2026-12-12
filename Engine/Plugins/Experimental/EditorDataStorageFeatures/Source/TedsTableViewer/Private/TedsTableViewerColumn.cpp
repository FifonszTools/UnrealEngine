// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TedsTableViewerColumn.h"

#include "Algo/AnyOf.h"
#include "EditorAnalytics.h"
#include "Columns/SlateHeaderColumns.h"
#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Columns/TypedElementSlateWidgetColumns.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "Elements/Framework/TypedElementColumnUtils.h"
#include "Elements/Framework/TypedElementDataStorageWidget.h"
#include "Elements/Framework/TypedElementRegistry.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateTypes.h"
#include "Styling/StyleColors.h"
#include "TedsTableViewerUtils.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SToolTip.h"
#include "Widgets/Text/STextBlock.h"

namespace UE::Editor::DataStorage
{
	FForceReadOnlyMetaDataView::FForceReadOnlyMetaDataView(bool bInIsReadOnly)
		: bIsReadOnly(bInIsReadOnly)
	{
	}

	FMetaDataEntryView FForceReadOnlyMetaDataView::FindGeneric(FName AttributeName) const
	{
		if (bIsReadOnly)
		{
			if (AttributeName == IsEditableName)
			{
				return FMetaDataEntryView(false);
			}
			if (AttributeName == IsConstName)
			{
				return FMetaDataEntryView(true);
			}
		}
		return FMetaDataEntryView();
	}

	FMetaDataEntryView FForceReadOnlyMetaDataView::FindForColumn(TWeakObjectPtr<const UScriptStruct> Column, FName AttributeName) const
	{
		return FindGeneric(AttributeName);
	}

	FTedsTableViewerColumn::FTedsTableViewerColumn(const FName& InColumnName, const IUiProvider::FWidgetConstructorPtr& InCellWidgetConstructor,
		const TArray<TWeakObjectPtr<const UScriptStruct>>& InMatchedColumns, const IUiProvider::FWidgetConstructorPtr& InHeaderWidgetConstructor,
		const FMetaData& InWidgetMetaData, const TArray<TSharedPtr<FColumnMetaData>>& InColumnMetaData, const bool bInIsReadOnly)
		: ColumnName(InColumnName)
		, CellWidgetConstructor(InCellWidgetConstructor)
		, HeaderWidgetConstructor(InHeaderWidgetConstructor)
		, MatchedColumns(InMatchedColumns)
		, WidgetMetaData(InWidgetMetaData)
		, ColumnMetaData(InColumnMetaData)
		, bIsReadOnly(bInIsReadOnly)
	{
		Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		StorageUi = GetMutableDataStorageFeature<IUiProvider>(UiFeatureName);
		StorageCompatibility = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);

		// Store the matched columns as a query condition that requires all of them (i.e AND's them)
		for (const TWeakObjectPtr<const UScriptStruct>& Column : MatchedColumns)
		{
			MatchedColumnConditions = MatchedColumnConditions && Queries::TColumn(Column);
		}
		MatchedColumnConditions.Compile(Queries::FEditorStorageQueryConditionCompileContext(Storage));

		// Check if sorting has been explicitly disabled for this column via per-column metadata
		const bool* bColumnDisableSorting = nullptr;
		for (const TWeakObjectPtr<const UScriptStruct>& Column : InMatchedColumns)
		{
			const FMetaDataEntryView DisableSortingEntry = GetMetaData().FindForColumn(Column, "bColumnDisableSorting");
			bColumnDisableSorting = DisableSortingEntry.TryGetExact<bool>();
			if (bColumnDisableSorting)
			{
				break;
			}
		}

		// Retrieve sort and search functors to allow the content of the column to be used for sorting and filtering
		if (HeaderWidgetConstructor)
		{
			if (!bColumnDisableSorting || !*bColumnDisableSorting)
			{
				ColumnSorters = HeaderWidgetConstructor->ConstructColumnSorters(Storage, StorageUi, GetMetaData());
			}
			ColumnSearchers = HeaderWidgetConstructor->ConstructColumnSearchers(Storage, StorageUi, GetMetaData());
		}
		// Prefer to use the sort/search function in the header, but if it doesn't exist, use the one from the cell.
		if (CellWidgetConstructor && ColumnSorters.IsEmpty())
		{
			if (ColumnSorters.IsEmpty() && (!bColumnDisableSorting || !*bColumnDisableSorting))
			{
				ColumnSorters = CellWidgetConstructor->ConstructColumnSorters(Storage, StorageUi, GetMetaData());
			}
			if (ColumnSearchers.IsEmpty())
			{
				ColumnSearchers = CellWidgetConstructor->ConstructColumnSearchers(Storage, StorageUi, GetMetaData());
			}
		}

		RegisterQueries();
	}

	FTedsTableViewerColumn::~FTedsTableViewerColumn()
	{
		UnRegisterQueries();
	}

	TSharedPtr<SWidget> FTedsTableViewerColumn::ConstructRowWidget(RowHandle InRowHandle, TFunction<void(ICoreProvider&, const RowHandle&)> WidgetRowSetupDelegate/* = nullptr*/) const
	{
		TSharedPtr<SWidget> RowWidget;

		if (CellWidgetConstructor && Storage->IsRowAssigned(InRowHandle))
		{
			const RowHandle UiRowHandle = Storage->AddRow(Storage->FindTable(TableViewerUtils::GetWidgetTableName()));

			const TConstArrayView<TWeakObjectPtr<const UScriptStruct>> ColumnTypes = GetMatchedColumns();
			if (ColumnTypes.Num() == 1)
			{
				Storage->AddColumn<FTypedElementScriptStructTypeInfoColumn>(UiRowHandle, FTypedElementScriptStructTypeInfoColumn{ .TypeInfo = *ColumnTypes.begin() });
			}

			if (FTypedElementRowReferenceColumn* RowReference = Storage->GetColumn<FTypedElementRowReferenceColumn>(UiRowHandle))
			{
				RowReference->Row = InRowHandle;
			}

			if (FTedsWidgetDataColumn* TedsWidgetDataColumn = Storage->GetColumn<FTedsWidgetDataColumn>(UiRowHandle))
			{
				TedsWidgetDataColumn->WidgetConstructor = CellWidgetConstructor;
			}

			if (WidgetRowSetupDelegate)
			{
				WidgetRowSetupDelegate(*Storage, UiRowHandle);
			}

			RowWidget = StorageUi->ConstructWidget(UiRowHandle, *CellWidgetConstructor, GetMetaData());
		}

		return RowWidget;
	}

	SHeaderRow::FColumn::FArguments FTedsTableViewerColumn::ConstructHeaderRowColumn()
	{
		const TConstArrayView<TWeakObjectPtr<const UScriptStruct>> ColumnTypes = GetMatchedColumns();

		// Compute the display name up front so it can be used for both the header widget and the tooltip
		FText DefaultHeaderText = CellWidgetConstructor ? CellWidgetConstructor->CreateWidgetDisplayNameText(Storage) : FText::GetEmpty();
		if (DefaultHeaderText.IsEmpty())
		{
			DefaultHeaderText = FText::FromString(ColumnName.ToString());
		}

		TSharedPtr<SWidget> Widget;
		RowHandle UiRowHandle = InvalidRowHandle;
		if (HeaderWidgetConstructor)
		{
			UiRowHandle = Storage->AddRow(Storage->FindTable(FName(TEXT("Editor_WidgetTable"))));

			// TEDS UI TODO: We can't do this from the Widget Constructor because it is a UStruct and does not have access to AsShared(), so we would
			// be forced to store a raw pointer instead of a weak pointer which is unsafe. Once the widget construction pipleline is improved this can
			// probably be moved to a better place
			if (FTedsWidgetDataColumn* TedsWidgetDataColumn = Storage->GetColumn<FTedsWidgetDataColumn>(UiRowHandle))
			{
				TedsWidgetDataColumn->WidgetConstructor = HeaderWidgetConstructor;
			}

			Widget = StorageUi->ConstructWidget(UiRowHandle, *HeaderWidgetConstructor,
				GetMetaData());
		}
		if (!Widget.IsValid())
		{
			Widget = SNew(STextBlock)
				.Text(DefaultHeaderText);
		}

		// A custom header can bring its own tooltip, which stands in for the description generated from the columns. Text is
		// restyled to match the rest of the tooltip while content built from widgets is embedded as it is. The header's own
		// tooltip is cleared either way, as the two would otherwise take turns depending on where the cursor sat.
		FText HeaderDescription;
		TSharedPtr<SWidget> HeaderTooltipContent;
		if (const TSharedPtr<SWidget> TooltipOwner = FindTooltipOwner(Widget.ToSharedRef()))
		{
			if (const TSharedPtr<IToolTip> HeaderTooltip = TooltipOwner->GetToolTip())
			{
				// SetToolTipText funnels through MakeToolTip, so text arrives as an SToolTip carrying that text while a
				// tooltip assembled from widgets carries none.
				const TSharedRef<SWidget> HeaderTooltipWidget = HeaderTooltip->AsWidget();
				if (HeaderTooltipWidget->GetType() == TEXT("SToolTip"))
				{
					HeaderDescription = StaticCastSharedRef<SToolTip>(HeaderTooltipWidget)->GetTextTooltip();
				}

				// The content sits inside the tooltip's own border, so embedding it doesn't bring a second background with it.
				if (HeaderDescription.IsEmpty())
				{
					HeaderTooltipContent = HeaderTooltip->GetContentWidget();

					// Detached before it is reparented, as a tooltip kept alive elsewhere would otherwise still list it as a child.
					HeaderTooltip->ResetContentWidget();
				}

				TooltipOwner->SetToolTipText(FText::GetEmpty());
			}
		}

		const bool* bColumnInitialSortIsAscending;
		const bool* bUseDisplayNameTooltipPtr;
		bool bPersistManualSort = false;

		{
			UE::Editor::DataStorage::FMetaDataEntryView MetaDataEntryView = GetMetaData().FindGeneric("bAllowSorting");
			const bool* bValue = MetaDataEntryView.TryGetExact<bool>();
			bCanManuallySort = bValue ? *bValue : true;
		}
		{
			UE::Editor::DataStorage::FMetaDataEntryView MetaDataEntryView = GetMetaData().FindForColumnsOrGeneric(ColumnTypes, "bColumnInitialSortIsAscending");
			bColumnInitialSortIsAscending = MetaDataEntryView.TryGetExact<bool>();
		}
		{
			UE::Editor::DataStorage::FMetaDataEntryView MetaDataEntryView = GetMetaData().FindGeneric("bUseDisplayNameTooltip");
			bUseDisplayNameTooltipPtr = MetaDataEntryView.TryGetExact<bool>();
		}
		{
			UE::Editor::DataStorage::FMetaDataEntryView MetaDataEntryView = GetMetaData().FindGeneric("bPersistManualSort");
			if (const bool* bValue = MetaDataEntryView.TryGetExact<bool>())
			{
				bPersistManualSort = *bValue;
			}
		}
		// Controls only whether the backing column types are named, as those are of interest to a developer rather than
		// to whoever is reading the table.
		const bool bUseDisplayNameTooltip = bUseDisplayNameTooltipPtr ? *bUseDisplayNameTooltipPtr : true;

		constexpr float SorterArrowWidth = 12.0f;
		constexpr float LabelledDescriptionIndent = 10.0f;
		constexpr float TypeNameSpacing = 6.0f;
		constexpr float ParagraphSpacing = 6.0f;
		constexpr float SectionSpacing = 6.0f;
		constexpr float DescriptionWrapWidth = 360.0f;

		const bool bHeaderSuppliedDescription = !HeaderDescription.IsEmpty() || HeaderTooltipContent.IsValid();

		// A lone description needs no label, as the header it hangs off already names it. Several run together as one block
		// without one, and the backing type is the point of the tooltip for a developer however many there are.
		const bool bLabelDescriptions = !bUseDisplayNameTooltip || (!bHeaderSuppliedDescription && ColumnTypes.Num() > 1);
		const float DescriptionIndent = bLabelDescriptions ? LabelledDescriptionIndent : 0.0f;

		// Laid out as widgets so a description wraps against its own indent, which a single block of tooltip text can't
		// do as it wraps everything back to the left edge.
		TSharedRef<SVerticalBox> TooltipBox = SNew(SVerticalBox);
		if (!HeaderDescription.IsEmpty())
		{
			TooltipBox->AddSlot()
				.AutoHeight()
				.Padding(0.0f, 0.0f, 0.0f, ParagraphSpacing)
				[
					SNew(STextBlock)
						.Text(HeaderDescription)
						.ColorAndOpacity(FStyleColors::Foreground)
						.WrapTextAt(DescriptionWrapWidth)
				];
		}
		else if (HeaderTooltipContent.IsValid())
		{
			TooltipBox->AddSlot()
				.AutoHeight()
				.Padding(0.0f, 0.0f, 0.0f, ParagraphSpacing)
				[
					HeaderTooltipContent.ToSharedRef()
				];
		}

		for (const TWeakObjectPtr<const UScriptStruct>& ColumnType : ColumnTypes)
		{
			if (const UScriptStruct* ColumnStruct = ColumnType.Get())
			{
				if (bLabelDescriptions)
				{
					TSharedRef<SHorizontalBox> NameLine = SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
							.AutoWidth()
							[
								SNew(STextBlock)
									.Text(ColumnStruct->GetDisplayNameText())
									.Font(FAppStyle::GetFontStyle("BoldFont"))
									.ColorAndOpacity(FStyleColors::White)
							];

					// The C++ name rides alongside the display name rather than replacing it, so the same label reads for a
					// developer and for whoever is reading the table.
					if (!bUseDisplayNameTooltip)
					{
						NameLine->AddSlot()
							.AutoWidth()
							.VAlign(VAlign_Bottom)
							.Padding(TypeNameSpacing, 0.0f, 0.0f, 0.0f)
							[
								SNew(STextBlock)
									.Text(FText::FromString(ColumnStruct->GetStructCPPName()))
									.Font(FAppStyle::GetFontStyle("SmallFont"))
									.ColorAndOpacity(FStyleColors::Foreground)
							];
					}

					TooltipBox->AddSlot()
						.AutoHeight()
						[
							NameLine
						];
				}

				if (!bHeaderSuppliedDescription)
				{
					const FText ColumnDescription = ColumnUtils::GetColumnDescription(
						ColumnStruct, ColumnUtils::EDescriptionLineBreaks::Collapse);
					if (!ColumnDescription.IsEmpty())
					{
						TooltipBox->AddSlot()
							.AutoHeight()
							.Padding(DescriptionIndent, 0.0f, 0.0f, ParagraphSpacing)
							[
								SNew(STextBlock)
									.Text(ColumnDescription)
									.ColorAndOpacity(FStyleColors::Foreground)
									.WrapTextAt(DescriptionWrapWidth - DescriptionIndent)
							];
					}
				}
			}
		}

		// Taken from the constructed sorters rather than from the columns' sortable properties, so the list is what the
		// header cycles through even where a sorter wasn't built from a property.
		bool bSortableHeadingAdded = false;
		for (int32 SorterIndex = 0; SorterIndex < ColumnSorters.Num(); ++SorterIndex)
		{
			const TSharedPtr<const FColumnSorterInterface>& Sorter = ColumnSorters[SorterIndex];
			if (FText ShortName = Sorter.IsValid() ? Sorter->GetShortName() : FText::GetEmpty(); !ShortName.IsEmpty())
			{
				// Added on the first named sorter, as a column can hold sorters that have no name to list.
				if (!bSortableHeadingAdded)
				{
					bSortableHeadingAdded = true;

					if (TooltipBox->NumSlots() > 0)
					{
						TooltipBox->AddSlot()
							.AutoHeight()
							.Padding(0.0f, 0.0f, 0.0f, SectionSpacing)
							[
								SNew(SSeparator)
									.Orientation(Orient_Horizontal)
									.Thickness(1.0f)
							];
					}

					TooltipBox->AddSlot()
						.AutoHeight()
						[
							SNew(STextBlock)
								.Text(NSLOCTEXT("TedsTableViewColumn", "SortableBy", "Sortable by:"))
								.Font(FAppStyle::GetFontStyle("BoldFont"))
								.ColorAndOpacity(FStyleColors::White)
						];
				}

				TooltipBox->AddSlot()
					.AutoHeight()
					[
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
							.AutoWidth()
							[
								// The arrow sits in a gutter every entry reserves, so the names line up whichever one is active.
								SNew(SBox)
									.WidthOverride(SorterArrowWidth)
									.HAlign(HAlign_Left)
									.VAlign(VAlign_Center)
									[
										SNew(SImage)
											.ColorAndOpacity(FSlateColor::UseForeground())
											.Image(TAttribute<const FSlateBrush*>::CreateRaw(
												this, &FTedsTableViewerColumn::GetSorterArrowBrush))
											.Visibility(TAttribute<EVisibility>::CreateRaw(
												this, &FTedsTableViewerColumn::GetSorterArrowVisibility, SorterIndex))
									]
							]
						+ SHorizontalBox::Slot()
							.AutoWidth()
							[
								SNew(STextBlock)
									.Text(MoveTemp(ShortName))
									.Font(TAttribute<FSlateFontInfo>::CreateRaw(
										this, &FTedsTableViewerColumn::GetSorterFont, SorterIndex))
							]
					];
			}
		}

		// Left unset where there turned out to be nothing to say, as an empty tooltip still opens an empty box.
		TSharedPtr<IToolTip> TooltipWidget;
		if (TooltipBox->NumSlots() > 0)
		{
			TooltipWidget = SNew(SToolTip)
				[
					TooltipBox
				];
		}

		InitialSortMode = EColumnSortMode::Ascending;
		if (bColumnInitialSortIsAscending)
		{
			InitialSortMode = *bColumnInitialSortIsAscending ? EColumnSortMode::Ascending : EColumnSortMode::Descending;
		}

		SHeaderRow::FColumn::FArguments Column = SHeaderRow::Column(ColumnName)
			.FillWidth(1)
			.HeaderComboVisibility(EHeaderComboVisibility::OnHover)
			.DefaultTooltip(DefaultHeaderText)
			.DefaultLabel(DefaultHeaderText)
			.SortMode_Raw(this, &FTedsTableViewerColumn::GetSortMode)
			.SortPriority_Raw(this, &FTedsTableViewerColumn::GetSortPriority)
			.IsSorting_Raw(this, &FTedsTableViewerColumn::IsSorting)
			.OnSort_Raw(this, &FTedsTableViewerColumn::OnHeaderSort)
			.InitialSortMode(InitialSortMode)
			.CanManuallySort(bCanManuallySort)
			.HeaderContent()
			[
				SNew(SHorizontalBox)
				+SHorizontalBox::Slot()
					.FillWidth(1.0f)
					[
						SNew(SBox)
							.MinDesiredHeight(20.0f)
							.VAlign(VAlign_Center)
							[
								Widget.ToSharedRef()
							]
					]
				+SHorizontalBox::Slot()
					.AutoWidth()
					[
						SNew(STextBlock)
							.Text_Raw(this, &FTedsTableViewerColumn::GetSortText)
							.Visibility_Raw(this, &FTedsTableViewerColumn::GetSortTextVisibility)
					]
			];

		if (TooltipWidget.IsValid())
		{
			Column.ToolTip(TooltipWidget);
		}
		{
			using UE::Editor::DataStorage::FMetaDataEntryView;
			auto IsSetToFalse = [](const FMetaDataEntryView& MetaDataEntryView)
			{
				const bool* bValue = MetaDataEntryView.TryGetExact<bool>();
				return bValue && !*bValue;
			};
			// A column of several types stays shown when one of them cannot be hidden, so each type is read, not only the first one
			// with a value as FindForColumnsOrGeneric does
			const bool bCannotBeHidden = IsSetToFalse(GetMetaData().FindGeneric(ColumnCanBeHiddenName))
				|| Algo::AnyOf(ColumnTypes, [this, &IsSetToFalse](const TWeakObjectPtr<const UScriptStruct>& ColumnType)
				{
					return IsSetToFalse(GetMetaData().FindForColumn(ColumnType, ColumnCanBeHiddenName));
				});
			if (bCannotBeHidden)
			{
				// ShouldGenerateWidget(true) keeps the column shown and disables its entry in the header menu. Left unset, the column also
				// shows, and the user can hide it from that menu
				Column.ShouldGenerateWidget(true);
			}
		}
		if (bPersistManualSort)
		{
			Column.IsManuallySorted_Raw(this, &FTedsTableViewerColumn::IsManuallySorted);
		}

		// Also read from the factory rows, so a column can be sized without a dedicated header constructor.
		const FHeaderWidgetSizeColumn* HeaderProperties = nullptr;
		if (HeaderWidgetConstructor)
		{
			HeaderProperties = Storage->GetColumn<FHeaderWidgetSizeColumn>(UiRowHandle);
			if (!HeaderProperties)
			{
				HeaderProperties = Storage->GetColumn<FHeaderWidgetSizeColumn>(HeaderWidgetConstructor->GetWidgetFactoryRow());
			}
		}
		if (!HeaderProperties && CellWidgetConstructor)
		{
			HeaderProperties = Storage->GetColumn<FHeaderWidgetSizeColumn>(CellWidgetConstructor->GetWidgetFactoryRow());
		}
		if (HeaderProperties)
		{
			float Width = HeaderProperties->Width;
			switch (HeaderProperties->ColumnSizeMode)
			{
			case EColumnSizeMode::Fill: Column.FillWidth(Width); break;
			case EColumnSizeMode::Fixed: Column.FixedWidth(Width); break;
			case EColumnSizeMode::Manual: Column.ManualWidth(Width); break;
			case EColumnSizeMode::FillSized: Column.FillSized(Width); break;
			}
		}
		// A fixed width from the column's metadata wins, so a viewer's owner can size columns without registering header widgets.
		{
			UE::Editor::DataStorage::FMetaDataEntryView MetaDataEntryView =
				GetMetaData().FindForColumnsOrGeneric(ColumnTypes, UE::Editor::DataStorage::ColumnFixedWidthName);
			if (const double* FixedWidth = MetaDataEntryView.TryGetExact<double>())
			{
				Column.FixedWidth(static_cast<float>(*FixedWidth));
			}
		}
		return Column;
	}

	void FTedsTableViewerColumn::Tick()
	{
		// Update any rows that could need widget updates
		if (!RowsToUpdate.IsEmpty())
		{
			UpdateWidgets();
		}
	}

	void FTedsTableViewerColumn::SetIsRowVisibleDelegate(FIsRowVisible InIsRowVisibleDelegate)
	{
		IsRowVisibleDelegate = MoveTemp(InIsRowVisibleDelegate);
	}

	void FTedsTableViewerColumn::OnGetSearchStringCallback(const RowHandle& InRowHandle, TArray< FString >& OutSearchStrings)
	{
		if (Storage)
		{
			// Each searcher writes into its own array slot, so no string is reserved or copied per searcher and row.
			OutSearchStrings.Reserve(OutSearchStrings.Num() + ColumnSearchers.Num());
			for (const TSharedPtr<const FColumnSearcherInterface>& Searcher : ColumnSearchers)
			{
				FString& SearchString = OutSearchStrings.Emplace_GetRef();
				Searcher->GetSearchableString(SearchString, *Storage, InRowHandle);
				if (SearchString.IsEmpty())
				{
					OutSearchStrings.Pop(EAllowShrinking::No);
				}
			}
		}
	}

	bool FTedsTableViewerColumn::HasSortInfo() const
	{
		return !ColumnSorters.IsEmpty();
	}

	void FTedsTableViewerColumn::SetInitialSortMode(EColumnSortMode::Type InSortMode)
	{
		InitialSortMode = InSortMode;
		ClearSort();
	}

	void FTedsTableViewerColumn::SetSortDelegates(FSortHandler InSortDelegates)
	{
		SortDelegates = MoveTemp(InSortDelegates);
	}

	void FTedsTableViewerColumn::ClearSort()
	{
		SorterShortName = FText::GetEmpty();
		ColumnSorterIndex = 0;
		ActiveSorterIndex = INDEX_NONE;
		bIsSorted = false;
		bIsManuallySorted = false;
		SortPriority = EColumnSortPriority::None;
	}

	void FTedsTableViewerColumn::RegisterQueries()
	{
		using namespace UE::Editor::DataStorage::Queries;

		const TConstArrayView<TWeakObjectPtr<const UScriptStruct>> ColumnTypes = GetMatchedColumns();
		
		// For each TEDS column this column is matched with, we'll add observers to track addition/removal to update any widgets
		for (const TWeakObjectPtr<const UScriptStruct>& ColumnType : ColumnTypes)
		{
			const FName ColumnAddObserverName = *(FString::Printf(TEXT("Column Add Monitor for %s Table Viewer Column, %s TEDS Column"), *ColumnName.ToString(), *ColumnType->GetName()));
			FObserver AddObserver(FObserver::EEvent::Add, ColumnType.Get());
			AddObserver.SetExecutionMode(EExecutionMode::GameThread);

			// TEDS-Outliner TODO: Long term if we move this into TypedElementOutlinerMode or similar we can get access to the exact
			// types the Outliner is looking at and specify them on .Where() to cut down on the things we are observing
			QueryHandle AddQueryHandle = Storage->RegisterQuery(
				Select(
					ColumnAddObserverName,
					AddObserver,
					[this](IQueryContext& Context, RowHandle Row)
					{
						RowsToUpdate.Add(TPair<RowHandle, bool>(Row, true));
					})
				.Where()
				.All(ColumnType.Get())
				.Compile());

			InternalObserverQueries.Add(AddQueryHandle);

			const FName ColumnRemoveObserverName = *(FString::Printf(TEXT("Column Remove Monitor for %s Table Viewer Column, %s TEDS Column"), *ColumnName.ToString(), *ColumnType->GetName()));
			FObserver RemoveObserver(FObserver::EEvent::Remove, ColumnType.Get());
			RemoveObserver.SetExecutionMode(EExecutionMode::GameThread);

			// Table Viewer TODO: We might be able to cut down on the rows we are querying for in the future by getting the rows from the query stack
			// but we currently have to use a generic query so we can support the TEDS-Outliner as well
			QueryHandle RemoveQueryHandle = Storage->RegisterQuery(
				Select(
					ColumnRemoveObserverName,
					RemoveObserver,
					[this](IQueryContext& Context, RowHandle Row)
					{
						RowsToUpdate.Add(TPair<RowHandle, bool>(Row, false));
					})
				.Where()
				.All(ColumnType.Get())
				.Compile());

			InternalObserverQueries.Add(RemoveQueryHandle);
		}

		// We are looking for widgets that have a row reference
		TArray<const UScriptStruct*> SelectionColumns({ FTypedElementSlateWidgetReferenceColumn::StaticStruct(), FTedsWidgetDataColumn::StaticStruct(), FTypedElementRowReferenceColumn::StaticStruct() });

		// Query to get all widgets that were created by this column
		WidgetQuery = Storage->RegisterQuery(
			Select()
				.ReadOnly(SelectionColumns)
			.Compile());
	}

	void FTedsTableViewerColumn::UnRegisterQueries()
	{
		for(const QueryHandle Query : InternalObserverQueries)
		{
			Storage->UnregisterQuery(Query);
		}
		
		Storage->UnregisterQuery(WidgetQuery);

	}

	bool FTedsTableViewerColumn::IsRowVisible(const RowHandle InRowHandle) const
	{
		if(IsRowVisibleDelegate.IsBound())
		{
			return IsRowVisibleDelegate.Execute(InRowHandle);
		}

		// If we don't have a delegate bound we just return true since in the worst case we will just spend time trying to update
		// rows that aren't visible and therefore don't have widgets due to virtualization
		return true; 
	}

	void FTedsTableViewerColumn::UpdateWidgets()
	{
		// The pending rows are taken out first, because the TEDS calls of a widget update can run the observers, and the rows added
		// by the observers wait for the next update
		const TMap<RowHandle, bool> PendingRows = MoveTemp(RowsToUpdate);
		if (!CellWidgetConstructor)
		{
			return;
		}

		// Remove any widget rows that don't actually need an update
		const TMap<RowHandle, bool> UpdatedRows = PendingRows.FilterByPredicate([this](const TPair<RowHandle, bool>& Pair) -> bool
		{
			// We don't have a widget for this item visible, so there is nothing to update
			if(!IsRowVisible(Pair.Key))
			{
				return false;
			}
			
			// Check if the row now matches the query conditions for this widget
			bool bMatchesQueryConditions = true;

			// First we try to match against the conditions provided by the widget constructor if possible
			const Queries::FConditions* WidgetConstructorConditions = CellWidgetConstructor->GetQueryConditions(Storage);
			if(WidgetConstructorConditions && WidgetConstructorConditions->IsCompiled())
			{
				bMatchesQueryConditions = bMatchesQueryConditions && Storage->MatchesColumns(Pair.Key, *WidgetConstructorConditions);
			}
			// If the widget constructor didn't provide any conditions, try to match against the columns we were provided on init
			else
			{
				bMatchesQueryConditions = bMatchesQueryConditions && Storage->MatchesColumns(Pair.Key, MatchedColumnConditions);
			}
			
			// If we are adding a column that we are monitoring and it now matches, or if we are removing a column that we are monitoring and it now
			// stops matching, there is a potential need for widget update
			return (bMatchesQueryConditions && Pair.Value) || (!bMatchesQueryConditions && !Pair.Value);
		});

		using namespace UE::Editor::DataStorage::Queries;

		TArray<RowHandle> MatchedWidgetRows;
		DirectQueryCallback RowCollector = CreateDirectQueryCallbackBinding([&MatchedWidgetRows](const IDirectQueryContext& Context, const RowHandle*)
		{
			MatchedWidgetRows.Append(Context.GetRowHandles());
		});

		// Run query to gather all widget rows
		Storage->RunQuery(WidgetQuery, RowCollector);

		// Run the actual logic outside the query because updating the widget can add/remove columns through the DataStorage which is invalid
		// when you are inside a query callback
		for(RowHandle Row : MatchedWidgetRows)
		{
			const FTypedElementSlateWidgetReferenceColumn* WidgetColumn = Storage->GetColumn<FTypedElementSlateWidgetReferenceColumn>(Row);
			const FTedsWidgetDataColumn* TedsWidgetDataColumn = Storage->GetColumn<FTedsWidgetDataColumn>(Row);

			const FTypedElementRowReferenceColumn* RowReferenceColumn = Storage->GetColumn<FTypedElementRowReferenceColumn>(Row);

			if(!ensureMsgf(WidgetColumn && RowReferenceColumn && TedsWidgetDataColumn,
				TEXT("Expected to have the widget reference, row reference and widget data columns since we queried for them")))
			{
				continue;
			}

			// Check if this widget's owning row is in our rows to update
			const bool* bColumnAddedPtr = UpdatedRows.Find(RowReferenceColumn->Row);
			// If not, skip it
			if(!bColumnAddedPtr)
			{
				continue;
			}

			// Check if the container TEDSWidget exists, if not we cannot update this widget
			const TSharedPtr<ITedsWidget> TedsWidget = TedsWidgetDataColumn->TedsWidget.Pin();
			if(!TedsWidget)
			{
				continue;
			}

			// A row has numerous widgets, make sure we only update the one that was created by our column by checking the constructor
			if(TedsWidgetDataColumn->WidgetConstructor != CellWidgetConstructor)
			{
				continue;
			}

			// If a column was added and we are here, we need to re-create the widget
			if(*bColumnAddedPtr)
			{
				if(const TSharedPtr<SWidget> RowWidget = StorageUi->ConstructInternalWidget(Row, *CellWidgetConstructor, GetMetaData()))
				{
					// The widget constructor stores the undecorated widget on the widget row while RowWidget may be wrapped in decorators.
					// The column is fetched again since constructing the widget can add columns to the row.
					const FTypedElementSlateWidgetReferenceColumn* UpdatedWidgetColumn = Storage->GetColumn<FTypedElementSlateWidgetReferenceColumn>(Row);
					const TSharedPtr<SWidget> InternalWidget = UpdatedWidgetColumn ? UpdatedWidgetColumn->Widget.Pin() : nullptr;
					TedsWidget->SetDecoratedContent(InternalWidget ? InternalWidget.ToSharedRef() : RowWidget.ToSharedRef(), RowWidget.ToSharedRef());
				}
			}
			// If a column was removed (and we don't match anymore) delete the internal widget
			else
			{
				TedsWidget->SetContent(SNullWidget::NullWidget);
			}
		}
	}

	FComboMetaDataView<FForceReadOnlyMetaDataView, FGenericMetaDataView, FColumnsMetaDataView> FTedsTableViewerColumn::GetMetaData() const
	{
		return FComboMetaDataView(FForceReadOnlyMetaDataView(bIsReadOnly))
			.Next(FGenericMetaDataView(WidgetMetaData))
			.Next(FColumnsMetaDataView(ColumnMetaData));
	}

	void FTedsTableViewerColumn::SetReadOnly(bool bInIsReadOnly)
	{
		bIsReadOnly = bInIsReadOnly;
	}

	FName FTedsTableViewerColumn::GetColumnName() const
	{
		return ColumnName;
	}

	FName FTedsTableViewerColumn::GetSavedName() const
	{
		// A table viewer which saves its hidden columns shows each TEDS column type in one column only,
		// so its path names the column
		for (const TWeakObjectPtr<const UScriptStruct>& MatchedColumn : MatchedColumns)
		{
			if (const UScriptStruct* MatchedColumnType = MatchedColumn.Get())
			{
				return FName(MatchedColumnType->GetPathName());
			}
		}
		return ColumnName;
	}
	
	TConstArrayView<TWeakObjectPtr<const UScriptStruct>> FTedsTableViewerColumn::GetMatchedColumns() const
	{
		return MatchedColumns;
	}

	ICoreProvider* FTedsTableViewerColumn::GetStorage() const
	{
		return Storage;
	}

	EColumnSortMode::Type FTedsTableViewerColumn::GetSortMode() const
	{
		if (!bIsSorted)
		{
			return EColumnSortMode::None;
		}

		const bool bMatchesInitialDirection = (ColumnSorterIndex & 1) == 1;
		return bMatchesInitialDirection
			? InitialSortMode
			: (InitialSortMode == EColumnSortMode::Ascending
				? EColumnSortMode::Descending
				: EColumnSortMode::Ascending);
	}

	EColumnSortPriority::Type FTedsTableViewerColumn::GetSortPriority() const
	{
		return SortPriority;
	}

	bool FTedsTableViewerColumn::IsSorting() const
	{
		return (bIsSorted && SortDelegates.IsSortingHandler.IsBound()) ? SortDelegates.IsSortingHandler.Execute() : false;
	}

	bool FTedsTableViewerColumn::IsManuallySorted() const
	{
		return bIsSorted && bIsManuallySorted;
	}

	void FTedsTableViewerColumn::OnHeaderSort(EColumnSortPriority::Type InSortPriority, const FName& InColumnId, EColumnSortMode::Type InSortDirection)
	{
		OnSortCallback(InSortPriority, InColumnId, InSortDirection);
		bIsManuallySorted = bIsSorted && bCanManuallySort;
	}

	EVisibility FTedsTableViewerColumn::GetSortTextVisibility() const
	{
		return (bIsSorted && !SorterShortName.IsEmpty()) ? EVisibility::Visible : EVisibility::Collapsed;
	}

	FText FTedsTableViewerColumn::GetSortText() const
	{
		return SorterShortName;
	}

	int32 FTedsTableViewerColumn::GetActiveSorterIndex() const
	{
		return bIsSorted ? ActiveSorterIndex : INDEX_NONE;
	}

	FSlateFontInfo FTedsTableViewerColumn::GetSorterFont(int32 SorterIndex) const
	{
		return FAppStyle::GetFontStyle(SorterIndex == GetActiveSorterIndex() ? "BoldFont" : "NormalFont");
	}

	const FSlateBrush* FTedsTableViewerColumn::GetSorterArrowBrush() const
	{
		const FTableColumnHeaderStyle& HeaderStyle =
			FAppStyle::Get().GetWidgetStyle<FTableColumnHeaderStyle>("TableView.Header.Column");
		const bool bIsSecondary = SortPriority == EColumnSortPriority::Secondary;

		const FSlateBrush* Brush = nullptr;
		if (GetSortMode() == EColumnSortMode::Ascending)
		{
			Brush = bIsSecondary ? &HeaderStyle.SortSecondaryAscendingImage : &HeaderStyle.SortPrimaryAscendingImage;
		}
		else
		{
			Brush = bIsSecondary ? &HeaderStyle.SortSecondaryDescendingImage : &HeaderStyle.SortPrimaryDescendingImage;
		}
		return Brush;
	}

	EVisibility FTedsTableViewerColumn::GetSorterArrowVisibility(int32 SorterIndex) const
	{
		// Hidden rather than collapsed so the names stay aligned whichever entry the arrow is on.
		return SorterIndex == GetActiveSorterIndex() ? EVisibility::Visible : EVisibility::Hidden;
	}

	TSharedPtr<SWidget> FTedsTableViewerColumn::FindTooltipOwner(const TSharedRef<SWidget>& Widget)
	{
		TSharedPtr<SWidget> Owner;
		if (const TSharedPtr<IToolTip> Tooltip = Widget->GetToolTip(); Tooltip.IsValid() && !Tooltip->IsEmpty())
		{
			Owner = Widget;
		}
		else if (FChildren* Children = Widget->GetChildren())
		{
			for (int32 ChildIndex = 0; ChildIndex < Children->Num() && !Owner.IsValid(); ++ChildIndex)
			{
				Owner = FindTooltipOwner(Children->GetChildAt(ChildIndex));
			}
		}
		return Owner;
	}

	void FTedsTableViewerColumn::OnSortCallback(
		EColumnSortPriority::Type InSortPriority, const FName& InColumnId, EColumnSortMode::Type InSortDirection)
	{
		if (!ColumnSorters.IsEmpty() && InColumnId == ColumnName)
		{
			bIsSorted = true;

			SortPriority = (InSortPriority == EColumnSortPriority::Secondary) ? EColumnSortPriority::Secondary : EColumnSortPriority::Primary;

			ActiveSorterIndex = static_cast<int32>(ColumnSorterIndex >> 1);
			TSharedPtr<const FColumnSorterInterface> Sorter = ColumnSorters[ActiveSorterIndex];

			if (ColumnSorters.Num() > 1)
			{
				FText ShortName = Sorter->GetShortName();
				SorterShortName = ShortName.IsEmpty()
					? FText::GetEmpty()
					: FText::Format(NSLOCTEXT("TedsTableViewColumn", "SorterName", " - {0}"), ShortName);
			}

			// To ensure consistency, we remove None cases
			if (InSortDirection == EColumnSortMode::None)
			{
				InSortDirection = (InitialSortMode != EColumnSortMode::None) ? InitialSortMode : EColumnSortMode::Ascending;
			}

			// If we are trying to change sort direction, we go to the next column sorter
			const EColumnSortMode::Type CurrentSortDirection = GetSortMode();
			if (CurrentSortDirection != InSortDirection)
			{
				// Each column sorter is used twice, once for ascending and once for descending sorts.
				ColumnSorterIndex = (ColumnSorterIndex + 1) % (ColumnSorters.Num() * 2);
				ensure(GetSortMode() == InSortDirection);
			}

			SortDelegates.OnSortHandler.ExecuteIfBound(ColumnName, Sorter, InSortDirection, SortPriority);
		}
	}
}

