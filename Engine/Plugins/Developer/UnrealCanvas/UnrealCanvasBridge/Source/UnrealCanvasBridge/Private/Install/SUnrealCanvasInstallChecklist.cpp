// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Install/SUnrealCanvasInstallChecklist.h"

#include "Styling/AppStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "UnrealCanvasInstall"

namespace UE::UnrealCanvasBridge
{
	void SUnrealCanvasInstallChecklist::Construct(const FArguments& InArgs)
	{
		OnGetChecklist = InArgs._OnGetChecklist;

		SetVisibility(TAttribute<EVisibility>::CreateSP(this, &SUnrealCanvasInstallChecklist::GetChecklistVisibility));

		ChildSlot
		[
			SNew(SBox)
			.Padding(0.0f, 12.0f, 0.0f, 0.0f)
			.MaxDesiredHeight(260.0f)
			[
				SNew(SVerticalBox)

				+ SVerticalBox::Slot()
				.AutoHeight()
				.Padding(0.0f, 0.0f, 0.0f, 4.0f)
				[
					SNew(STextBlock)
					.Text(LOCTEXT("ChecklistHeading", "Components"))
					.Font(FAppStyle::GetFontStyle("BoldFont"))
				]

				+ SVerticalBox::Slot()
				.FillHeight(1.0f)
				[
					SNew(SScrollBox)
					+ SScrollBox::Slot()
					[
						SAssignNew(Rows, SVerticalBox)
					]
				]
			]
		];
	}

	EVisibility SUnrealCanvasInstallChecklist::GetChecklistVisibility() const
	{
		return GetVisibilityFor(GetChecklist());
	}

	EVisibility SUnrealCanvasInstallChecklist::GetVisibilityFor(const FUnrealCanvasInstallChecklist* Checklist)
	{
		return Checklist && Checklist->HasPlan() && Checklist->GetItems().Num() > 0
			? EVisibility::Visible
			: EVisibility::Collapsed;
	}

	FText SUnrealCanvasInstallChecklist::DescribeState(const FUnrealCanvasInstallChecklistItem& Item)
	{
		using EState = FUnrealCanvasInstallChecklistItem::EState;

		switch (Item.State)
		{
		case EState::Pending:
			return LOCTEXT("ChecklistPending", "Pending");
		case EState::Downloading:
			return FText::Format(LOCTEXT("ChecklistDownloading", "Downloading {0}"), FText::AsPercent(Item.GetProgress()));
		case EState::Installed:
			return LOCTEXT("ChecklistInstalled", "Installed");
		case EState::AlreadyInstalled:
			return LOCTEXT("ChecklistAlreadyInstalled", "Already installed");
		case EState::Failed:
			return LOCTEXT("ChecklistFailed", "Failed");
		}
		return FText::GetEmpty();
	}

	FText SUnrealCanvasInstallChecklist::DescribeSize(const FUnrealCanvasInstallChecklistItem& Item)
	{
		const int64 Size = Item.GetDisplaySize();
		return Size > 0 ? FText::AsMemory(static_cast<uint64>(Size)) : FText::GetEmpty();
	}

	const FUnrealCanvasInstallChecklist* SUnrealCanvasInstallChecklist::GetChecklist() const
	{
		return OnGetChecklist.IsBound() ? OnGetChecklist.Execute() : nullptr;
	}

	const FUnrealCanvasInstallChecklistItem* SUnrealCanvasInstallChecklist::FindItem(int32 Index) const
	{
		const FUnrealCanvasInstallChecklist* Checklist = GetChecklist();
		return Checklist && Checklist->GetItems().IsValidIndex(Index) ? &Checklist->GetItems()[Index] : nullptr;
	}

	void SUnrealCanvasInstallChecklist::Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime)
	{
		SCompoundWidget::Tick(AllottedGeometry, InCurrentTime, InDeltaTime);

		// Only rows change with the plan; their contents read the checklist live.
		const FUnrealCanvasInstallChecklist* Checklist = GetChecklist();
		const uint32 Generation = Checklist ? Checklist->GetPlanGeneration() : 0;
		if (!BuiltGeneration.IsSet() || BuiltGeneration.GetValue() != Generation)
		{
			BuiltGeneration = Generation;
			RebuildRows();
		}
	}

	void SUnrealCanvasInstallChecklist::RebuildRows()
	{
		using EState = FUnrealCanvasInstallChecklistItem::EState;

		Rows->ClearChildren();

		const FUnrealCanvasInstallChecklist* Checklist = GetChecklist();
		const int32 NumItems = Checklist ? Checklist->GetItems().Num() : 0;
		for (int32 Index = 0; Index < NumItems; ++Index)
		{
			// Every lambda re-finds its item by index, so a row outliving its checklist shows nothing
			// rather than reading freed memory. Rows are rebuilt whenever the plan changes.
			TWeakPtr<SUnrealCanvasInstallChecklist> WeakThis = SharedThis(this);
			auto Find = [WeakThis, Index]() -> const FUnrealCanvasInstallChecklistItem*
			{
				const TSharedPtr<SUnrealCanvasInstallChecklist> This = WeakThis.Pin();
				return This ? This->FindItem(Index) : nullptr;
			};

			Rows->AddSlot()
			.AutoHeight()
			.Padding(0.0f, 2.0f)
			[
				SNew(SHorizontalBox)
				.ToolTipText_Lambda([Find]()
				{
					const FUnrealCanvasInstallChecklistItem* Item = Find();
					return Item && Item->State == EState::Failed ? Item->FailureMessage : FText::GetEmpty();
				})

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 6.0f, 0.0f)
				[
					SNew(SBox)
					.WidthOverride(16.0f)
					.HeightOverride(16.0f)
					[
						SNew(SImage)
						.Image_Lambda([Find]() -> const FSlateBrush*
						{
							const FUnrealCanvasInstallChecklistItem* Item = Find();
							if (!Item)
							{
								return FAppStyle::GetNoBrush();
							}
							switch (Item->State)
							{
							case EState::Downloading:
								return FAppStyle::GetBrush("Icons.CircleArrowDown");
							case EState::Installed:
							case EState::AlreadyInstalled:
								return FAppStyle::GetBrush("Icons.SuccessWithColor");
							case EState::Failed:
								return FAppStyle::GetBrush("Icons.ErrorWithColor");
							default:
								return FAppStyle::GetNoBrush();
							}
						})
					]
				]

				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text_Lambda([Find]()
					{
						const FUnrealCanvasInstallChecklistItem* Item = Find();
						return Item ? Item->DisplayLabel : FText::GetEmpty();
					})
					// The banner can sit in a narrow docked panel; wrap the label rather than clip the row.
					.AutoWrapText(true)
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(16.0f, 0.0f, 8.0f, 0.0f)
				[
					SNew(STextBlock)
					.Text_Lambda([Find]()
					{
						const FUnrealCanvasInstallChecklistItem* Item = Find();
						return Item ? DescribeSize(*Item) : FText::GetEmpty();
					})
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SBox)
					.MinDesiredWidth(120.0f)
					[
						SNew(STextBlock)
						.Text_Lambda([Find]()
						{
							const FUnrealCanvasInstallChecklistItem* Item = Find();
							return Item ? DescribeState(*Item) : FText::GetEmpty();
						})
					]
				]
			];
		}
	}
}

#undef LOCTEXT_NAMESPACE
