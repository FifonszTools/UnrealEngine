// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SContentSourceNavigationTree.h"

#include "QueryStack/ChangedRowsNode.h"

#include "Algo/Compare.h"
#include "Columns/SlateDelegateColumns.h"
#include "ContentSourceFavorites.h"
#include "ContentSources/Columns/ContentSourcesColumns.h"
#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Framework/TypedElementQueryContext.h"
#include "Elements/Framework/TypedElementRowHandleArray.h"
#include "Elements/Framework/TypedElementSorter.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "HierarchyViewerIntefaces.h"
#include "NavigationTreeRowWidget.h"
#include "QueryStack/HierarchyAncestorsNode.h"
#include "Styling/AppStyle.h"
#include "Styling/SegmentedControlStyle.h"
#include "TedsQueryNode.h"
#include "TedsRowArrayNode.h"
#include "TedsRowFilterNode.h"
#include "TedsRowMergeNode.h"
#include "TedsRowQueryResultsNode.h"
#include "TedsRowSortNode.h"
#include "TedsTableViewerColumn.h"
#include "TedsTableViewerUtils.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SSearchBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBar.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SOverlay.h"
#include "Widgets/STedsHierarchyViewer.h"

#define LOCTEXT_NAMESPACE "ContentSourceNavigationTree"

namespace TedsContentBrowser::Private
{
	/**
	 * The parents of the rows of the navigation tree: the navigation hierarchy of the view, with a heading above the rows below the root,
	 * one for the read-only rows and one for the others, and a heading above the favorites
	 */
	class FSourcesTreeHierarchyData final : public UE::Editor::DataStorage::IHierarchyViewerDataInterface
	{
	public:
		FSourcesTreeHierarchyData(UE::Editor::DataStorage::RelationTypeHandle InRelation, UE::Editor::DataStorage::RowHandle InRoot,
			TConstArrayView<UE::Editor::DataStorage::RowHandle> InSectionRows, bool bInShowsAllFolder)
			: Relation(InRelation)
			, RelationData(InRelation)
			, Root(InRoot)
			, SectionRows(InSectionRows)
			, bShowsAllFolder(bInShowsAllFolder)
		{
		}

		virtual UE::Editor::DataStorage::RowHandle GetParent(const UE::Editor::DataStorage::ICoreProvider& Storage,
			UE::Editor::DataStorage::RowHandle Row) const override
		{
			using namespace UE::Editor::DataStorage;
			using ESourcesSection = SNavigableContentView::ESourcesSection;
			if (SectionRows.Contains(Row) || Storage.HasColumns<FSourcesTreeSectionColumn>(Row))
			{
				return InvalidRowHandle;
			}
			if (Storage.HasColumns<FContentSourceFavoriteColumn>(Row))
			{
				return SectionRows[static_cast<int32>(ESourcesSection::Favorites)];
			}
			if (Row == Root)
			{
				return SectionRows[static_cast<int32>(ESourcesSection::Tree)];
			}
			const RowHandle Parent = Storage.GetRelationObject(Relation, Row);
			if (Parent != Root)
			{
				return Parent;
			}
			// The read-only rows are not in the All folder
			if (Storage.HasColumns<FReadOnlyNavigableRowTag>(Row))
			{
				return SectionRows[static_cast<int32>(ESourcesSection::ReadOnlyTree)];
			}
			return bShowsAllFolder ? Root : SectionRows[static_cast<int32>(ESourcesSection::Tree)];
		}

		// A heading has no rows of the hierarchy below it, so Shift+click on its arrow expands only the heading
		virtual void WalkDepthFirst(const UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle Row,
			UE::Editor::DataStorage::ICoreProvider::FHierarchyIterationCallback VisitFn,
			UE::Editor::DataStorage::ICoreProvider::ETraversalOrder TraversalOrder) const override
		{
			if (!Storage.HasColumns<FSourcesTreeSectionColumn>(Row) && !Storage.HasColumns<FContentSourceFavoriteColumn>(Row))
			{
				RelationData.WalkDepthFirst(Storage, Row, VisitFn, TraversalOrder);
			}
		}

	private:
		UE::Editor::DataStorage::RelationTypeHandle Relation;
		UE::Editor::DataStorage::FRelationTypeHierarchyViewerData RelationData;
		UE::Editor::DataStorage::RowHandle Root;
		TArray<UE::Editor::DataStorage::RowHandle> SectionRows;
		bool bShowsAllFolder = false;
	};

	// Sorts the headings in the order of their sections, the favorites in the order of the user, then the other rows by the name sorter
	// of the view
	class FSourcesTreeSorter final : public UE::Editor::DataStorage::FColumnSorterInterface
	{
	public:
		FSourcesTreeSorter(TSharedPtr<const FColumnSorterInterface> InNameSorter, TSharedRef<const TArray<UE::Editor::DataStorage::RowHandle>> InFavoriteOrder)
			: NameSorter(MoveTemp(InNameSorter))
			, FavoriteOrder(MoveTemp(InFavoriteOrder))
		{
		}

		virtual ESortType GetSortType() const override { return ESortType::ComparativeSort; }
		virtual FText GetShortName() const override { return NameSorter ? NameSorter->GetShortName() : FText::GetEmpty(); }
		virtual FName GetIdentifier() const override { return TEXT("TedsContentBrowser.SourcesTreeOrderThenName"); }

		virtual int32 Compare(const UE::Editor::DataStorage::ICoreProvider& InStorage, UE::Editor::DataStorage::RowHandle Left,
			UE::Editor::DataStorage::RowHandle Right) const override
		{
			const int32 Order = CompareSourcesOrder(InStorage, Left, Right);
			if (Order != 0 || !NameSorter || IsSourcesRow(InStorage, Left))
			{
				return Order;
			}
			return UsesPrefixesOnly()
				? ComparePrefixes([&](UE::Editor::DataStorage::RowHandle Row, uint32 ByteIndex) { return NameSorter->CalculatePrefix(InStorage, Row, ByteIndex); }, Left, Right)
				: NameSorter->Compare(InStorage, Left, Right);
		}

		virtual int32 CachedCompare(const UE::Editor::DataStorage::ICoreProvider& InStorage, UE::Editor::DataStorage::RowHandle Left,
			UE::Editor::DataStorage::FScratchEntry LeftScratch, UE::Editor::DataStorage::RowHandle Right,
			UE::Editor::DataStorage::FScratchEntry RightScratch) const override
		{
			const int32 Order = CompareSourcesOrder(InStorage, Left, Right);
			if (Order != 0 || !NameSorter || IsSourcesRow(InStorage, Left))
			{
				return Order;
			}
			return UsesPrefixesOnly()
				? ComparePrefixes([&](UE::Editor::DataStorage::RowHandle Row, uint32 ByteIndex)
					{
						return NameSorter->CachedCalculatePrefix(InStorage, Row, Row == Left ? LeftScratch : RightScratch, ByteIndex);
					}, Left, Right)
				: NameSorter->CachedCompare(InStorage, Left, LeftScratch, Right, RightScratch);
		}

		virtual UE::Editor::DataStorage::FPrefixInfo CalculatePrefix(const UE::Editor::DataStorage::ICoreProvider&,
			UE::Editor::DataStorage::RowHandle, uint32) const override
		{
			return {};
		}

		virtual UE::Editor::DataStorage::FPrefixInfo CachedCalculatePrefix(const UE::Editor::DataStorage::ICoreProvider&,
			UE::Editor::DataStorage::RowHandle, UE::Editor::DataStorage::FScratchEntry, uint32) const override
		{
			return {};
		}

		virtual const UScriptStruct* GetScratchType() const override { return NameSorter ? NameSorter->GetScratchType() : nullptr; }

		virtual void CacheRows(const UE::Editor::DataStorage::ICoreProvider& InStorage, TConstArrayView<UE::Editor::DataStorage::RowHandle> Rows,
			FStructArrayView Scratch) const override
		{
			if (NameSorter)
			{
				NameSorter->CacheRows(InStorage, Rows, Scratch);
			}
		}

	private:
		// A fixed size sorter only gives prefixes: its Compare returns 0
		bool UsesPrefixesOnly() const
		{
			const ESortType Type = NameSorter->GetSortType();
			return Type == ESortType::FixedSize64 || Type == ESortType::FixedSizeOnly;
		}

		template<typename FGetPrefix>
		static int32 ComparePrefixes(const FGetPrefix& GetPrefix, UE::Editor::DataStorage::RowHandle Left, UE::Editor::DataStorage::RowHandle Right)
		{
			for (uint32 ByteIndex = 0;; ByteIndex += sizeof(uint64))
			{
				const UE::Editor::DataStorage::FPrefixInfo LeftPrefix = GetPrefix(Left, ByteIndex);
				const UE::Editor::DataStorage::FPrefixInfo RightPrefix = GetPrefix(Right, ByteIndex);
				if (LeftPrefix.Prefix != RightPrefix.Prefix)
				{
					return LeftPrefix.Prefix < RightPrefix.Prefix ? -1 : 1;
				}
				if (!LeftPrefix.bHasRemainingBytes || !RightPrefix.bHasRemainingBytes)
				{
					return LeftPrefix.bHasRemainingBytes == RightPrefix.bHasRemainingBytes ? 0 : (LeftPrefix.bHasRemainingBytes ? 1 : -1);
				}
			}
		}

		static bool IsSourcesRow(const UE::Editor::DataStorage::ICoreProvider& InStorage, UE::Editor::DataStorage::RowHandle Row)
		{
			return InStorage.HasColumns<FSourcesTreeSectionColumn>(Row) || InStorage.HasColumns<FContentSourceFavoriteColumn>(Row);
		}

		// Returns the place of a heading, after it the place of a favorite, and after both the other rows, which compare as equal
		int32 GetSourcesOrder(const UE::Editor::DataStorage::ICoreProvider& InStorage, UE::Editor::DataStorage::RowHandle Row) const
		{
			constexpr int32 FavoritesStart = 16;
			if (const FSourcesTreeSectionColumn* Section = InStorage.GetColumn<FSourcesTreeSectionColumn>(Row))
			{
				return Section->Order;
			}
			if (InStorage.HasColumns<FContentSourceFavoriteColumn>(Row))
			{
				return FavoritesStart + FavoriteOrder->IndexOfByKey(Row);
			}
			return MAX_int32;
		}

		int32 CompareSourcesOrder(const UE::Editor::DataStorage::ICoreProvider& InStorage, UE::Editor::DataStorage::RowHandle Left,
			UE::Editor::DataStorage::RowHandle Right) const
		{
			const int32 LeftOrder = GetSourcesOrder(InStorage, Left);
			const int32 RightOrder = GetSourcesOrder(InStorage, Right);
			return LeftOrder == RightOrder ? 0 : (LeftOrder < RightOrder ? -1 : 1);
		}

		TSharedPtr<const FColumnSorterInterface> NameSorter;
		TSharedRef<const TArray<UE::Editor::DataStorage::RowHandle>> FavoriteOrder;
	};

	// The paths of the expanded folders of the navigation tree of the last closed view of each settings name. The next view with the
	// same name expands them, so the tree stays the same after a switch to another content source and back. It holds paths, not rows,
	// because a compile can replace the rows while no view exists
	static TMap<FName, TArray<FString>> ExpandedTreePathsBySettingsName;

	// The icon of each section, by section index
	static const FName SectionIconNames[] = { FName("Icons.Star"), FName("Icons.Package"), FName("Icons.Link") };

	void SContentSourceNavigationTree::Construct(const FArguments& InArgs, const TSharedRef<SNavigableContentView>& InView)
	{
		using namespace UE::Editor::DataStorage;

		View = InView;
		Storage = &InView->GetStorage();
		const bool bHasKeptExpansion = !InView->GetSettingsName().IsNone()
			&& ExpandedTreePathsBySettingsName.RemoveAndCopyValue(InView->GetSettingsName(), PendingExpandedTreePaths);
		// The first view of the editor session shows the folders below the All folder, so the tree does not start as one closed row
		if (!bHasKeptExpansion && InView->ShowsAllFolder())
		{
			PendingExpandedTreePaths.Add(InView->GetItemPath(InView->GetRootLocation()));
		}
		InView->OnSaveSessionState.AddSP(this, &SContentSourceNavigationTree::SaveExpandedTreePaths);
		InView->OnCurrentFoldersChanged.AddSP(this, &SContentSourceNavigationTree::SelectCurrentFoldersInTree);
		InView->OnShowSettingChanged.AddSP(this, &SContentSourceNavigationTree::OnShowSettingChanged);
		InView->OnRootChanged.AddSP(this, &SContentSourceNavigationTree::RebuildNavigationTree);
		InView->OnFavoritesChanged.AddSP(this, &SContentSourceNavigationTree::UpdateFavoriteRows);

		// A heading row for each section, which only this tree shows
		const TableHandle SectionTable = Storage->FindTable(UNavigationTreeRowWidgetFactory::SectionTableName);
		for (int32 SectionIndex = 0; SectionIndex < UE_ARRAY_COUNT(SectionRows); ++SectionIndex)
		{
			const ESourcesSection Section = static_cast<ESourcesSection>(SectionIndex);
			SectionRows[SectionIndex] = SectionTable != InvalidTableHandle ? Storage->AddRow(SectionTable) : InvalidRowHandle;
			if (SectionRows[SectionIndex] != InvalidRowHandle)
			{
				Storage->AddColumn(SectionRows[SectionIndex], FSourcesTreeSectionColumn{
					.GetTitle = MakeShared<const TFunction<FText()>>([WeakThis = TWeakPtr<SContentSourceNavigationTree>(SharedThis(this)), Section]()
					{
						const TSharedPtr<SContentSourceNavigationTree> PinnedThis = WeakThis.Pin();
						return PinnedThis ? PinnedThis->GetSectionTitle(Section) : FText::GetEmpty();
					}),
					.LeadingIconName = SectionIconNames[SectionIndex],
					.IconName = Section == ESourcesSection::ReadOnlyTree ? FName("Icons.Lock") : NAME_None,
					.Order = SectionIndex });
			}
		}
		SectionRowsNode = MakeShared<QueryStack::FRowArrayNode>();
		FavoriteRowsNode = MakeShared<QueryStack::FRowArrayNode>();
		UpdateFavoriteRows();
		UpdateSectionRows();

		SAssignNew(TreeScrollBar, SScrollBar);
		SAssignNew(NavigationTreeBox, SBox)
		[
			MakeNavigationTree()
		];
		// The Favorites and Dependencies settings of the Show in Sources Panel section of the Settings menu, in the look of SSegmentedControl,
		// whose multiple selection needs Shift or Ctrl
		const FSegmentedControlStyle& ToggleStyle = FAppStyle::Get().GetWidgetStyle<FSegmentedControlStyle>("SegmentedControl");
		const TSharedRef<SHorizontalBox> SectionToggles = SNew(SHorizontalBox);
		auto AddSettingToggle = [this, &SectionToggles](const FCheckBoxStyle* Style, FName IconName, TFunction<FText()> GetName,
			bool (SNavigableContentView::*IsShown)() const, void (SNavigableContentView::*SetShown)(bool))
		{
			// On the panel background, with a gap between the buttons
			SectionToggles->AddSlot()
			.AutoWidth()
			.Padding(SectionToggles->NumSlots() > 0 ? FMargin(2.f, 0.f, 0.f, 0.f) : FMargin(0.f))
			[
				SNew(SCheckBox)
				.Style(Style)
				.Padding(FMargin(4.f, 2.f))
				.ToolTipText_Lambda([GetName]()
				{
					return FText::Format(LOCTEXT("SectionToggleToolTip", "Show or hide {0}"), GetName());
				})
				.IsChecked_Lambda([this, IsShown]()
				{
					const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
					return PinnedView && (PinnedView.Get()->*IsShown)() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
				})
				.OnCheckStateChanged_Lambda([this, SetShown](ECheckBoxState State)
				{
					if (const TSharedPtr<SNavigableContentView> PinnedView = View.Pin())
					{
						(PinnedView.Get()->*SetShown)(State == ECheckBoxState::Checked);
					}
				})
				[
					SNew(SImage)
					.Image(FAppStyle::GetBrush(IconName))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			];
		};
		AddSettingToggle(&ToggleStyle.FirstControlStyle, SectionIconNames[static_cast<int32>(ESourcesSection::Favorites)],
			[this]() { return GetSectionTitle(ESourcesSection::Favorites); }, &SNavigableContentView::ShowsFavorites, &SNavigableContentView::SetShowsFavorites);
		AddSettingToggle(&ToggleStyle.LastControlStyle, SectionIconNames[static_cast<int32>(ESourcesSection::ReadOnlyTree)],
			[this]() { return GetSectionTitle(ESourcesSection::ReadOnlyTree); }, &SNavigableContentView::ShowsDependencies, &SNavigableContentView::SetShowsDependencies);
		// The section toggles and the search of the tree, then the tree with its pinned headings
		ChildSlot
		[
			SNew(SVerticalBox)
			+ SVerticalBox::Slot()
			.AutoHeight()
			.Padding(2.f, 2.f, 2.f, 4.f)
			[
				// Clips the toggles when the panel is narrower than the row
				SNew(SHorizontalBox)
				.Clipping(EWidgetClipping::ClipToBounds)
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				[
					SAssignNew(SearchBox, SSearchBox)
					.HintText(LOCTEXT("SearchHint", "Search Sources"))
					.OnTextChanged_Lambda([this](const FText& Text)
					{
						SetSearchText(Text.ToString());
					})
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(4.f, 0.f, 0.f, 0.f)
				[
					SectionToggles
				]
			]
			+ SVerticalBox::Slot()
			.FillHeight(1.f)
			[
				SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.f)
				[
					SNew(SOverlay)
					+ SOverlay::Slot()
					[
						NavigationTreeBox.ToSharedRef()
					]
					+ SOverlay::Slot()
					.VAlign(VAlign_Top)
					[
						SAssignNew(TopHeadingStack, SVerticalBox)
					]
					+ SOverlay::Slot()
					.VAlign(VAlign_Bottom)
					[
						SAssignNew(BottomHeadingStack, SVerticalBox)
					]
				]
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					TreeScrollBar.ToSharedRef()
				]
			]
		];
	}

	SContentSourceNavigationTree::~SContentSourceNavigationTree()
	{
		if (Storage)
		{
			for (const UE::Editor::DataStorage::RowHandle SectionRow : SectionRows)
			{
				if (Storage->IsRowAvailable(SectionRow))
				{
					Storage->RemoveRow(SectionRow);
				}
			}
		}
	}

	void SContentSourceNavigationTree::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
	{
		SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);
		UpdatePinnedHeadings();
		// The view saves the expansion of each heading. A heading expanded in the tree saves it, and a change of the view expands the heading
		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		if (!PinnedView || !NavigationTree || !NavigationTreeRows || !SearchText.IsEmpty())
		{
			return;
		}
		// A heading with no row below it yet, as before the rows of the tree come, cannot stay expanded in the tree, which is no
		// collapse by the user
		const bool bHasTreeRows = NavigationTreeRows->GetRows().Num() > UE_ARRAY_COUNT(SectionRows) + FavoriteOrder->Num();
		for (int32 SectionIndex = 0; SectionIndex < UE_ARRAY_COUNT(SectionRows); ++SectionIndex)
		{
			const ESourcesSection Section = static_cast<ESourcesSection>(SectionIndex);
			const bool bHasSectionRows = Section == ESourcesSection::Favorites ? !FavoriteOrder->IsEmpty() : bHasTreeRows && bSectionHasRows[SectionIndex];
			if (!bHasSectionRows || !NavigationTreeRows->GetRows().Contains(SectionRows[SectionIndex]))
			{
				continue;
			}
			const bool bTreeExpanded = NavigationTree->IsRowExpanded(SectionRows[SectionIndex]);
			const bool bViewExpanded = PinnedView->IsSourcesSectionExpanded(Section);
			if (SyncedSectionExpansion[SectionIndex].IsSet() && bTreeExpanded != SyncedSectionExpansion[SectionIndex].GetValue())
			{
				PinnedView->SetSourcesSectionExpanded(Section, bTreeExpanded);
				SyncedSectionExpansion[SectionIndex] = bTreeExpanded;
			}
			else if (!SyncedSectionExpansion[SectionIndex].IsSet() || bViewExpanded != bTreeExpanded)
			{
				NavigationTree->SetRowExpansion(SectionRows[SectionIndex], bViewExpanded);
				SyncedSectionExpansion[SectionIndex] = bViewExpanded;
			}
		}
	}

	TOptional<SContentSourceNavigationTree::ESourcesSection> SContentSourceNavigationTree::GetSection(UE::Editor::DataStorage::RowHandle Row) const
	{
		if (!HierarchyData || !Storage)
		{
			return {};
		}
		constexpr int32 MaxPathDepth = 1024;
		for (int32 Depth = 0; Storage->IsRowAvailable(Row) && Depth < MaxPathDepth; ++Depth)
		{
			const int32 SectionIndex = MakeArrayView(SectionRows).IndexOfByKey(Row);
			if (SectionIndex != INDEX_NONE)
			{
				return static_cast<ESourcesSection>(SectionIndex);
			}
			Row = HierarchyData->GetParent(*Storage, Row);
		}
		return {};
	}

	FText SContentSourceNavigationTree::GetSectionTitle(ESourcesSection Section) const
	{
		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		const UE::Editor::ContentBrowser::FTableViewerInitParams::FHierarchyParams* Hierarchy = PinnedView ? PinnedView->GetHierarchy().GetPtrOrNull() : nullptr;
		FText Title;
		switch (Section)
		{
		case ESourcesSection::Favorites:
			Title = LOCTEXT("FavoritesSection", "Favorites");
			break;
		case ESourcesSection::Tree:
			Title = Hierarchy && !Hierarchy->TreeTitle.IsEmpty() ? Hierarchy->TreeTitle : LOCTEXT("TreeSection", "Folders");
			break;
		case ESourcesSection::ReadOnlyTree:
			Title = PinnedView ? PinnedView->GetDependenciesDisplayName() : FText::GetEmpty();
			break;
		}
		const int32 SectionIndex = static_cast<int32>(Section);
		if (SearchText.IsEmpty() || SectionIndex < 0 || SectionIndex >= static_cast<int32>(UE_ARRAY_COUNT(SectionMatchCounts)))
		{
			return Title;
		}
		return FText::Format(LOCTEXT("SectionWithMatches", "{0} ({1})"), Title, FText::AsNumber(SectionMatchCounts[SectionIndex]));
	}

	bool SContentSourceNavigationTree::HasTreeRows() const
	{
		return NavigationTreeRows.IsValid() && !NavigationTreeRows->GetRows().IsEmpty();
	}

	bool SContentSourceNavigationTree::IsSourcesRow(UE::Editor::DataStorage::RowHandle Row) const
	{
		return MakeArrayView(SectionRows).Contains(Row) || Storage->HasColumns<FContentSourceFavoriteColumn>(Row);
	}

	UE::Editor::DataStorage::RowHandle SContentSourceNavigationTree::GetTargetRow(UE::Editor::DataStorage::RowHandle Row) const
	{
		if (Storage->HasColumns<FContentSourceFavoriteColumn>(Row))
		{
			const FTypedElementRowReferenceColumn* Reference = Storage->GetColumn<FTypedElementRowReferenceColumn>(Row);
			return Reference ? Reference->Row : UE::Editor::DataStorage::InvalidRowHandle;
		}
		return Row;
	}

	void SContentSourceNavigationTree::UpdateFavoriteRows()
	{
		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		const bool bShowsFavorites = PinnedView && PinnedView->ShowsFavorites();
		*FavoriteOrder = bShowsFavorites ? PinnedView->GetFavoriteEntryRows() : TArray<UE::Editor::DataStorage::RowHandle>();
		UE::Editor::DataStorage::FRowHandleArray& Rows = FavoriteRowsNode->GetMutableRows();
		Rows.Reset();
		for (const UE::Editor::DataStorage::RowHandle Row : *FavoriteOrder)
		{
			Rows.Add(Row);
		}
		FavoriteRowsNode->MarkDirty();
	}

	void SContentSourceNavigationTree::UpdateSectionRows()
	{
		using namespace UE::Editor::DataStorage;

		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		if (!PinnedView || !PinnedView->GetHierarchy().IsSet())
		{
			return;
		}
		// A heading with a title always shows, so a read-only row never waits for its heading as a row with no parent above the
		// headings. With no title, the read-only heading shows once there are read-only rows, and the other heading beside it. The
		// Favorites and Dependencies settings hide their sections
		const UE::Editor::ContentBrowser::FTableViewerInitParams::FHierarchyParams& Hierarchy = PinnedView->GetHierarchy().GetValue();
		bool& bHasReadOnlyRows = bSectionHasRows[static_cast<int32>(ESourcesSection::ReadOnlyTree)];
		bool& bHasOtherRows = bSectionHasRows[static_cast<int32>(ESourcesSection::Tree)];
		bHasReadOnlyRows = false;
		bHasOtherRows = false;
		if (Storage->IsRowAvailable(PinnedView->GetRootLocation()))
		{
			Storage->ForEachRelationSubject(Hierarchy.NavigationHierarchy, PinnedView->GetRootLocation(), [this, &PinnedView, &bHasReadOnlyRows, &bHasOtherRows](RowHandle Row)
			{
				const bool bIsReadOnly = Storage->HasColumns<FReadOnlyNavigableRowTag>(Row);
				bHasReadOnlyRows |= bIsReadOnly;
				bHasOtherRows |= !bIsReadOnly && PinnedView->IsNavigableRow(Row);
			});
		}
		const bool bShowsReadOnlyHeading = bHasReadOnlyRows || !Hierarchy.ReadOnlyTreeTitle.IsEmpty();
		const bool bShowsSection[] = {
			PinnedView->ShowsFavorites(),
			bShowsReadOnlyHeading || !Hierarchy.TreeTitle.IsEmpty(),
			bShowsReadOnlyHeading && PinnedView->ShowsDependencies() };
		FRowHandleArray NewRows;
		for (int32 SectionIndex = 0; SectionIndex < UE_ARRAY_COUNT(SectionRows); ++SectionIndex)
		{
			if (bShowsSection[SectionIndex])
			{
				NewRows.Add(SectionRows[SectionIndex]);
			}
		}
		FRowHandleArray& Rows = SectionRowsNode->GetMutableRows();
		if (!Rows.IsSame(NewRows))
		{
			Rows = MoveTemp(NewRows);
			SectionRowsNode->MarkDirty();
		}
	}

	void SContentSourceNavigationTree::SaveExpandedTreePaths(const SNavigableContentView& InView)
	{
		ExpandedTreePathsBySettingsName.Add(InView.GetSettingsName(), FindExpandedTreePaths(InView));
	}

	TSharedRef<SWidget> SContentSourceNavigationTree::MakeNavigationTree()
	{
		using namespace UE::Editor::DataStorage;

		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		if (!PinnedView || !PinnedView->GetHierarchy().IsSet())
		{
			return SNullWidget::NullWidget;
		}
		bShowsAllFolder = PinnedView->ShowsAllFolder();
		bShowsDependencies = PinnedView->ShowsDependencies();
		HierarchyData = MakeShared<FSourcesTreeHierarchyData>(PinnedView->GetHierarchy()->NavigationHierarchy, PinnedView->GetRootLocation(),
			MakeArrayView(SectionRows), bShowsAllFolder);
		NavigationTreeRows = MakeNavigationTreeQueryStack(*PinnedView);
		SAssignNew(NavigationTree, SHierarchyViewer, HierarchyData)
			.AllNodeProvider(NavigationTreeRows)
			.HeaderRowVisibility(EVisibility::Collapsed)
			.ExternalScrollbar(TreeScrollBar)
			.ExpanderPlacement(EHierarchyViewerExpanderPlacement::BeforeRowContent)
			// The indent and the margin of the expander arrow of SPathView, the defaults of SExpanderArrow
			.ExpanderIndentAmount(10.f)
			.ExpanderPadding(FMargin(0.f))
			// The parents of the current folder in the parent selection color, as in SPathView. A click on a highlighted parent
			// selects it, which goes to it
			.HighlightParentNodesForSelection(true)
			// Several folders, as in SPathView. The table viewer shows the rows of each
			.ListSelectionMode(ESelectionMode::Multi)
			// A selected folder stays selected inside a collapsed folder, as in SPathView, so the view keeps its rows
			.AllowInvisibleItemSelection(true)
			.ExpandNewRows(false)
			// The same tooltips as the rows of the table viewer
			.GenerateRowToolTip(true)
			.OnSelectionChanged(this, &SContentSourceNavigationTree::OnNavigationTreeSelectionChanged)
			.OnModelChanged(this, &SContentSourceNavigationTree::OnNavigableRowsChanged);
		// Expand or collapse the folder on a double click, as in SPathView. The expansion toggle of STableRow runs only for an
		// unhandled double click, and STedsTreeView handles each one through this column
		if (FWidgetDoubleClickedColumn* DoubleClickedColumn = Storage->GetColumn<FWidgetDoubleClickedColumn>(NavigationTree->GetWidgetRowHandle()))
		{
			DoubleClickedColumn->OnMouseButtonDoubleClick = MakeShared<FWidgetDoubleClickedColumn::FOnMouseButtonDoubleClick>();
			DoubleClickedColumn->OnMouseButtonDoubleClick->BindSPLambda(this, [this](FTedsRowHandle Row)
			{
				NavigationTree->SetRowExpansion(Row, !NavigationTree->IsRowExpanded(Row));
			});
		}
		// The open state of each folder, as the folder icon reads it: a current folder, or a folder expanded in the tree. The
		// FExpandedInUITag of a UI row misses an expansion made before the row has its UI row
		Storage->ChangeColumns(NavigationTree->GetWidgetRowHandle()).AddData(PinnedView->MakeViewParamsColumn(), FNavigationTreeFolderOpenColumn{
			.IsFolderOpen = MakeShared<const TFunction<bool(RowHandle)>>(
				[WeakTree = TWeakPtr<SHierarchyViewer>(NavigationTree), WeakView = View](RowHandle Row)
				{
					const TSharedPtr<SNavigableContentView> CurrentView = WeakView.Pin();
					if (CurrentView && CurrentView->GetCurrentFolders().Contains(Row))
					{
						return true;
					}
					const TSharedPtr<SHierarchyViewer> Tree = WeakTree.Pin();
					return Tree && Tree->IsRowExpanded(Row);
				}),
			.IsNavigable = MakeShared<const TFunction<bool(RowHandle)>>([WeakView = View](RowHandle Row)
				{
					const TSharedPtr<SNavigableContentView> CurrentView = WeakView.Pin();
					return CurrentView && CurrentView->IsNavigableRow(Row);
				}) }).Commit();
		// The menu of the items of the selected rows: the item of a favorite, and no heading
		if (FWidgetContextMenuColumn* ContextMenuColumn = Storage->GetColumn<FWidgetContextMenuColumn>(NavigationTree->GetWidgetRowHandle()))
		{
			ContextMenuColumn->OnContextMenuOpening = MakeShared<FOnContextMenuOpening>();
			ContextMenuColumn->OnContextMenuOpening->BindSPLambda(this, [this]() -> TSharedPtr<SWidget>
			{
				const TSharedPtr<SNavigableContentView> CurrentView = View.Pin();
				if (!CurrentView || !NavigationTree)
				{
					return nullptr;
				}
				TArray<RowHandle, TInlineAllocator<8>> SelectedRows;
				NavigationTree->ForEachSelectedRow([this, &SelectedRows](RowHandle Row)
				{
					const RowHandle Target = GetTargetRow(Row);
					if (!MakeArrayView(SectionRows).Contains(Row) && Storage->IsRowAvailable(Target))
					{
						SelectedRows.AddUnique(Target);
					}
				});
				return SelectedRows.IsEmpty() ? nullptr : CurrentView->MakeItemContextMenu(SelectedRows);
			});
		}
		UE::Editor::DataStorage::TableViewerUtils::SetHighlightText(Storage, NavigationTree->GetWidgetRowHandle(), FText::FromString(SearchText));

		// The tree shows one widget for each row, as STedsTileViewer shows its tiles, and not a widget for a column, because the
		// navigable rows of a content source can have any columns
		if (IUiProvider* StorageUi = GetMutableDataStorageFeature<IUiProvider>(UiFeatureName))
		{
			StorageUi->CreateWidgetConstructors(
				StorageUi->FindPurpose(UNavigationTreeRowWidgetFactory::GetWidgetPurpose()),
				FMetaDataView(),
				[this](IUiProvider::FWidgetConstructorPtr RowWidgetConstructor, TConstArrayView<TWeakObjectPtr<const UScriptStruct>> /*MatchedColumns*/)
				{
					NavigationTree->AddCustomRowWidget(MakeShared<FTedsTableViewerColumn>(TEXT("NavigationTreeRow"), RowWidgetConstructor));
					return false;
				});
		}
		return NavigationTree.ToSharedRef();
	}

	TSharedRef<UE::Editor::DataStorage::QueryStack::IRowNode> SContentSourceNavigationTree::MakeNavigationTreeQueryStack(const SNavigableContentView& InView)
	{
		using namespace UE::Editor::DataStorage;

		const UE::Editor::ContentBrowser::FTableViewerInitParams::FHierarchyParams& Hierarchy = InView.GetHierarchy().GetValue();
		const RowHandle RootLocation = InView.GetRootLocation();
		SearchMatchRows.Reset();
		// IsDescendantOf with InvalidRowHandle matches every row, so a tree with no root shows no row. OnRootChanged builds the tree
		// again when the root comes
		if (!Storage->IsRowAssigned(RootLocation))
		{
			return MakeShared<QueryStack::FRowArrayNode>();
		}
		// RefreshOnUpdate, because ForceRefreshOnUpdate rebuilds the tree and runs OnNavigableRowsChanged every frame
		TSharedRef<QueryStack::IRowNode> Rows = MakeShared<QueryStack::FRowQueryResultsNode>(*Storage,
			MakeShared<QueryStack::FQueryNode>(*Storage,
				Queries::Select()
					.Where(Hierarchy.NavigableConditions && Queries::IsDescendantOf(Hierarchy.NavigationHierarchy, RootLocation))
					.Compile()),
			QueryStack::FRowQueryResultsNode::ESyncActions::RefreshOnUpdate);
		TArray<TSharedPtr<QueryStack::IRowNode>> Parts({ Rows, SectionRowsNode, FavoriteRowsNode });
		if (bShowsAllFolder)
		{
			// The root, as the "All" folder of SPathView, above the rows below it
			FRowHandleArray RootRow;
			RootRow.Add(RootLocation);
			Parts.Add(MakeShared<QueryStack::FRowArrayNode>(MoveTemp(RootRow)));
		}
		Rows = MakeShared<QueryStack::FRowMergeNode>(Parts, QueryStack::FRowMergeNode::EMergeApproach::Unique);
		if (!bShowsDependencies)
		{
			// The Dependencies setting hides the rows of the read-only section
			Rows = MakeShared<QueryStack::FRowFilterNode>(Storage, Rows,
				[WeakThis = TWeakPtr<SContentSourceNavigationTree>(SharedThis(this))](Queries::TConstQueryContext<Queries::CurrentRowInfo> Context)
				{
					const TSharedPtr<SContentSourceNavigationTree> PinnedThis = WeakThis.Pin();
					return !PinnedThis || PinnedThis->GetSection(Context.GetCurrentRow()) != ESourcesSection::ReadOnlyTree;
				});
		}
		if (!SearchText.IsEmpty())
		{
			// The rows whose names hold the search, then their parents and their headings
			const TSharedRef<QueryStack::IRowNode> Matches = MakeShared<QueryStack::FRowFilterNode>(Storage, Rows,
				[WeakView = View, Storage = Storage, SectionRows = TArray<RowHandle>(MakeArrayView(SectionRows)), Text = SearchText](
					Queries::TConstQueryContext<Queries::CurrentRowInfo> Context)
				{
					const TSharedPtr<SNavigableContentView> PinnedView = WeakView.Pin();
					RowHandle Row = Context.GetCurrentRow();
					if (!PinnedView || SectionRows.Contains(Row))
					{
						return false;
					}
					if (Storage->HasColumns<FContentSourceFavoriteColumn>(Row))
					{
						const FTypedElementRowReferenceColumn* Reference = Storage->GetColumn<FTypedElementRowReferenceColumn>(Row);
						Row = Reference ? Reference->Row : InvalidRowHandle;
					}
					if (!Storage->IsRowAvailable(Row))
					{
						return false;
					}
					// A text with '/', such as "Creative/Devices", matches the end of the path. The name holds the last part of it, which
					// is checked first, so few rows build their path
					int32 SlashIndex = INDEX_NONE;
					if (!Text.FindLastChar(TEXT('/'), SlashIndex))
					{
						return PinnedView->GetItemName(Row).Contains(Text);
					}
					const FString LastPart = Text.RightChop(SlashIndex + 1);
					if (!PinnedView->GetItemName(Row).StartsWith(LastPart))
					{
						return false;
					}
					const FString Path = PinnedView->GetItemPath(Row);
					const int32 MatchIndex = Path.Find(Text, ESearchCase::IgnoreCase, ESearchDir::FromEnd);
					return MatchIndex != INDEX_NONE && Path.Len() - MatchIndex - Text.Len() < PinnedView->GetItemName(Row).Len() + 1;
				});
			SearchMatchRows = Matches;
			Rows = MakeShared<QueryStack::FHierarchyAncestorsNode>(*Storage, HierarchyData, Matches);
		}
		// The tree is sorted again only when its rows change, because RefreshOnUpdate runs the query again only when a table
		// of the query gains or loses a row. A folder row which changes its name in place keeps its old position until then. A new
		// FReadOnlyNavigableRowTag moves the row to another table, which moves it in the rows, so it sorts again. The query runs again
		// for each new row of its tables, and the sort of hundreds of thousands of folders takes seconds, so the same rows keep their order
		Rows = MakeShared<TedsContentBrowser::Private::FChangedRowsNode>(Rows, FSimpleDelegate());
		return MakeShared<QueryStack::FRowSortNode>(*Storage, Rows, MakeShared<FSourcesTreeSorter>(InView.GetNameSorter(), FavoriteOrder));
	}

	void SContentSourceNavigationTree::SetSearchText(const FString& Text)
	{
		const FString NewText = Text.TrimStartAndEnd();
		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		if (NewText == SearchText || !PinnedView || !NavigationTree)
		{
			return;
		}
		const bool bWasSearching = !SearchText.IsEmpty();
		SearchText = NewText;
		NavigationTreeRows = MakeNavigationTreeQueryStack(*PinnedView);
		NavigationTree->SetQueryStack(NavigationTreeRows);
		UE::Editor::DataStorage::TableViewerUtils::SetHighlightText(Storage, NavigationTree->GetWidgetRowHandle(), FText::FromString(SearchText));
		if (bWasSearching && SearchText.IsEmpty())
		{
			// The rows open before the search stay open, and the others close again
			for (const UE::Editor::DataStorage::RowHandle Row : SearchExpandedRows)
			{
				NavigationTree->SetRowExpansion(Row, false);
			}
			SearchExpandedRows.Reset();
			SelectCurrentFoldersInTree();
		}
	}

	void SContentSourceNavigationTree::RebuildNavigationTree()
	{
		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		if (!PinnedView)
		{
			return;
		}
		// A new tree, because a tree collapses each row which it gets after its first rows, such as the root for the All folder.
		// OnNavigableRowsChanged expands the rows again once the new tree has them
		PendingExpandedTreePaths = FindExpandedTreePaths(*PinnedView);
		if (PinnedView->ShowsAllFolder())
		{
			PendingExpandedTreePaths.AddUnique(PinnedView->GetItemPath(PinnedView->GetRootLocation()));
		}
		for (TOptional<bool>& Synced : SyncedSectionExpansion)
		{
			Synced.Reset();
		}
		NavigationTreeBox->SetContent(MakeNavigationTree());
	}

	void SContentSourceNavigationTree::UpdatePinnedHeadings()
	{
		using namespace UE::Editor::DataStorage;

		TArray<int32> NewTop;
		TArray<int32> NewBottom;
		const int32 NumRows = NavigationTree && TreeScrollBar ? NavigationTree->GetNumDisplayedRows() : 0;
		if (NumRows > 0)
		{
			// The section and the displayed index of each heading. The rows have one height, so the scroll bar gives the shown rows
			TArray<TPair<int32, int32>, TInlineAllocator<3>> Headings;
			int32 Index = 0;
			NavigationTree->ForEachDisplayedRow([this, &Headings, &Index](RowHandle Row, int32 Depth)
			{
				const int32 SectionIndex = Depth == 0 ? MakeArrayView(SectionRows).IndexOfByKey(Row) : INDEX_NONE;
				if (SectionIndex != INDEX_NONE)
				{
					Headings.Emplace(SectionIndex, Index);
				}
				++Index;
			});
			const float FirstShown = TreeScrollBar->DistanceFromTop() * static_cast<float>(NumRows);
			const float NumShown = TreeScrollBar->ThumbSizeFraction() * static_cast<float>(NumRows);
			for (int32 Order = 0; Order < Headings.Num(); ++Order)
			{
				// Each pinned heading covers one row, so a heading pins once it reaches the headings pinned before or after it
				const float Position = static_cast<float>(Headings[Order].Value) - FirstShown;
				if (Position < static_cast<float>(Order))
				{
					NewTop.Add(Headings[Order].Key);
				}
				else if (Position > NumShown - static_cast<float>(Headings.Num() - Order))
				{
					NewBottom.Add(Headings[Order].Key);
				}
			}
		}
		auto UpdateStack = [this](const TSharedPtr<SVerticalBox>& Stack, TArray<int32>& Pinned, TArray<int32>&& NewPinned)
		{
			if (!Stack || Pinned == NewPinned)
			{
				return;
			}
			Pinned = MoveTemp(NewPinned);
			Stack->ClearChildren();
			for (const int32 SectionIndex : Pinned)
			{
				Stack->AddSlot()
				.AutoHeight()
				[
					MakePinnedHeading(SectionIndex)
				];
			}
		};
		UpdateStack(TopHeadingStack, TopPinnedSections, MoveTemp(NewTop));
		UpdateStack(BottomHeadingStack, BottomPinnedSections, MoveTemp(NewBottom));
	}

	TSharedRef<SWidget> SContentSourceNavigationTree::MakePinnedHeading(int32 SectionIndex)
	{
		using namespace UE::Editor::DataStorage;

		const RowHandle SectionRow = SectionRows[SectionIndex];
		const FSourcesTreeSectionColumn* Section = Storage->GetColumn<FSourcesTreeSectionColumn>(SectionRow);
		if (!Section)
		{
			return SNullWidget::NullWidget;
		}
		return SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("Brushes.Header"))
			.Padding(FMargin(0.f, 0.f, 2.f, 0.f))
			.Cursor(EMouseCursor::Hand)
			.OnMouseButtonDown_Lambda([this, SectionRow](const FGeometry&, const FPointerEvent& MouseEvent)
			{
				if (MouseEvent.GetEffectingButton() != EKeys::LeftMouseButton || !NavigationTree)
				{
					return FReply::Unhandled();
				}
				NavigationTree->SetRowExpansion(SectionRow, !NavigationTree->IsRowExpanded(SectionRow));
				NavigationTree->ScrollIntoView(SectionRow);
				return FReply::Handled();
			})
			[
				// The height of the heading row
				SNew(SBox)
				.HeightOverride(SourcesSectionHeadingHeight)
				.VAlign(VAlign_Center)
				[
					SNew(SHorizontalBox)
					// The arrow of the heading row, at the indent of SExpanderArrow
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(0.f, 0.f, 2.f, 0.f)
					[
						SNew(SImage)
						.Image_Lambda([this, SectionRow]()
						{
							return FAppStyle::GetBrush(NavigationTree && NavigationTree->IsRowExpanded(SectionRow) ? "TreeArrow_Expanded" : "TreeArrow_Collapsed");
						})
						.ColorAndOpacity(FSlateColor::UseSubduedForeground())
					]
					+ SHorizontalBox::Slot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					[
						MakeSourcesSectionHeading(*Section)
					]
				]
			];
	}

	void SContentSourceNavigationTree::OnShowSettingChanged()
	{
		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		if (!PinnedView)
		{
			return;
		}
		UpdateFavoriteRows();
		UpdateSectionRows();
		// OnNavigableRowsChanged selects the current row once the tree has its new rows
		if (PinnedView->ShowsAllFolder() != bShowsAllFolder || PinnedView->ShowsDependencies() != bShowsDependencies)
		{
			RebuildNavigationTree();
		}
	}

	TArray<FString> SContentSourceNavigationTree::FindExpandedTreePaths(const SNavigableContentView& InView) const
	{
		// The pending paths wait for their folders, such as while the root is not mapped yet, and stay for the next tree and the next view.
		// The path of a removed folder stays too, so the folder opens again when a compile adds it back
		TArray<FString> ExpandedPaths = PendingExpandedTreePaths;
		if (!NavigationTree.IsValid() || !NavigationTreeRows.IsValid())
		{
			return ExpandedPaths;
		}
		for (const UE::Editor::DataStorage::RowHandle Row : NavigationTreeRows->GetRows())
		{
			// A row which the search opened is not kept
			if (IsSourcesRow(Row) || SearchExpandedRows.Contains(Row))
			{
				continue;
			}
			FString Path = NavigationTree->IsRowExpanded(Row) ? InView.GetItemPath(Row) : FString();
			// The names of a content source can be case-sensitive, and FString == is not
			const bool bIsNewPath = !Path.IsEmpty() && !ExpandedPaths.ContainsByPredicate([&Path](const FString& ExpandedPath)
			{
				return ExpandedPath.Equals(Path, ESearchCase::CaseSensitive);
			});
			if (bIsNewPath)
			{
				ExpandedPaths.Add(MoveTemp(Path));
			}
		}
		return ExpandedPaths;
	}

	void SContentSourceNavigationTree::OnNavigableRowsChanged()
	{
		using namespace UE::Editor::DataStorage;

		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		UpdateSectionRows();
		if (PinnedView && !PendingExpandedTreePaths.IsEmpty() && HasTreeRows())
		{
			// Keeps each path which the content source did not add yet, or which the tree does not show yet, for a later update
			PendingExpandedTreePaths.RemoveAll([this, &PinnedView](const FString& Path)
			{
				// FindItemByPath also finds a folder with another case, which is another folder in a content source with case-sensitive names
				const RowHandle Row = PinnedView->FindItemByPath(Path, EChildRowKind::Folder);
				if (Row == InvalidRowHandle || !PinnedView->GetItemPath(Row).Equals(Path, ESearchCase::CaseSensitive))
				{
					return false;
				}
				NavigationTree->SetRowExpansion(Row, true);
				return true;
			});
		}
		if (!SearchText.IsEmpty() && NavigationTreeRows)
		{
			// Each row which the search shows is open, so the matches show below their parents
			FMemory::Memzero(SectionMatchCounts);
			for (const RowHandle Row : NavigationTreeRows->GetRows())
			{
				if (!NavigationTree->IsRowExpanded(Row))
				{
					NavigationTree->SetRowExpansion(Row, true);
					SearchExpandedRows.Add(Row);
				}
			}
			if (SearchMatchRows)
			{
				for (const RowHandle Row : SearchMatchRows->GetRows())
				{
					if (const TOptional<ESourcesSection> Section = GetSection(Row))
					{
						++SectionMatchCounts[static_cast<int32>(Section.GetValue())];
					}
				}
			}
		}
		if (PinnedView)
		{
			PinnedView->OnNavigableRowsChanged();
		}
		// The view can keep its current folders, which the new rows of the tree show as selected
		SelectCurrentFoldersInTree();
	}

	void SContentSourceNavigationTree::OnNavigationTreeSelectionChanged(UE::Editor::DataStorage::RowHandle Row, ESelectInfo::Type SelectInfo)
	{
		using namespace UE::Editor::DataStorage;

		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		if (bSuppressTreeSelectionNavigation || !PinnedView)
		{
			return;
		}
		TArray<RowHandle> Folders;
		TArray<RowHandle> SelectedItems;
		TArray<RowHandle> SelectedSections;
		NavigationTree->ForEachSelectedRow([&](RowHandle SelectedRow)
		{
			if (MakeArrayView(SectionRows).Contains(SelectedRow))
			{
				SelectedSections.Add(SelectedRow);
				return;
			}
			const RowHandle Target = GetTargetRow(SelectedRow);
			if (!Storage->IsRowAvailable(Target))
			{
				return;
			}
			// A favorite item goes to its folder, with the item selected, as a click on it in the Favorites list of SContentBrowser
			if (Target != SelectedRow && !PinnedView->IsNavigableRow(Target))
			{
				if (PinnedView->IsListedInFolder(Target))
				{
					Folders.AddUnique(Storage->GetRelationObject(PinnedView->GetHierarchy()->NavigationHierarchy, Target));
					SelectedItems.AddUnique(Target);
				}
				return;
			}
			Folders.AddUnique(Target);
		});
		// A click on a heading opens or closes its section
		if (!SelectedSections.IsEmpty())
		{
			TGuardValue<bool> SelectionGuard(bSuppressTreeSelectionNavigation, true);
			for (const RowHandle SectionRow : SelectedSections)
			{
				NavigationTree->SetSelection(SectionRow, /*bSelected=*/ false, ESelectInfo::Direct);
				if (SectionRow == Row)
				{
					NavigationTree->SetRowExpansion(SectionRow, !NavigationTree->IsRowExpanded(SectionRow));
				}
			}
		}
		// The view keeps its folders while a Ctrl+click deselects the last selected one
		if (Folders.IsEmpty())
		{
			return;
		}
		PinnedView->TurnOffFiltersHidingRows(SelectedItems);
		{
			TGuardValue<bool> NavigationGuard(bIsNavigatingFromTree, true);
			PinnedView->NavigateToFolders(PinnedView->KeepCurrentFoldersFirst(Folders));
		}
		if (!SelectedItems.IsEmpty())
		{
			PinnedView->ClearSelection();
			PinnedView->SelectRowsOnNextTick(MoveTemp(SelectedItems));
		}
	}

	void SContentSourceNavigationTree::SelectCurrentFoldersInTree()
	{
		using namespace UE::Editor::DataStorage;

		const TSharedPtr<SNavigableContentView> PinnedView = View.Pin();
		if (!PinnedView || !NavigationTree.IsValid() || PinnedView->GetCurrentFolders().IsEmpty())
		{
			return;
		}

		TGuardValue<bool> SelectionGuard(bSuppressTreeSelectionNavigation, true);

		const TArray<RowHandle>& CurrentFolders = PinnedView->GetCurrentFolders();
		const RowHandle RootLocation = PinnedView->GetRootLocation();
		const bool bShowAllFolder = PinnedView->ShowsAllFolder();
		// The parents of the current folders open once for each change of the folders or of their paths. A parent closed by the user
		// therefore stays closed when the rows of the tree change, a moved folder shows in its new parent, and a folder which a compile
		// replaces at the same path shows in the new row of its parent, which starts closed
		TArray<FString> CurrentFolderPaths;
		CurrentFolderPaths.Reserve(CurrentFolders.Num());
		for (const UE::Editor::DataStorage::RowHandle Folder : CurrentFolders)
		{
			CurrentFolderPaths.Add(PinnedView->GetItemPath(Folder));
		}
		// The names of a content source can be case-sensitive, and FString == is not
		const bool bExpandsParents = CurrentFolders != ParentsExpandedFolders
			|| !Algo::Compare(
				CurrentFolderPaths,
				ParentsExpandedFolderPaths,
				[](const FString& Path, const FString& OtherPath)
				{
					return Path.Equals(OtherPath, ESearchCase::CaseSensitive);
				});
		if (HasTreeRows())
		{
			ParentsExpandedFolders = CurrentFolders;
			ParentsExpandedFolderPaths = MoveTemp(CurrentFolderPaths);
		}
		// A selected favorite of a current folder stays selected in place of the folder, so a click on a favorite keeps it selected
		TArray<RowHandle> KeptFavorites;
		NavigationTree->ForEachSelectedRow([this, &CurrentFolders, &KeptFavorites](RowHandle SelectedRow)
		{
			if (SelectedRow != GetTargetRow(SelectedRow) && CurrentFolders.Contains(GetTargetRow(SelectedRow)))
			{
				KeptFavorites.Add(SelectedRow);
			}
		});
		// SetSelection does not deselect the previous folder, which would then show as selected instead of as a parent
		NavigationTree->ClearSelection();
		for (const RowHandle Favorite : KeptFavorites)
		{
			NavigationTree->SetSelection(Favorite, /*bSelected=*/ true, ESelectInfo::Direct);
		}
		for (const RowHandle Folder : CurrentFolders)
		{
			// The root is in the tree only as the All folder
			const bool bHasSelectedFavorite = KeptFavorites.ContainsByPredicate([this, Folder](RowHandle Favorite) { return GetTargetRow(Favorite) == Folder; });
			if ((Folder == RootLocation && !bShowAllFolder) || bHasSelectedFavorite)
			{
				continue;
			}
			const TArray<RowHandle> Path = PinnedView->BuildPathFromRoot(Folder);
			if (bExpandsParents && Path.Num() > (bShowAllFolder ? 1 : 2))
			{
				NavigationTree->ExpandWithParents(Path[Path.Num() - 2]);
			}
			NavigationTree->SetSelection(Folder, /*bSelected=*/ true, ESelectInfo::Direct);
		}
		// A click in the tree keeps the tree where it is, so a Ctrl+click on a far folder does not scroll back to the first folder. A
		// change of the rows of the tree keeps it where the user scrolled it, as it keeps the parents which the user closed
		if (bExpandsParents && !bIsNavigatingFromTree && (CurrentFolders[0] != RootLocation || bShowAllFolder))
		{
			NavigationTree->ScrollIntoView(CurrentFolders[0]);
		}
	}
}

#undef LOCTEXT_NAMESPACE
