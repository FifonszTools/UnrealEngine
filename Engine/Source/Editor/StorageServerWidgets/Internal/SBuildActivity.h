// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Experimental/BuildServerInterface.h"
#include "Experimental/ZenServerInterface.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SWidget.h"
#include "Widgets/Views/ITableRow.h"
#include "Widgets/Views/SListView.h"
#include "Widgets/Views/STableRow.h"
#include "Widgets/Views/STableViewBase.h"

#define UE_API STORAGESERVERWIDGETS_API

class SBuildActivityTableRow;

class SBuildActivity : public SCompoundWidget
{
	SLATE_BEGIN_ARGS(SBuildActivity)
		: _ZenServiceInstance(nullptr)
		, _BuildServiceInstance(nullptr)
	{ }

	SLATE_ATTRIBUTE(TSharedPtr<UE::Zen::FZenServiceInstance>, ZenServiceInstance);
	SLATE_ATTRIBUTE(TSharedPtr<UE::Zen::Build::FBuildServiceInstance>, BuildServiceInstance);

	SLATE_END_ARGS()

	struct FBuildActivity : public TSharedFromThis<FBuildActivity>
	{
		FString Name;
		FString Platform;
		FString CommitIdentifier;
		UE::Zen::Build::FBuildServiceInstance::FBuildTransfer Transfer;
	};

	UE_API void Construct(const FArguments& InArgs);

	void AddBuildTransfer(UE::Zen::Build::FBuildServiceInstance::FBuildTransfer Transfer, FStringView Name, FStringView Platform, FStringView CommitIdentifier = FStringView())
	{
		TSharedPtr<SBuildActivity::FBuildActivity> NewActivity = MakeShared<FBuildActivity>();
		NewActivity->Name = Name;
		NewActivity->Platform = Platform;
		NewActivity->CommitIdentifier = CommitIdentifier;
		NewActivity->Transfer = Transfer;
		BuildActivities.Add(NewActivity);
	}

	enum class EAggregateProgress
	{
		NoProgress,
		Indeterminate,
		InProgress
	};

	// Reports the combined progress of ongoing transfers. OutPercent receives the averaged
	// progress (0..100) and is only meaningful when the result is InProgress.
	UE_API EAggregateProgress GetAggregateProgress(float& OutPercent) const;

	// Number of transfers currently in the Failed state.
	UE_API int32 GetFailedTransferCount() const;

private:
	friend class SBuildActivityTableRow;

	TSharedRef<ITableRow> GenerateBuildActivityRow(TSharedPtr<FBuildActivity> InItem, const TSharedRef<STableViewBase>& InOwningTable);
	TSharedRef<SWidget> GetGridPanel();
	void OnItemDoubleClicked(TSharedPtr<FBuildActivity> Item);
	TSharedPtr<SWidget> OnGetBuildActivityContextMenuContent();

	bool CanCancelBuildActivity() const;
	void CancelBuildActivity() const;
	bool CanRetryBuildActivity() const;
	void RetryBuildActivity();
	void CopyNameForBuildActivity() const;
	void CopyCommitForBuildActivity() const;
	void CopyDestinationForBuildActivity() const;
	void OpenDestinationForBuildActivity();
	static void OpenDestinationForBuildActivity(TSharedPtr<UE::Zen::Build::FBuildServiceInstance> ServiceInstance, TSharedPtr<FBuildActivity> Item);
	bool CanClearBuildActivity() const;
	void ClearBuildActivity();
	bool CanViewLogForBuildActivity() const;
	void ViewLogForBuildActivity() const;
	void ClearAllCompleted();

	TSharedPtr<SListView<TSharedPtr<SBuildActivity::FBuildActivity>>> BuildActivityListView;
	TArray<TSharedPtr<SBuildActivity::FBuildActivity>> BuildActivities;

	SVerticalBox::FSlot* GridSlot = nullptr;
	TAttribute<TSharedPtr<UE::Zen::FZenServiceInstance>> ZenServiceInstance;
	TAttribute<TSharedPtr<UE::Zen::Build::FBuildServiceInstance>> BuildServiceInstance;
};

typedef TSharedPtr<SBuildActivity::FBuildActivity> FBuildActivityPtr;

class SBuildActivityTableRow : public SMultiColumnTableRow<FBuildActivityPtr>
{
public:
	SLATE_BEGIN_ARGS(SBuildActivityTableRow) { }
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs,
		const TSharedRef<STableViewBase>& InOwnerTableView,
		const FBuildActivityPtr InBuildActivity,
		TSharedPtr<UE::Zen::Build::FBuildServiceInstance> InBuildServiceInstance);
	virtual TSharedRef<SWidget> GenerateWidgetForColumn(const FName& ColumnName) override;
	const FSlateBrush* GetBorder() const override;
	FReply OnBrowseClicked();

private:
	FBuildActivityPtr BuildActivity;
	TSharedPtr<UE::Zen::Build::FBuildServiceInstance> BuildServiceInstance;
};

#undef UE_API
