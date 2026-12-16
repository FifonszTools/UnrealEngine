// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/Platform.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "HAL/PlatformTime.h"
#include "Input/Events.h"
#include "InputCoreTypes.h"
#include "ISourceControlModule.h"
#include "Layout/Children.h"
#include "Misc/AutomationTest.h"
#include "Misc/Paths.h"
#include "SourceControlSubmitOverride.h"
#include "SSourceControlChangelists.h"
#include "SSourceControlCommon.h"
#include "Tests/FakeSourceControlProvider.h"
#include "Widgets/Views/STreeView.h"

namespace UE::SourceControlWindows::Tests::ChangelistsSubmit
{
	using FChangelistTreeView = STreeView<FChangelistTreeItemPtr>;

	static void FindChangelistTreeViews(const TSharedRef<SWidget>& Widget, TArray<TSharedRef<FChangelistTreeView>>& OutViews)
	{
		if (&Widget->GetWidgetClass() == &FChangelistTreeView::StaticWidgetClass())
		{
			OutViews.Add(StaticCastSharedRef<FChangelistTreeView>(Widget));
		}
		if (FChildren* Children = Widget->GetAllChildren())
		{
			for (int32 Index = 0; Index < Children->Num(); ++Index)
			{
				FindChangelistTreeViews(Children->GetChildAt(Index), OutViews);
			}
		}
	}

	static void TickWidget(const TSharedRef<SWidget>& Widget, int32 NumTicks)
	{
		for (int32 Index = 0; Index < NumTicks; ++Index)
		{
			Widget->Tick(FGeometry(), FPlatformTime::Seconds(), 0.033f);
		}
	}

	static bool SelectChangelist(const TSharedRef<SWidget>& Widget, const FString& Identifier)
	{
		TArray<TSharedRef<FChangelistTreeView>> TreeViews;
		FindChangelistTreeViews(Widget, TreeViews);
		for (const TSharedRef<FChangelistTreeView>& TreeView : TreeViews)
		{
			for (const FChangelistTreeItemPtr& Item : TreeView->GetRootItems())
			{
				if (Item.IsValid() && Item->GetTreeItemType() == IChangelistTreeItem::Changelist
					&& StaticCastSharedPtr<FChangelistTreeItem>(Item)->ChangelistState->GetChangelist()->GetIdentifier() == Identifier)
				{
					TreeView->SetSelection(Item, ESelectInfo::Direct);
					TickWidget(Widget, 1);
					return true;
				}
			}
		}
		return false;
	}

	static TSharedRef<SWidget> OpenViewChangesAfterInitialRefresh()
	{
		constexpr int32 NumTicksToFinishInitialRefresh = 3;
		const TSharedRef<SWidget> Widget = SNew(SSourceControlChangelistsWidget);
		TickWidget(Widget, NumTicksToFinishInitialRefresh);
		return Widget;
	}

	static void AddChangelistWithOneFile(UE::SourceControl::Testing::FScopedFakeSourceControl& SourceControl, const FString& Identifier)
	{
		UE::SourceControl::Testing::FFakeChangelistData Changelist;
		Changelist.Identifier = Identifier;
		Changelist.Description = TEXT("Description written in the editor");
		Changelist.Files = { FPaths::ConvertRelativePathToFull(FPaths::EngineContentDir() / TEXT("EngineMaterials/DefaultMaterial.uasset")) };
		SourceControl.GetFake().AddChangelist(MoveTemp(Changelist));
	}

	// Enter, double-click and the context menu all call OnSubmitChangelist.
	static void SubmitSelectedChangelist(const TSharedRef<SWidget>& Widget)
	{
		const FKeyEvent Enter(EKeys::Enter, FModifierKeysState(), 0, false, 0, 0);
		Widget->OnKeyDown(FGeometry(), Enter);
	}

	struct FScopedSubmitOverrideRecorder
	{
		int32 NumCalls = 0;
		FString LastDescription;

		FScopedSubmitOverrideRecorder()
			: Overrides(ISourceControlModule::GetSubmitOverrides())
			, PreviousSubmitOverride(Overrides.SubmitOverrideDelegate)
			, PreviousCanSubmitOverride(Overrides.CanSubmitOverrideDelegate)
		{
			Overrides.CanSubmitOverrideDelegate.BindLambda([](const SSubmitOverrideParameters&, FText*) { return FSubmitOverrideReply::Handled; });
			Overrides.SubmitOverrideDelegate.BindLambda([this](const SSubmitOverrideParameters& InParameters)
			{
				++NumCalls;
				LastDescription = InParameters.Description;
				return FSubmitOverrideReply::Handled;
			});
		}

		~FScopedSubmitOverrideRecorder()
		{
			Overrides.SubmitOverrideDelegate = PreviousSubmitOverride;
			Overrides.CanSubmitOverrideDelegate = PreviousCanSubmitOverride;
		}

	private:
		FSourceControlSubmitOverrides& Overrides;
		const FSubmitOverrideDelegate PreviousSubmitOverride;
		const FCanSubmitOverrideDelegate PreviousCanSubmitOverride;
	};
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSourceControlChangelistsSubmitDescriptionTest,
	"Editor.SourceControl.Changelists.Submit.UsesTheChangelistDescriptionFromTheServer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSourceControlChangelistsSubmitDescriptionTest::RunTest(const FString& Parameters)
{
	using namespace UE::SourceControl::Testing;
	using namespace UE::SourceControlWindows::Tests::ChangelistsSubmit;

	const FString ChangelistId = TEXT("4242");
	const FString ServerDescription = TEXT("Description rewritten outside the editor\n#rb none");

	FScopedFakeSourceControl SourceControl;
	AddChangelistWithOneFile(SourceControl, ChangelistId);
	FScopedSubmitOverrideRecorder SubmitOverride;

	const TSharedRef<SWidget> Widget = OpenViewChangesAfterInitialRefresh();
	if (!TestTrue(TEXT("The changelist is listed in View Changes"), SelectChangelist(Widget, ChangelistId)))
	{
		return false;
	}

	SourceControl.GetFake().SetServerChangelistDescription(ChangelistId, ServerDescription);
	SubmitSelectedChangelist(Widget);

	TestEqual(TEXT("The submit override was invoked once"), SubmitOverride.NumCalls, 1);
	TestEqual(TEXT("The submit override gets the changelist's description from the server"), SubmitOverride.LastDescription, ServerDescription);

	FFakeSourceControlProvider& Fake = SourceControl.GetFake();
	TestTrue(TEXT("The refresh before submit requested files states"), Fake.bLastChangelistsUpdateRequestedFiles);
	TestTrue(TEXT("The refresh before submit requested shelved files states"), Fake.bLastChangelistsUpdateRequestedShelvedFiles);
	const FSourceControlChangelistRef SubmittedChangelist = MakeShared<FFakeSourceControlChangelist, ESPMode::ThreadSafe>(ChangelistId);
	const FSourceControlChangelistStatePtr StateAfterSubmit = ISourceControlModule::Get().GetProvider().GetState(SubmittedChangelist, EStateCacheUsage::Use);
	TestTrue(TEXT("The changelist keeps its file after the refresh before submit"), StateAfterSubmit.IsValid() && StateAfterSubmit->GetFilesStatesNum() == 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSourceControlChangelistsSubmitRemovedChangelistTest,
	"Editor.SourceControl.Changelists.Submit.StopsWhenTheChangelistIsGoneFromTheServer",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSourceControlChangelistsSubmitRemovedChangelistTest::RunTest(const FString& Parameters)
{
	using namespace UE::SourceControl::Testing;
	using namespace UE::SourceControlWindows::Tests::ChangelistsSubmit;

	const FString ChangelistId = TEXT("4243");

	FScopedFakeSourceControl SourceControl;
	AddChangelistWithOneFile(SourceControl, ChangelistId);
	FScopedSubmitOverrideRecorder SubmitOverride;

	const TSharedRef<SWidget> Widget = OpenViewChangesAfterInitialRefresh();
	if (!TestTrue(TEXT("The changelist is listed in View Changes"), SelectChangelist(Widget, ChangelistId)))
	{
		return false;
	}

	SourceControl.GetFake().RemoveServerChangelist(ChangelistId);
	SubmitSelectedChangelist(Widget);

	TestEqual(TEXT("The submit override isn't invoked for a changelist that no longer exists"), SubmitOverride.NumCalls, 0);
	TestFalse(TEXT("View Changes no longer lists the changelist"), SelectChangelist(Widget, ChangelistId));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
