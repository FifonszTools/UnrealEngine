// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SObjectRuntimeReferencesView.h"

#include "Algo/AnyOf.h"
#include "Algo/Sort.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "HAL/PlatformApplicationMisc.h"
#include "InputCoreTypes.h"
#include "Styling/AppStyle.h"
#include "Styling/StyleDefaults.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Images/SThrobber.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SHyperlink.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SExpandableArea.h"
#include "Widgets/Layout/SGridPanel.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/Text/STextBlock.h"

// TraceInsights
#include "Insights/ObjectProfiler/ViewModels/ObjectNode.h"
#include "Insights/ObjectProfiler/ViewModels/ObjectReferencesModel.h"
#include "Insights/ObjectProfiler/Widgets/SObjectTableTreeView.h"

#define LOCTEXT_NAMESPACE "UE::Insights::ObjectProfiler::SObjectRuntimeReferencesView"

namespace UE::Insights::ObjectProfiler
{

using TraceServices::FObjectReferenceGraph;

namespace RuntimeReferencesViewPrivate
{
	constexpr int32 MaxReferencers = 20;
	constexpr int32 MaxShownReferencers = 500;
	constexpr int32 MaxChainIndent = 6;
	constexpr float IndentWidth = 12.0f;
	constexpr float DetailColumnFill = 0.6f;
	constexpr float SizeColumnWidth = 80.0f;
	constexpr float RevealColumnWidth = 20.0f;

	FText AsMemory(uint64 Bytes)
	{
		FNumberFormattingOptions Options;
		Options.MaximumFractionalDigits = 2;
		return FText::AsMemory(Bytes, &Options);
	}

	class SRuntimeReferenceRow : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SRuntimeReferenceRow)
			: _bHasDetailColumn(true)
			, _bIsHeader(false)
		{}
			SLATE_ARGUMENT(SObjectRuntimeReferencesView::FRow, Row)
			SLATE_ARGUMENT(bool, bHasDetailColumn)
			SLATE_ARGUMENT(bool, bIsHeader)
			SLATE_ATTRIBUTE(bool, IsRevealEnabled)
			SLATE_ATTRIBUTE(FText, RevealToolTip)
			SLATE_EVENT(FSimpleDelegate, OnActivated)
			SLATE_EVENT(FSimpleDelegate, OnReveal)
			SLATE_EVENT(FOnContextMenuOpening, OnContextMenuOpening)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			const SObjectRuntimeReferencesView::FRow& Row = InArgs._Row;
			OnActivated = InArgs._OnActivated;
			OnContextMenuOpening = InArgs._OnContextMenuOpening;
			bIsHeader = InArgs._bIsHeader;

			const FSlateColor SubduedColor = FSlateColor::UseSubduedForeground();
			const FSlateFontInfo Font = bIsHeader ? FAppStyle::Get().GetFontStyle("SmallFontBold") : FAppStyle::Get().GetFontStyle("NormalFont");

			// The indent and the icon stay inside the name column: as slots of their own they would take width from the
			// fill columns, so the detail column would start at a different place on each row.
			TSharedRef<SHorizontalBox> NameColumn = SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.AutoWidth()
				[
					SNew(SSpacer)
					.Size(FVector2D(float(Row.Indent) * IndentWidth, 1.0f))
				];
			if (Row.Icon)
			{
				NameColumn->AddSlot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 4.0f, 0.0f)
				[
					SNew(SImage)
					.Image(Row.Icon)
					.ColorAndOpacity(Row.IconColor)
				];
			}
			NameColumn->AddSlot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(Row.Step > 0 ? FText::Format(LOCTEXT("ChainStepFmt", "{0}. {1}"), FText::AsNumber(Row.Step), Row.Name) : Row.Name)
				.ToolTipText(Row.ToolTip)
				.Font(Font)
				.ColorAndOpacity(bIsHeader ? SubduedColor : FSlateColor::UseForeground())
				.OverflowPolicy(Row.bEllipsizeInMiddle ? ETextOverflowPolicy::MiddleEllipsis : ETextOverflowPolicy::Ellipsis)
			];

			TSharedRef<SHorizontalBox> Columns = SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					NameColumn
				];

			if (InArgs._bHasDetailColumn)
			{
				Columns->AddSlot()
				.FillWidth(DetailColumnFill)
				.VAlign(VAlign_Center)
				.Padding(6.0f, 0.0f, 0.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text(Row.Detail)
					.ToolTipText(Row.Detail)
					.Font(Font)
					.ColorAndOpacity(SubduedColor)
					.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
				];
			}

			Columns->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(6.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(SBox)
				.WidthOverride(SizeColumnWidth)
				.HAlign(HAlign_Right)
				[
					SNew(STextBlock)
					.Text(Row.Size)
					.Font(Font)
					.ColorAndOpacity(bIsHeader ? SubduedColor : FSlateColor::UseForeground())
				]
			];

			TSharedRef<SWidget> RevealWidget = SNullWidget::NullWidget;
			if (Row.bCanReveal)
			{
				RevealWidget = SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.ContentPadding(0.0f)
					.Visibility_Lambda([this]() { return IsHovered() ? EVisibility::Visible : EVisibility::Hidden; })
					.IsEnabled(InArgs._IsRevealEnabled)
					.ToolTipText(InArgs._RevealToolTip)
					.OnClicked_Lambda([OnReveal = InArgs._OnReveal]()
						{
							OnReveal.ExecuteIfBound();
							return FReply::Handled();
						})
					[
						SNew(SImage)
						.Image(FAppStyle::Get().GetBrush("Icons.Search"))
						.ColorAndOpacity(FSlateColor::UseForeground())
					];
			}
			Columns->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(2.0f, 0.0f, 0.0f, 0.0f)
			[
				SNew(SBox)
				.WidthOverride(RevealColumnWidth)
				[
					RevealWidget
				]
			];

			ChildSlot
			[
				SNew(SBorder)
				.BorderImage_Lambda([this]()
					{
						return !bIsHeader && IsHovered() ? FAppStyle::Get().GetBrush("Brushes.Hover") : FStyleDefaults::GetNoBrush();
					})
				.Padding(FMargin(4.0f, 2.0f))
				[
					Columns
				]
			];
		}

		virtual FReply OnMouseButtonDoubleClick(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			if (MouseEvent.GetEffectingButton() == EKeys::LeftMouseButton && OnActivated.IsBound())
			{
				OnActivated.Execute();
				return FReply::Handled();
			}
			return FReply::Unhandled();
		}

		virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			// Handled so that the button up, which opens the menu, comes here.
			return MouseEvent.GetEffectingButton() == EKeys::RightMouseButton && OnContextMenuOpening.IsBound() ? FReply::Handled() : FReply::Unhandled();
		}

		virtual FReply OnMouseButtonUp(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override
		{
			if (MouseEvent.GetEffectingButton() != EKeys::RightMouseButton || !OnContextMenuOpening.IsBound())
			{
				return FReply::Unhandled();
			}
			if (TSharedPtr<SWidget> Menu = OnContextMenuOpening.Execute())
			{
				const FWidgetPath WidgetPath = MouseEvent.GetEventPath() != nullptr ? *MouseEvent.GetEventPath() : FWidgetPath();
				FSlateApplication::Get().PushMenu(AsShared(), WidgetPath, Menu.ToSharedRef(), MouseEvent.GetScreenSpacePosition(), FPopupTransitionEffect::ContextMenu);
			}
			return FReply::Handled();
		}

	private:
		FSimpleDelegate OnActivated;
		FOnContextMenuOpening OnContextMenuOpening;
		bool bIsHeader = false;
	};
}

using namespace RuntimeReferencesViewPrivate;

static TSharedRef<SWidget> MakeFooterText(const FText& Text)
{
	return SNew(STextBlock)
		.Text(Text)
		.ColorAndOpacity(FSlateColor::UseSubduedForeground());
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectRuntimeReferencesView::Construct(const FArguments& InArgs)
{
	Mode = InArgs._Mode;
	IsForPreviousSelection = InArgs._IsForPreviousSelection;

	const auto IsComputing = [this]()
	{
		const TSharedPtr<SObjectTableTreeView> TableTreeView = WeakTableTreeView.Pin();
		return Mode == ERuntimeReferencesViewMode::WhatIf && TableTreeView.IsValid() && TableTreeView->IsWhatIfComputing();
	};
	const auto GetStatus = [this, IsComputing]() -> FText
	{
		if (IsComputing())
		{
			return LOCTEXT("Computing", "Computing...");
		}
		if (!StatusText.IsEmpty())
		{
			return StatusText;
		}
		const TSharedPtr<SObjectTableTreeView> TableTreeView = WeakTableTreeView.Pin();
		if (bWasRevealSkippedForUpdate && TableTreeView.IsValid() && TableTreeView->IsTreeUpdating())
		{
			return LOCTEXT("Reveal_SkippedForUpdate", "The table is updating. Try again when it finishes.");
		}
		if (IsForPreviousSelection.Get(false))
		{
			return LOCTEXT("WhatIfForPreviousSelection", "For the previous selection. Select rows to update it.");
		}
		return FText::GetEmpty();
	};

	ChildSlot
	[
		SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(8.0f, 4.0f, 8.0f, 0.0f)
		[
			SNew(SHorizontalBox)
			.Visibility_Lambda([GetStatus]()
				{
					return GetStatus().IsEmpty() ? EVisibility::Collapsed : EVisibility::Visible;
				})

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 6.0f, 0.0f)
			[
				SNew(SCircularThrobber)
				.Radius(7.0f)
				.Visibility_Lambda([IsComputing]() { return IsComputing() ? EVisibility::Visible : EVisibility::Collapsed; })
			]

			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text_Lambda(GetStatus)
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
				.AutoWrapText(true)
			]
		]

		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SNew(SScrollBox)
			+ SScrollBox::Slot()
			.Padding(FMargin(8.0f, 4.0f))
			[
				SNew(SBorder)
				.BorderImage(FStyleDefaults::GetNoBrush())
				.Padding(0.0f)
				// The previous result stays readable, dimmed, until the new one lands.
				.ColorAndOpacity_Lambda([IsComputing]() { return IsComputing() ? FLinearColor(1.0f, 1.0f, 1.0f, 0.5f) : FLinearColor::White; })
				[
					SAssignNew(ContentBox, SVerticalBox)
				]
			]
		]
	];
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectRuntimeReferencesView::SetSelection(TOptional<uint32> InSelectedObjectId, int32 InNumSelected)
{
	NumSelected = InNumSelected;
	NavigationStack.Reset();
	bShowAllReferencers = false;
	if (InSelectedObjectId.IsSet())
	{
		NavigationStack.Add(InSelectedObjectId.GetValue());
	}
	// The selection belongs to the current snapshot, so a model change seen later doesn't clear it.
	const TSharedPtr<SObjectTableTreeView> TableTreeView = WeakTableTreeView.Pin();
	WeakModel = TableTreeView.IsValid() ? TableTreeView->GetReferencesModel() : nullptr;
	Refresh();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectRuntimeReferencesView::SetActive(bool bInIsActive)
{
	bIsActive = bInIsActive;
	if (bIsActive && bNeedsRefresh)
	{
		Refresh();
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectRuntimeReferencesView::Reset()
{
	NavigationStack.Reset();
	NumSelected = 0;
	WeakModel.Reset();
	Refresh();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectRuntimeReferencesView::Refresh()
{
	if (!ContentBox.IsValid())
	{
		return;
	}
	if (!bIsActive)
	{
		bNeedsRefresh = true;
		return;
	}
	bNeedsRefresh = false;
	ContentBox->ClearChildren();
	StatusText = FText::GetEmpty();

	const TSharedPtr<SObjectTableTreeView> TableTreeView = WeakTableTreeView.Pin();
	const TSharedPtr<const FObjectReferencesModel> Model = TableTreeView.IsValid() ? TableTreeView->GetReferencesModel() : nullptr;
	if (!Model.IsValid())
	{
		AddHint(LOCTEXT("NoReferences", "This snapshot has no runtime references."));
		if (TableTreeView.IsValid())
		{
			AddHint(TableTreeView->GetHowToCaptureReferencesText());
		}
		return;
	}
	if (WeakModel.Pin() != Model)
	{
		// Another snapshot: the ids navigated to belong to the previous one.
		WeakModel = Model;
		NavigationStack.Reset();
	}

	if (Mode == ERuntimeReferencesViewMode::WhatIf)
	{
		if (!Model->IsLivenessSupported())
		{
			AddHint(LOCTEXT("WhatIfEditorCapture", "What-if models a cooked game, so it isn't available for an editor capture. Take the snapshot on a game or client."));
			return;
		}
		BuildWhatIf(*TableTreeView, *Model);
	}
	else
	{
		if (!Model->IsLivenessSupported())
		{
			AddHint(LOCTEXT("ReferencesEditorCapture", "Editor capture: the editor also keeps standalone assets and external packages alive, which isn't traced, so some objects show no path from a root."));
		}
		BuildReferences(*TableTreeView, *Model);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectRuntimeReferencesView::BuildReferences(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model)
{
	if (NavigationStack.IsEmpty())
	{
		if (NumSelected > 1)
		{
			AddHint(FText::Format(LOCTEXT("SeveralSelectedFmt", "{0} rows selected."), FText::AsNumber(NumSelected)));
			if (!Model.IsLivenessSupported())
			{
				return;
			}
			ContentBox->AddSlot()
			.AutoHeight()
			.HAlign(HAlign_Center)
			.Padding(0.0f, 4.0f)
			[
				SNew(SButton)
				.Text(LOCTEXT("ShowWhatIfButton", "Show Potential Savings"))
				.ToolTipText(LOCTEXT("ShowWhatIfButton_TT", "What removing the selected rows would free."))
				.OnClicked_Lambda([this]()
					{
						if (TSharedPtr<SObjectTableTreeView> PinnedTableTreeView = WeakTableTreeView.Pin())
						{
							PinnedTableTreeView->ShowWhatIfForSelection();
						}
						return FReply::Handled();
					})
			];
			return;
		}
		BuildTopRetainers(TableTreeView, Model);
		return;
	}

	BuildObject(TableTreeView, Model, NavigationStack.Last());
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectRuntimeReferencesView::BuildObject(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model, uint32 ObjectId)
{
	const FObjectReferenceGraph& Graph = Model.GetGraph();
	if (!Graph.IsObject(ObjectId))
	{
		AddHint(LOCTEXT("NotInSnapshot", "This object isn't in the snapshot's references."));
		return;
	}

	{
		TSharedRef<SHorizontalBox> Title = SNew(SHorizontalBox);
		if (NavigationStack.Num() > 1)
		{
			Title->AddSlot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 4.0f, 0.0f)
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.ToolTipText(LOCTEXT("Back_TT", "Back to the previous object."))
				.OnClicked_Lambda([this]()
					{
						NavigationStack.Pop(EAllowShrinking::No);
						bShowAllReferencers = false;
						Refresh();
						return FReply::Handled();
					})
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("Icons.ArrowLeft"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			];
		}
		Title->AddSlot()
		.FillWidth(1.0f)
		.VAlign(VAlign_Center)
		[
			SNew(STextBlock)
			.Text(GetNodeName(TableTreeView, Model, ObjectId))
			.ToolTipText(GetNodeToolTip(TableTreeView, Model, ObjectId))
			.Font(FAppStyle::Get().GetFontStyle("NormalFontBold"))
			.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
		];
		ContentBox->AddSlot()
		.AutoHeight()
		.Padding(0.0f, 2.0f)
		[
			Title
		];
	}

	const TSharedRef<SGridPanel> Facts = AddFacts();
	int32 FactRow = 0;
	const TraceServices::EObjectLiveness Liveness = Model.GetLiveness(ObjectId);
	AddFact(*Facts, FactRow++, LOCTEXT("LivenessFact", "Liveness"), MakeFactText(TableTreeView.GetLivenessDisplayName(Liveness), TableTreeView.GetLivenessDescription(Liveness)));

	const FText KeptAliveByLabel = LOCTEXT("KeptAliveByFact", "Kept alive by");
	if (Graph.IsPermanent(ObjectId))
	{
		AddFact(*Facts, FactRow++, KeptAliveByLabel, MakeFactText(LOCTEXT("PermanentHeadline", "Engine startup: garbage collection never frees it.")));
		return;
	}
	TArray<FObjectReferenceGraph::FLink> Chain;
	if (!Graph.FindRootChain(ObjectId, Chain))
	{
		AddFact(*Facts, FactRow++, KeptAliveByLabel, MakeFactText(LOCTEXT("PendingGCHeadline", "Nothing: the next garbage collection frees it.")));
		return;
	}

	const uint32 ClusterRoot = Graph.GetClusterRoot(ObjectId);
	if (Graph.IsRoot(ObjectId))
	{
		AddFact(*Facts, FactRow++, KeptAliveByLabel, MakeFactText(LOCTEXT("RootHeadline", "Itself: a root, in the root set, reference-counted or being loaded.")));
	}
	else
	{
		const bool bIsInRootCluster = ClusterRoot != FObjectReferenceGraph::InvalidNode
			&& Algo::AnyOf(Graph.GetClusterMembers(ClusterRoot), [&Graph](uint32 Member) { return Graph.IsRoot(Member); });
		const uint32 Dominator = Model.GetImmediateDominator(ClusterRoot != FObjectReferenceGraph::InvalidNode ? ClusterRoot : ObjectId);
		if (bIsInRootCluster)
		{
			AddFact(*Facts, FactRow++, LOCTEXT("KeptAliveByRootClusterFact", "Kept alive by its cluster"), MakeFactNode(TableTreeView, Model, ClusterRoot));
		}
		else if (Dominator != FObjectReferenceGraph::InvalidNode)
		{
			AddFact(*Facts, FactRow++, KeptAliveByLabel, MakeFactNode(TableTreeView, Model, Dominator));
		}
		else
		{
			AddFact(*Facts, FactRow++, KeptAliveByLabel, MakeFactText(LOCTEXT("KeptAliveBySeveral", "Several objects: removing any one of them alone doesn't free it.")));
		}
	}

	if (ClusterRoot != FObjectReferenceGraph::InvalidNode)
	{
		AddFact(*Facts, FactRow++, LOCTEXT("FreedWithClusterFact", "Freed with its cluster"),
			MakeFactText(FText::Format(LOCTEXT("ClusterFmt", "{0}, {1} objects freed only together"), AsMemory(Model.GetRetainedBytes(ClusterRoot)), FText::AsNumber(Graph.GetClusterMembers(ClusterRoot).Num())),
				LOCTEXT("Cluster_TT", "Garbage collection keeps or frees a cluster as a whole, so reaching any of its objects keeps all of them.")));
	}
	else
	{
		AddFact(*Facts, FactRow++, LOCTEXT("FreedIfRemovedAloneFact", "Freed if removed alone"),
			MakeFactText(AsMemory(Model.GetRetainedBytes(ObjectId)),
				LOCTEXT("FreedIfRemovedAlone_TT", "The object and everything only it keeps alive. Objects that share an asset each free little alone; the Potential Savings tab shows what removing all of them frees.")));
	}

	const uint32 Owner = Model.GetOwnerChains().FindOwner(ObjectId);
	if (Graph.IsObject(Owner))
	{
		AddFact(*Facts, FactRow++, LOCTEXT("SpawnedOrOwnedByFact", "Spawned or owned by"), MakeFactNode(TableTreeView, Model, Owner));
	}

	// A link's label names its reference to the next link, so each row shows the label of the link before it.
	{
		TArray<FRow> Rows;
		for (int32 Index = 0; Index < Chain.Num(); ++Index)
		{
			FText Via;
			if (Index > 0)
			{
				const FObjectReferenceGraph::FLink& Referencer = Chain[Index - 1];
				Via = GetLabelText(TableTreeView, Model, Referencer.NodeId, Referencer.LabelId);
			}
			FRow Row = MakeNodeRow(TableTreeView, Model, Chain[Index].NodeId, Via, FText::GetEmpty(), FMath::Min(Index, MaxChainIndent));
			Row.Step = Index + 1;
			Rows.Add(MoveTemp(Row));
		}
		AddSection(FName("Chain"), LOCTEXT("WhyLoaded", "Why is this loaded?"), INDEX_NONE, LOCTEXT("ViaHeading", "Via"), FText::GetEmpty(), Rows);
	}

	// Referencers, largest retained first. Class and Outer edges say little about why the object is loaded.
	TArray<FObjectReferenceGraph::FLink> Referencers;
	Graph.GetReferencers(ObjectId, Referencers);
	Referencers.RemoveAll([](const FObjectReferenceGraph::FLink& Link)
		{
			return Link.LabelId == FObjectReferenceGraph::ClassLabel || Link.LabelId == FObjectReferenceGraph::OuterLabel;
		});
	Algo::Sort(Referencers, [&Model](const FObjectReferenceGraph::FLink& A, const FObjectReferenceGraph::FLink& B)
		{
			return Model.GetRetainedBytes(A.NodeId) > Model.GetRetainedBytes(B.NodeId);
		});
	const int32 NumShown = FMath::Min(Referencers.Num(), bShowAllReferencers ? MaxShownReferencers : MaxReferencers);
	TArray<FRow> Rows;
	for (int32 Index = 0; Index < NumShown; ++Index)
	{
		const FObjectReferenceGraph::FLink& Link = Referencers[Index];
		Rows.Add(MakeNodeRow(TableTreeView, Model, Link.NodeId, GetLabelText(TableTreeView, Model, Link.NodeId, Link.LabelId), AsMemory(Model.GetRetainedBytes(Link.NodeId))));
	}
	TSharedPtr<SWidget> Footer;
	if (NumShown < Referencers.Num())
	{
		if (bShowAllReferencers)
		{
			Footer = MakeFooterText(FText::Format(LOCTEXT("MoreReferencersFmt", "And {0} more."), FText::AsNumber(Referencers.Num() - NumShown)));
		}
		else
		{
			Footer = SNew(SHyperlink)
				.Text(FText::Format(LOCTEXT("ShowAllReferencersFmt", "Show all {0}"), FText::AsNumber(Referencers.Num())))
				.OnNavigate_Lambda([this]()
					{
						bShowAllReferencers = true;
						Refresh();
					});
		}
	}
	AddSection(FName("Referencers"), LOCTEXT("ReferencedBy", "Referenced by"), Referencers.Num(), LOCTEXT("ViaHeading", "Via"), LOCTEXT("RetainsHeading", "Retains"), Rows, Footer);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectRuntimeReferencesView::BuildTopRetainers(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model)
{
	AddHint(LOCTEXT("SelectAnObject", "Select an object in the table to see why it's loaded."));

	TArray<FRow> Rows;
	for (const uint32 Node : Model.GetTopRetainers())
	{
		FText ClassName;
		if (Model.GetGraph().IsExternalReferencerNode(Node))
		{
			ClassName = LOCTEXT("EngineSystemClass", "Engine system");
		}
		else if (const TSharedPtr<FObjectNode> ObjectNode = TableTreeView.GetObjectNode(Node))
		{
			ClassName = GetUnmaskedClassName(*ObjectNode);
		}
		Rows.Add(MakeNodeRow(TableTreeView, Model, Node, ClassName, AsMemory(Model.GetRetainedBytes(Node))));
	}
	AddSection(FName("TopRetainers"), LOCTEXT("TopRetainers", "Top retainers"), Rows.Num(), LOCTEXT("ClassHeading", "Class"), LOCTEXT("RetainsHeading", "Retains"), Rows);
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectRuntimeReferencesView::BuildWhatIf(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model)
{
	const FObjectWhatIf* WhatIf = TableTreeView.GetWhatIf();
	if (!WhatIf)
	{
		if (!TableTreeView.IsWhatIfComputing())
		{
			AddHint(LOCTEXT("NoWhatIf", "Select objects or groups in the table to see what removing them would free."));
		}
		return;
	}
	const TraceServices::FObjectWhatIfResult& Result = WhatIf->Result;
	const FObjectReferenceGraph& Graph = Model.GetGraph();

	const TSharedRef<SGridPanel> Facts = AddFacts();
	int32 FactRow = 0;
	const FText RemovingLabel = LOCTEXT("RemovingFact", "Removing");
	if (WhatIf->SelectedObjectIds.Num() == 1)
	{
		AddFact(*Facts, FactRow++, RemovingLabel, MakeFactNode(TableTreeView, Model, WhatIf->SelectedObjectIds[0]));
	}
	else
	{
		AddFact(*Facts, FactRow++, RemovingLabel, MakeFactText(FText::Format(LOCTEXT("RemovingObjectsFmt", "{0} {0}|plural(one=object,other=objects)"), FText::AsNumber(Result.NumSelectedObjects))));
	}
	if (Result.NumRemovedObjects > Result.NumSelectedObjects)
	{
		AddFact(*Facts, FactRow++, LOCTEXT("AlsoRemovesFact", "Also removes"),
			MakeFactText(FText::Format(LOCTEXT("AlsoRemovesFmt", "{0} inner {0}|plural(one=object,other=objects) and owned actors"), FText::AsNumber(Result.NumRemovedObjects - Result.NumSelectedObjects)),
				LOCTEXT("AlsoRemoves_TT", "The objects outered to the selection, and the actors it spawned or owns.")));
	}
	AddFact(*Facts, FactRow++, LOCTEXT("FreesFact", "Frees"),
		MakeFactText(FText::Format(LOCTEXT("FreesFmt", "{0} in {1} {1}|plural(one=object,other=objects)"), AsMemory(Result.FreedSystemMemoryBytes + Result.FreedVideoMemoryBytes), FText::AsNumber(Result.NumFreedObjects)),
			LOCTEXT("Frees_TT", "A prediction for this snapshot, from its runtime references: what garbage collection would no longer reach. Streaming can move sizes between sessions.")));

	const auto MakeMoreFooter = [](int32 NumMore) -> TSharedPtr<SWidget>
	{
		if (NumMore <= 0)
		{
			return nullptr;
		}
		return MakeFooterText(FText::Format(LOCTEXT("AndMoreFmt", "And {0} more."), FText::AsNumber(NumMore)));
	};

	// Classes and packages name no row to reveal: the table rarely shows the class or package object itself.
	const FObjectWhatIfAggregation& Aggregation = WhatIf->Aggregation;
	{
		TArray<FRow> Rows;
		for (const FObjectWhatIfGroupRow& Group : Aggregation.TopClasses)
		{
			FRow Row = MakeNodeRow(TableTreeView, Model, Group.ObjectId, FText::AsNumber(Group.NumObjects), AsMemory(Group.Bytes));
			Row.bCanReveal = false;
			Rows.Add(MoveTemp(Row));
		}
		AddSection(FName("FreedByClass"), LOCTEXT("FreedByClass", "Freed by class"), Aggregation.TopClasses.Num() + Aggregation.NumOtherClasses,
			LOCTEXT("ObjectsHeading", "Objects"), LOCTEXT("SizeHeading", "Size"), Rows, MakeMoreFooter(Aggregation.NumOtherClasses));
	}
	{
		TArray<FRow> Rows;
		for (const FObjectWhatIfGroupRow& Group : Aggregation.TopPackages)
		{
			FRow Row = MakeNodeRow(TableTreeView, Model, Group.ObjectId, FText::GetEmpty(), AsMemory(Group.Bytes));
			// The path the tooltip and Copy Path show, as the table converts it, rather than the raw package name.
			if (!Row.CopyablePath.IsEmpty())
			{
				Row.Name = FText::FromString(Row.CopyablePath);
			}
			Row.bCanReveal = false;
			Row.bEllipsizeInMiddle = true;
			Rows.Add(MoveTemp(Row));
		}
		AddSection(FName("FreedByPackage"), LOCTEXT("FreedByPackage", "Freed by package"), Aggregation.TopPackages.Num() + Aggregation.NumOtherPackages,
			FText::GetEmpty(), LOCTEXT("SizeHeading", "Size"), Rows, MakeMoreFooter(Aggregation.NumOtherPackages));
	}
	if (!Result.StillHeld.IsEmpty())
	{
		const auto GetBytes = [&Graph](uint32 NodeId) { return Graph.GetSystemMemoryBytes(NodeId) + Graph.GetVideoMemoryBytes(NodeId); };
		TArray<TPair<uint32, uint32>> StillHeld = Result.StillHeld;
		Algo::Sort(StillHeld, [&GetBytes](const TPair<uint32, uint32>& A, const TPair<uint32, uint32>& B) { return GetBytes(A.Key) > GetBytes(B.Key); });
		TArray<FRow> Rows;
		for (int32 Index = 0; Index < FMath::Min(StillHeld.Num(), MaxWhatIfRows); ++Index)
		{
			const TPair<uint32, uint32>& Entry = StillHeld[Index];
			const FText KeptAliveBy = Entry.Value != FObjectReferenceGraph::InvalidNode ? GetNodeName(TableTreeView, Model, Entry.Value) : FText::GetEmpty();
			Rows.Add(MakeNodeRow(TableTreeView, Model, Entry.Key, KeptAliveBy, AsMemory(GetBytes(Entry.Key))));
		}
		// The what-if stops listing them at MaxStillHeld, in the order it finds them, so past that the count is unknown.
		const bool bIsCapped = StillHeld.Num() >= TraceServices::FObjectWhatIfResult::MaxStillHeld;
		const FText Title = bIsCapped
			? FText::Format(LOCTEXT("StillHeldCappedFmt", "Not freed: stays loaded ({0}+)"), FText::AsNumber(StillHeld.Num()))
			: LOCTEXT("StillHeld", "Not freed: stays loaded");
		const TSharedPtr<SWidget> Footer = bIsCapped
			? MakeFooterText(FText::Format(LOCTEXT("StillHeldMayHaveMoreFmt", "There may be more. The largest of the first {0} found are listed."), FText::AsNumber(StillHeld.Num())))
			: MakeMoreFooter(StillHeld.Num() - MaxWhatIfRows);
		AddSection(FName("StillHeld"), Title, bIsCapped ? INDEX_NONE : StillHeld.Num(),
			LOCTEXT("KeptAliveByHeading", "Kept alive by"), LOCTEXT("SizeHeading", "Size"), Rows, Footer);
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectRuntimeReferencesView::AddHint(const FText& Text)
{
	ContentBox->AddSlot()
	.AutoHeight()
	.Padding(0.0f, 6.0f)
	[
		SNew(STextBlock)
		.Text(Text)
		.ColorAndOpacity(FSlateColor::UseSubduedForeground())
		.Justification(ETextJustify::Center)
		.AutoWrapText(true)
	];
}

TSharedRef<SGridPanel> SObjectRuntimeReferencesView::AddFacts()
{
	TSharedRef<SGridPanel> Facts = SNew(SGridPanel).FillColumn(1, 1.0f);
	ContentBox->AddSlot()
	.AutoHeight()
	.Padding(0.0f, 4.0f)
	[
		Facts
	];
	return Facts;
}

void SObjectRuntimeReferencesView::AddFact(SGridPanel& Facts, int32 Row, const FText& Label, const TSharedRef<SWidget>& Value)
{
	Facts.AddSlot(0, Row)
	.Padding(0.0f, 2.0f, 12.0f, 2.0f)
	.VAlign(VAlign_Top)
	[
		SNew(STextBlock)
		.Text(Label)
		.ColorAndOpacity(FSlateColor::UseSubduedForeground())
	];
	Facts.AddSlot(1, Row)
	.Padding(0.0f, 2.0f)
	.VAlign(VAlign_Top)
	[
		Value
	];
}

TSharedRef<SWidget> SObjectRuntimeReferencesView::MakeFactText(const FText& Text, const FText& ToolTip)
{
	return SNew(STextBlock)
		.Text(Text)
		.ToolTipText(ToolTip)
		.AutoWrapText(true);
}

TSharedRef<SWidget> SObjectRuntimeReferencesView::MakeFactNode(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model, uint32 NodeId)
{
	const FRow Row = MakeNodeRow(TableTreeView, Model, NodeId, FText::GetEmpty(), FText::GetEmpty());
	if (!Row.bCanReveal)
	{
		return MakeFactText(Row.Name, Row.ToolTip);
	}
	// Left-aligned, so the link's underline spans only its text, not the whole column.
	return SNew(SBox)
		.HAlign(HAlign_Left)
		[
			SNew(SHyperlink)
			.Text(Row.Name)
			.ToolTipText(Row.ToolTip)
			.OnNavigate_Lambda([this, Row]()
				{
					OnRowActivated(Row);
				})
		];
}

void SObjectRuntimeReferencesView::AddSection(FName SectionId, const FText& Title, int32 Count, const FText& DetailHeading, const FText& SizeHeading, const TArray<FRow>& Rows, const TSharedPtr<SWidget>& Footer)
{
	const bool bHasDetailColumn = !DetailHeading.IsEmpty();
	TSharedRef<SVerticalBox> Body = SNew(SVerticalBox);

	FRow Header;
	Header.Name = LOCTEXT("NameHeading", "Name");
	Header.Detail = DetailHeading;
	Header.Size = SizeHeading;
	Body->AddSlot()
	.AutoHeight()
	[
		SNew(SRuntimeReferenceRow)
		.Row(Header)
		.bHasDetailColumn(bHasDetailColumn)
		.bIsHeader(true)
	];

	for (const FRow& Row : Rows)
	{
		Body->AddSlot()
		.AutoHeight()
		[
			SNew(SRuntimeReferenceRow)
			.Row(Row)
			.bHasDetailColumn(bHasDetailColumn)
			.IsRevealEnabled(this, &SObjectRuntimeReferencesView::CanReveal)
			.RevealToolTip_Lambda([this]()
				{
					return CanReveal()
						? LOCTEXT("Reveal_TT", "Reveal in Table: selects the object in the table. Objects the current filters hide can't be revealed.")
						: LOCTEXT("Reveal_Updating", "The table is updating.");
				})
			.OnActivated_Lambda([this, Row]() { OnRowActivated(Row); })
			.OnReveal_Lambda([this, Row]() { RevealRow(Row); })
			.OnContextMenuOpening_Lambda([this, Row]() { return MakeRowContextMenu(Row); })
		];
	}

	if (Footer.IsValid())
	{
		Body->AddSlot()
		.AutoHeight()
		.Padding(4.0f, 2.0f)
		[
			Footer.ToSharedRef()
		];
	}

	const FText AreaTitle = Count == INDEX_NONE ? Title : FText::Format(LOCTEXT("SectionTitleFmt", "{0} ({1})"), Title, FText::AsNumber(Count));
	ContentBox->AddSlot()
	.AutoHeight()
	.Padding(0.0f, 6.0f, 0.0f, 0.0f)
	[
		SNew(SExpandableArea)
		.AreaTitle(AreaTitle)
		.InitiallyCollapsed(CollapsedSections.Contains(SectionId))
		.OnAreaExpansionChanged_Lambda([this, SectionId](bool bIsExpanded)
			{
				if (bIsExpanded)
				{
					CollapsedSections.Remove(SectionId);
				}
				else
				{
					CollapsedSections.Add(SectionId);
				}
			})
		.BodyContent()
		[
			Body
		]
	];
}

////////////////////////////////////////////////////////////////////////////////////////////////////

SObjectRuntimeReferencesView::FRow SObjectRuntimeReferencesView::MakeNodeRow(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model, uint32 NodeId, const FText& Detail, const FText& Size, int32 Indent) const
{
	FRow Row;
	Row.NodeId = NodeId;
	Row.Name = GetNodeName(TableTreeView, Model, NodeId);
	Row.Detail = Detail;
	Row.Size = Size;
	Row.Indent = Indent;
	if (Model.GetGraph().IsExternalReferencerNode(NodeId))
	{
		Row.ToolTip = LOCTEXT("ExternalReferencer_TT", "An engine system that holds objects (an FGCObject). It has no row in the table.");
		return Row;
	}
	Row.ToolTip = GetNodeToolTip(TableTreeView, Model, NodeId);
	if (const TSharedPtr<FObjectNode> Node = TableTreeView.GetObjectNode(NodeId))
	{
		Row.Icon = Node->GetIcon();
		Row.IconColor = Node->GetIconColor();
		Row.bCanReveal = true;
		if (CanCopyObjectPath(*Node))
		{
			Row.CopyablePath = Node->GetObjectPath();
		}
	}
	return Row;
}

FText SObjectRuntimeReferencesView::GetNodeName(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model, uint32 NodeId) const
{
	if (Model.GetGraph().IsExternalReferencerNode(NodeId))
	{
		const FString Name = Model.GetExternalReferencerName(NodeId);
		return TableTreeView.IsIdentityMaskingEnabled() ? GetMaskedExternalReferencerName(Name) : FText::FromString(Name);
	}
	if (const TSharedPtr<FObjectNode> Node = TableTreeView.GetObjectNode(NodeId))
	{
		return Node->GetDisplayName();
	}
	return LOCTEXT("UnknownObject", "Unknown object");
}

FText SObjectRuntimeReferencesView::GetNodeToolTip(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model, uint32 NodeId) const
{
	const TSharedPtr<FObjectNode> Node = TableTreeView.GetObjectNode(NodeId);
	if (!Node.IsValid() || Node->IsIdentityMasked())
	{
		return FText::GetEmpty();
	}
	const FText ClassName = GetUnmaskedClassName(*Node);
	if (ClassName.IsEmpty())
	{
		return FText::Format(LOCTEXT("NodeToolTipNoClassFmt", "{0}\nRetains: {1}"), FText::FromString(Node->GetObjectPath()), AsMemory(Model.GetRetainedBytes(NodeId)));
	}
	return FText::Format(LOCTEXT("NodeToolTipFmt", "{0}\nClass: {1}\nRetains: {2}"), FText::FromString(Node->GetObjectPath()), ClassName, AsMemory(Model.GetRetainedBytes(NodeId)));
}

FText SObjectRuntimeReferencesView::GetLabelText(SObjectTableTreeView& TableTreeView, const FObjectReferencesModel& Model, uint32 NodeId, uint16 LabelId) const
{
	const FString Label = Model.GetLabelName(LabelId);
	if (Label.IsEmpty() || !TableTreeView.IsIdentityMaskingEnabled())
	{
		return FText::FromString(Label);
	}
	const TSharedPtr<FObjectNode> Referencer = Model.GetGraph().IsExternalReferencerNode(NodeId) ? nullptr : TableTreeView.GetObjectNode(NodeId);
	return ShouldShowReferenceLabel(LabelId, Label, Referencer.Get()) ? FText::FromString(Label) : FText::GetEmpty();
}

////////////////////////////////////////////////////////////////////////////////////////////////////

void SObjectRuntimeReferencesView::OnRowActivated(const FRow& Row)
{
	if (!Row.bCanReveal)
	{
		return;
	}
	if (Mode == ERuntimeReferencesViewMode::WhatIf)
	{
		RevealRow(Row);
	}
	else
	{
		NavigateTo(Row.NodeId);
	}
}

void SObjectRuntimeReferencesView::RevealRow(const FRow& Row)
{
	const TSharedPtr<SObjectTableTreeView> TableTreeView = WeakTableTreeView.Pin();
	if (!TableTreeView.IsValid() || !Row.bCanReveal)
	{
		return;
	}
	// The reveal button and menu are disabled meanwhile, but not double-click or the facts' links.
	if (TableTreeView->IsTreeUpdating())
	{
		bWasRevealSkippedForUpdate = true;
		return;
	}
	const bool bRevealed = Mode == ERuntimeReferencesViewMode::WhatIf ? TableTreeView->RevealObjectNodeForWhatIf(Row.NodeId) : TableTreeView->RevealObjectNode(Row.NodeId);
	StatusText = bRevealed ? FText::GetEmpty() : LOCTEXT("RevealHidden", "Hidden by the current filters.");
}

TSharedPtr<SWidget> SObjectRuntimeReferencesView::MakeRowContextMenu(const FRow& Row)
{
	FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection=*/ true, /*InCommandList=*/ nullptr);
	if (Row.bCanReveal)
	{
		// The menu outlives a rebuild, and the row's id means another object in another snapshot.
		const auto IsRowModelCurrent = [WeakTable = WeakTableTreeView, RowModel = WeakModel]()
		{
			const TSharedPtr<SObjectTableTreeView> TableTreeView = WeakTable.Pin();
			const TSharedPtr<const FObjectReferencesModel> Model = RowModel.Pin();
			return TableTreeView.IsValid() && Model.IsValid() && Model == TableTreeView->GetReferencesModel();
		};
		MenuBuilder.AddMenuEntry(
			LOCTEXT("RevealInTable", "Reveal in Table"),
			LOCTEXT("RevealInTable_TT", "Selects the object in the table. Objects the current filters hide can't be revealed."),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Search"),
			FUIAction(
				FExecuteAction::CreateSPLambda(this, [this, Row]() { RevealRow(Row); }),
				FCanExecuteAction::CreateSPLambda(this, [this, IsRowModelCurrent]() { return CanReveal() && IsRowModelCurrent(); })));
		if (Mode == ERuntimeReferencesViewMode::References)
		{
			MenuBuilder.AddMenuEntry(
				LOCTEXT("ShowWhyLoaded", "Show Why It's Loaded"),
				LOCTEXT("ShowWhyLoaded_TT", "Shows this object in the panel; Back returns."),
				FSlateIcon(),
				FUIAction(
					FExecuteAction::CreateSP(this, &SObjectRuntimeReferencesView::NavigateTo, Row.NodeId),
					FCanExecuteAction::CreateLambda(IsRowModelCurrent)));
		}
	}
	MenuBuilder.AddMenuEntry(
		LOCTEXT("CopyName", "Copy Name"),
		FText::GetEmpty(),
		FSlateIcon(FAppStyle::GetAppStyleSetName(), "GenericCommands.Copy"),
		FUIAction(FExecuteAction::CreateLambda([Name = Row.Name.ToString()]()
			{
				FPlatformApplicationMisc::ClipboardCopy(*Name);
			})));
	if (!Row.CopyablePath.IsEmpty())
	{
		MenuBuilder.AddMenuEntry(
			LOCTEXT("CopyPath", "Copy Path"),
			FText::GetEmpty(),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "GenericCommands.Copy"),
			FUIAction(FExecuteAction::CreateLambda([Path = Row.CopyablePath]()
				{
					FPlatformApplicationMisc::ClipboardCopy(*Path);
				})));
	}
	return MenuBuilder.MakeWidget();
}

bool SObjectRuntimeReferencesView::CanReveal() const
{
	const TSharedPtr<SObjectTableTreeView> TableTreeView = WeakTableTreeView.Pin();
	return TableTreeView.IsValid() && !TableTreeView->IsTreeUpdating();
}

void SObjectRuntimeReferencesView::NavigateTo(uint32 ObjectId)
{
	check(Mode == ERuntimeReferencesViewMode::References);
	NavigationStack.Add(ObjectId);
	bShowAllReferencers = false;
	Refresh();
}

} // namespace UE::Insights::ObjectProfiler

#undef LOCTEXT_NAMESPACE
