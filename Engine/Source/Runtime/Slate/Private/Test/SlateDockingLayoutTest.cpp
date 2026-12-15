// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/AnyOf.h"
#include "Algo/Count.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "SlateDockingTestHelpers.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/SWindow.h"

// Tests for restoring docking layouts from JSON (Framework/Docking): saved layouts with invalid content
// (sidebar tab without location, top-level node that is not an area) used to fail a check, and are now repaired or skipped.

namespace UE::Slate::Test::DockingLayout
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter;

	/** Builds the JSON of a layout with a primary area holding one stack with one opened tab. */
	TSharedRef<FJsonObject> MakeLayoutJson(TSharedPtr<FJsonObject>& OutStack, TSharedPtr<FJsonObject>& OutTab)
	{
		TSharedRef<FTabManager::FLayout> Layout = FTabManager::NewLayout(TEXT("SlateDockingLayoutTest_Layout"))
			->AddArea
			(
				FTabManager::NewPrimaryArea()
				->Split
				(
					FTabManager::NewStack()
					->AddTab(TEXT("SlateDockingLayoutTest_Tab"), ETabState::OpenedTab)
				)
			);

		TSharedRef<FJsonObject> Json = Layout->ToJson();
		const TSharedPtr<FJsonObject> Area = Json->GetArrayField(TEXT("Areas"))[0]->AsObject();
		OutStack = Area->GetArrayField(TEXT("nodes"))[0]->AsObject();
		OutTab = OutStack->GetArrayField(TEXT("Tabs"))[0]->AsObject();
		return Json;
	}

	bool HasTab(const TSharedRef<FTabManager::FLayoutNode>& Node, const FName TabId, const ETabState::Type TabState)
	{
		if (const TSharedPtr<FTabManager::FStack> Stack = Node->AsStack())
		{
			return Stack->GetTabs().ContainsByPredicate([TabId, TabState](const FTabManager::FTab& Tab)
			{
				return Tab.TabId.TabType == TabId && Tab.TabState == TabState;
			});
		}
		const TSharedPtr<FTabManager::FSplitter> Splitter = Node->AsSplitter();
		return Splitter.IsValid() && Algo::AnyOf(Splitter->GetChildNodes(), [TabId, TabState](const TSharedRef<FTabManager::FLayoutNode>& ChildNode)
		{
			return HasTab(ChildNode, TabId, TabState);
		});
	}

	int32 CountAreasWithTab(const FTabManager::FLayout& Layout, const FName TabId, const ETabState::Type TabState)
	{
		return static_cast<int32>(Algo::CountIf(Layout.GetAreas(), [TabId, TabState](const TSharedRef<FTabManager::FArea>& Area)
		{
			return HasTab(Area, TabId, TabState);
		}));
	}
}

// Restoring a layout tab saved as "SidebarTab" without a valid sidebar location failed a check() in FStack::AddTab.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateDockingLayoutSidebarTabWithoutLocationTest, "Slate.Docking.Layout.SidebarTabWithoutLocation", UE::Slate::Test::DockingLayout::TestFlags)
bool FSlateDockingLayoutSidebarTabWithoutLocationTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::DockingLayout;

	TSharedPtr<FJsonObject> Stack;
	TSharedPtr<FJsonObject> Tab;
	TSharedRef<FJsonObject> Json = MakeLayoutJson(Stack, Tab);
	Tab->SetStringField(TEXT("TabState"), TEXT("SidebarTab"));
	Tab->RemoveField(TEXT("SidebarLocation"));

	AddExpectedMessage(TEXT("is saved as a sidebar tab without a valid sidebar location"), EAutomationExpectedMessageFlags::Contains, 1);
	TSharedPtr<FTabManager::FLayout> Layout = FTabManager::FLayout::NewFromJson(Json);
	if (!TestTrue(TEXT("The layout was parsed"), Layout.IsValid()))
	{
		return false;
	}

	TSharedPtr<FJsonObject> RoundTripStack;
	TSharedPtr<FJsonObject> RoundTripTab;
	{
		TSharedRef<FJsonObject> RoundTrip = Layout->ToJson();
		const TSharedPtr<FJsonObject> Area = RoundTrip->GetArrayField(TEXT("Areas"))[0]->AsObject();
		RoundTripStack = Area->GetArrayField(TEXT("nodes"))[0]->AsObject();
		RoundTripTab = RoundTripStack->GetArrayField(TEXT("Tabs"))[0]->AsObject();
	}
	TestEqual(TEXT("The tab is restored as an opened tab"), RoundTripTab->GetStringField(TEXT("TabState")), FString(TEXT("OpenedTab")));
	return true;
}

// FLayout::NewFromJson static-cast every top-level node to FArea without checking its type.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateDockingLayoutNonAreaTopLevelNodeTest, "Slate.Docking.Layout.NonAreaTopLevelNodeIsIgnored", UE::Slate::Test::DockingLayout::TestFlags)
bool FSlateDockingLayoutNonAreaTopLevelNodeTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::DockingLayout;

	TSharedPtr<FJsonObject> Stack;
	TSharedPtr<FJsonObject> Tab;
	TSharedRef<FJsonObject> Json = MakeLayoutJson(Stack, Tab);

	// Replace the top-level area with its stack.
	TArray<TSharedPtr<FJsonValue>> Areas;
	Areas.Add(MakeShared<FJsonValueObject>(Stack));
	Json->SetArrayField(TEXT("Areas"), Areas);

	AddExpectedMessage(TEXT("is not an area and will be ignored"), EAutomationExpectedMessageFlags::Contains, 1);
	TSharedPtr<FTabManager::FLayout> Layout = FTabManager::FLayout::NewFromJson(Json);
	if (!TestTrue(TEXT("The layout was parsed"), Layout.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("The non-area top-level node is not stored as an area"), Layout->GetAreas().Num(), 0);
	return true;
}

// A floating area whose tab is refused by its spawner during the restore is kept as invalid, and invoking the tab once the spawner accepts it
// reopens that area instead of adding a new one.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateDockingLayoutInvalidAreaRefusedTabTest, "Slate.Docking.Layout.InvalidAreaReopenedForRefusedTab", UE::Slate::Test::DockingLayout::TestFlags)
bool FSlateDockingLayoutInvalidAreaRefusedTabTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::DockingLayout;
	using namespace UE::Slate::Test::DockingHelpers;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not initialized."));
		return true;
	}

	const FName PrimaryTabId("SlateDockingLayoutTest_PrimaryTab");
	const FName FloatingTabId("SlateDockingLayoutTest_FloatingTab");
	const FName ClosedTabId("SlateDockingLayoutTest_ClosedTab");
	bool bCanSpawnFloatingTab = false;
	FTestDockingLayout Docking({ PrimaryTabId });
	Docking.TabManager->RegisterTabSpawner(FloatingTabId,
		FOnSpawnTab::CreateLambda([](const FSpawnTabArgs&)
		{
			return SNew(SDockTab).TabRole(ETabRole::PanelTab);
		}),
		FCanSpawnTab::CreateLambda([&bCanSpawnFloatingTab](const FSpawnTabArgs&)
		{
			return bCanSpawnFloatingTab;
		}));

	// The layout saved by a session that ended with the tab open in its own window.
	const TSharedRef<FTabManager::FLayout> SavedLayout = FTabManager::NewLayout("SlateDockingLayoutTest_RefusedTabLayout")
		->AddArea(FTabManager::NewPrimaryArea()->Split(FTabManager::NewStack()->AddTab(PrimaryTabId, ETabState::OpenedTab)))
		->AddArea(FTabManager::NewArea(400.0f, 300.0f)->SetWindow(FVector2D(100.0f, 100.0f), false)
			->Split(FTabManager::NewStack()->AddTab(FloatingTabId, ETabState::OpenedTab)->AddTab(ClosedTabId, ETabState::ClosedTab)));
	Docking.RestoredContent = Docking.TabManager->RestoreFrom(SavedLayout, TSharedPtr<SWindow>(), false, EOutputCanBeNullptr::IfNoOpenTabValid);
	if (!TestTrue(TEXT("The layout was restored"), Docking.RestoredContent.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("Areas holding the tab as invalid after the restore"), CountAreasWithTab(*Docking.TabManager->PersistLayout(), FloatingTabId, ETabState::InvalidTab), 1);

	bCanSpawnFloatingTab = true;
	if (!TestTrue(TEXT("The tab is invoked once its spawner accepts it"), Docking.TabManager->TryInvokeTab(FTabId(FloatingTabId)).IsValid()))
	{
		return false;
	}
	const TSharedRef<FTabManager::FLayout> LayoutAfterInvoke = Docking.TabManager->PersistLayout();
	TestEqual(TEXT("Areas in the layout after the invoke"), LayoutAfterInvoke->GetAreas().Num(), SavedLayout->GetAreas().Num());
	TestEqual(TEXT("Areas holding the tab as open after the invoke"), CountAreasWithTab(*LayoutAfterInvoke, FloatingTabId, ETabState::OpenedTab), 1);
	TestEqual(TEXT("Areas holding the tab as invalid after the invoke"), CountAreasWithTab(*LayoutAfterInvoke, FloatingTabId, ETabState::InvalidTab), 0);
	// Only the saved area holds the closed tab, so it is still in the layout only if that area was reused.
	TestEqual(TEXT("Areas holding the closed tab after the invoke"), CountAreasWithTab(*LayoutAfterInvoke, ClosedTabId, ETabState::ClosedTab), 1);
	return true;
}

// A floating area whose tab has no spawner during the restore is kept as invalid, and invoking the tab once its spawner is registered reopens
// that area instead of adding a new one.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateDockingLayoutInvalidAreaLateRegisteredTabTest, "Slate.Docking.Layout.InvalidAreaReopenedForLateRegisteredTab", UE::Slate::Test::DockingLayout::TestFlags)
bool FSlateDockingLayoutInvalidAreaLateRegisteredTabTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::DockingLayout;
	using namespace UE::Slate::Test::DockingHelpers;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not initialized."));
		return true;
	}

	const FName PrimaryTabId("SlateDockingLayoutTest_PrimaryTab");
	const FName FloatingTabId("SlateDockingLayoutTest_FloatingTab");
	const FName ClosedTabId("SlateDockingLayoutTest_ClosedTab");
	FTestDockingLayout Docking({ PrimaryTabId });

	// The layout saved by a session that ended with the tab open in its own window.
	const TSharedRef<FTabManager::FLayout> SavedLayout = FTabManager::NewLayout("SlateDockingLayoutTest_LateRegisteredTabLayout")
		->AddArea(FTabManager::NewPrimaryArea()->Split(FTabManager::NewStack()->AddTab(PrimaryTabId, ETabState::OpenedTab)))
		->AddArea(FTabManager::NewArea(400.0f, 300.0f)->SetWindow(FVector2D(100.0f, 100.0f), false)
			->Split(FTabManager::NewStack()->AddTab(FloatingTabId, ETabState::OpenedTab)->AddTab(ClosedTabId, ETabState::ClosedTab)));
	Docking.RestoredContent = Docking.TabManager->RestoreFrom(SavedLayout, TSharedPtr<SWindow>(), false, EOutputCanBeNullptr::IfNoOpenTabValid);
	if (!TestTrue(TEXT("The layout was restored"), Docking.RestoredContent.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("Areas holding the tab as invalid after the restore"), CountAreasWithTab(*Docking.TabManager->PersistLayout(), FloatingTabId, ETabState::InvalidTab), 1);

	Docking.TabManager->RegisterTabSpawner(FloatingTabId, FOnSpawnTab::CreateLambda([](const FSpawnTabArgs&)
	{
		return SNew(SDockTab).TabRole(ETabRole::PanelTab);
	}));
	if (!TestTrue(TEXT("The tab is invoked once its spawner is registered"), Docking.TabManager->TryInvokeTab(FTabId(FloatingTabId)).IsValid()))
	{
		return false;
	}
	const TSharedRef<FTabManager::FLayout> LayoutAfterInvoke = Docking.TabManager->PersistLayout();
	TestEqual(TEXT("Areas in the layout after the invoke"), LayoutAfterInvoke->GetAreas().Num(), SavedLayout->GetAreas().Num());
	TestEqual(TEXT("Areas holding the tab as open after the invoke"), CountAreasWithTab(*LayoutAfterInvoke, FloatingTabId, ETabState::OpenedTab), 1);
	TestEqual(TEXT("Areas holding the tab as invalid after the invoke"), CountAreasWithTab(*LayoutAfterInvoke, FloatingTabId, ETabState::InvalidTab), 0);
	// Only the saved area holds the closed tab, so it is still in the layout only if that area was reused.
	TestEqual(TEXT("Areas holding the closed tab after the invoke"), CountAreasWithTab(*LayoutAfterInvoke, ClosedTabId, ETabState::ClosedTab), 1);
	return true;
}

// A floating area whose two tabs are refused by their spawners during the restore is kept as invalid. Invoking one tab once its spawner accepts it
// reopens the area with the other tab still open, so that tab is retried on the next restore and reopens in that area when it is invoked.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateDockingLayoutInvalidAreaOtherTabsTest, "Slate.Docking.Layout.InvalidAreaReopenedWithItsOtherTabsOpen", UE::Slate::Test::DockingLayout::TestFlags)
bool FSlateDockingLayoutInvalidAreaOtherTabsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::DockingLayout;
	using namespace UE::Slate::Test::DockingHelpers;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not initialized."));
		return true;
	}

	const FName PrimaryTabId("SlateDockingLayoutTest_PrimaryTab");
	const FName InvokedTabId("SlateDockingLayoutTest_InvokedTab");
	const FName OtherTabId("SlateDockingLayoutTest_OtherTab");
	bool bCanSpawnInvokedTab = false;
	bool bCanSpawnOtherTab = false;
	FTestDockingLayout Docking({ PrimaryTabId });
	Docking.TabManager->RegisterTabSpawner(InvokedTabId,
		FOnSpawnTab::CreateLambda([](const FSpawnTabArgs&)
		{
			return SNew(SDockTab).TabRole(ETabRole::PanelTab);
		}),
		FCanSpawnTab::CreateLambda([&bCanSpawnInvokedTab](const FSpawnTabArgs&)
		{
			return bCanSpawnInvokedTab;
		}));
	Docking.TabManager->RegisterTabSpawner(OtherTabId,
		FOnSpawnTab::CreateLambda([](const FSpawnTabArgs&)
		{
			return SNew(SDockTab).TabRole(ETabRole::PanelTab);
		}),
		FCanSpawnTab::CreateLambda([&bCanSpawnOtherTab](const FSpawnTabArgs&)
		{
			return bCanSpawnOtherTab;
		}));

	// The layout saved by a session that ended with both tabs open in their own window.
	const TSharedRef<FTabManager::FLayout> SavedLayout = FTabManager::NewLayout("SlateDockingLayoutTest_OtherTabsLayout")
		->AddArea(FTabManager::NewPrimaryArea()->Split(FTabManager::NewStack()->AddTab(PrimaryTabId, ETabState::OpenedTab)))
		->AddArea(FTabManager::NewArea(400.0f, 300.0f)->SetWindow(FVector2D(100.0f, 100.0f), false)
			->Split(FTabManager::NewStack()->AddTab(InvokedTabId, ETabState::OpenedTab)->AddTab(OtherTabId, ETabState::OpenedTab)));
	Docking.RestoredContent = Docking.TabManager->RestoreFrom(SavedLayout, TSharedPtr<SWindow>(), false, EOutputCanBeNullptr::IfNoOpenTabValid);
	if (!TestTrue(TEXT("The layout was restored"), Docking.RestoredContent.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("Areas holding the other tab as invalid after the restore"), CountAreasWithTab(*Docking.TabManager->PersistLayout(), OtherTabId, ETabState::InvalidTab), 1);

	bCanSpawnInvokedTab = true;
	if (!TestTrue(TEXT("The tab is invoked once its spawner accepts it"), Docking.TabManager->TryInvokeTab(FTabId(InvokedTabId)).IsValid()))
	{
		return false;
	}
	const TSharedRef<FTabManager::FLayout> LayoutAfterInvoke = Docking.TabManager->PersistLayout();
	TestEqual(TEXT("Areas in the layout after the invoke"), LayoutAfterInvoke->GetAreas().Num(), SavedLayout->GetAreas().Num());
	TestEqual(TEXT("Areas holding the other tab as open after the invoke"), CountAreasWithTab(*LayoutAfterInvoke, OtherTabId, ETabState::OpenedTab), 1);
	TestEqual(TEXT("Areas holding the other tab as closed after the invoke"), CountAreasWithTab(*LayoutAfterInvoke, OtherTabId, ETabState::ClosedTab), 0);

	bCanSpawnOtherTab = true;
	if (!TestTrue(TEXT("The other tab is invoked once its spawner accepts it"), Docking.TabManager->TryInvokeTab(FTabId(OtherTabId)).IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("Areas in the layout after invoking the other tab"), Docking.TabManager->PersistLayout()->GetAreas().Num(), SavedLayout->GetAreas().Num());
	return true;
}

// A floating area whose tab is refused by its spawner during the restore stays invalid when the tab is invoked while the spawner still refuses it,
// rather than reopening as an empty window.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateDockingLayoutInvalidAreaStillRefusedTabTest, "Slate.Docking.Layout.InvalidAreaNotReopenedWhileTabIsRefused", UE::Slate::Test::DockingLayout::TestFlags)
bool FSlateDockingLayoutInvalidAreaStillRefusedTabTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::DockingLayout;
	using namespace UE::Slate::Test::DockingHelpers;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not initialized."));
		return true;
	}

	const FName PrimaryTabId("SlateDockingLayoutTest_PrimaryTab");
	const FName FloatingTabId("SlateDockingLayoutTest_FloatingTab");
	FTestDockingLayout Docking({ PrimaryTabId });
	Docking.TabManager->RegisterTabSpawner(FloatingTabId,
		FOnSpawnTab::CreateLambda([](const FSpawnTabArgs&)
		{
			return SNew(SDockTab).TabRole(ETabRole::PanelTab);
		}),
		FCanSpawnTab::CreateLambda([](const FSpawnTabArgs&)
		{
			return false;
		}));

	// The layout saved by a session that ended with the tab open in its own window.
	const TSharedRef<FTabManager::FLayout> SavedLayout = FTabManager::NewLayout("SlateDockingLayoutTest_StillRefusedTabLayout")
		->AddArea(FTabManager::NewPrimaryArea()->Split(FTabManager::NewStack()->AddTab(PrimaryTabId, ETabState::OpenedTab)))
		->AddArea(FTabManager::NewArea(400.0f, 300.0f)->SetWindow(FVector2D(100.0f, 100.0f), false)
			->Split(FTabManager::NewStack()->AddTab(FloatingTabId, ETabState::OpenedTab)));
	Docking.RestoredContent = Docking.TabManager->RestoreFrom(SavedLayout, TSharedPtr<SWindow>(), false, EOutputCanBeNullptr::IfNoOpenTabValid);
	if (!TestTrue(TEXT("The layout was restored"), Docking.RestoredContent.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("Areas holding the tab as invalid after the restore"), CountAreasWithTab(*Docking.TabManager->PersistLayout(), FloatingTabId, ETabState::InvalidTab), 1);

	TestFalse(TEXT("The tab is invoked while its spawner refuses it"), Docking.TabManager->TryInvokeTab(FTabId(FloatingTabId)).IsValid());
	TestEqual(TEXT("Areas holding the tab as invalid after the invoke"), CountAreasWithTab(*Docking.TabManager->PersistLayout(), FloatingTabId, ETabState::InvalidTab), 1);
	return true;
}

// A primary area whose tab is refused during the restore is kept as invalid, but it has no window of its own to reopen in. Invoking the tab once its
// spawner accepts it opens the tab in a new floating area and leaves the primary area invalid.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateDockingLayoutInvalidPrimaryAreaTest, "Slate.Docking.Layout.InvalidPrimaryAreaNotReopened", UE::Slate::Test::DockingLayout::TestFlags)
bool FSlateDockingLayoutInvalidPrimaryAreaTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::DockingLayout;
	using namespace UE::Slate::Test::DockingHelpers;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not initialized."));
		return true;
	}

	const FName RefusedTabId("SlateDockingLayoutTest_RefusedTab");
	bool bCanSpawnRefusedTab = false;
	FTestDockingLayout Docking({});
	Docking.TabManager->RegisterTabSpawner(RefusedTabId,
		FOnSpawnTab::CreateLambda([](const FSpawnTabArgs&)
		{
			return SNew(SDockTab).TabRole(ETabRole::PanelTab);
		}),
		FCanSpawnTab::CreateLambda([&bCanSpawnRefusedTab](const FSpawnTabArgs&)
		{
			return bCanSpawnRefusedTab;
		}));

	// The layout saved by a session that ended with the tab open in the primary area.
	const TSharedRef<FTabManager::FLayout> SavedLayout = FTabManager::NewLayout("SlateDockingLayoutTest_InvalidPrimaryAreaLayout")
		->AddArea(FTabManager::NewPrimaryArea()->Split(FTabManager::NewStack()->AddTab(RefusedTabId, ETabState::OpenedTab)));
	AddExpectedMessage(TEXT("Primary area was not valid"), EAutomationExpectedMessageFlags::Contains, 1);
	Docking.RestoredContent = Docking.TabManager->RestoreFrom(SavedLayout, TSharedPtr<SWindow>(), false, EOutputCanBeNullptr::IfNoOpenTabValid);
	TestFalse(TEXT("The primary area was restored"), Docking.RestoredContent.IsValid());
	TestEqual(TEXT("Areas holding the tab as invalid after the restore"), CountAreasWithTab(*Docking.TabManager->PersistLayout(), RefusedTabId, ETabState::InvalidTab), 1);

	bCanSpawnRefusedTab = true;
	const TSharedPtr<SDockTab> RefusedTab = Docking.TabManager->TryInvokeTab(FTabId(RefusedTabId));
	if (!TestTrue(TEXT("The tab is invoked once its spawner accepts it"), RefusedTab.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("The tab is in a window"), RefusedTab->GetParentWindow().IsValid());
	TestEqual(TEXT("Areas holding the tab as invalid after the invoke"), CountAreasWithTab(*Docking.TabManager->PersistLayout(), RefusedTabId, ETabState::InvalidTab), 1);
	return true;
}

// A tab reopened from an invalid floating area is spawned with the window the area is restored in.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateDockingLayoutInvalidAreaTabWindowTest, "Slate.Docking.Layout.InvalidAreaTabSpawnedWithItsWindow", UE::Slate::Test::DockingLayout::TestFlags)
bool FSlateDockingLayoutInvalidAreaTabWindowTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::DockingLayout;
	using namespace UE::Slate::Test::DockingHelpers;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not initialized."));
		return true;
	}

	const FName PrimaryTabId("SlateDockingLayoutTest_PrimaryTab");
	const FName FloatingTabId("SlateDockingLayoutTest_FloatingTab");
	bool bCanSpawnFloatingTab = false;
	TSharedPtr<SWindow> SpawnOwnerWindow;
	FTestDockingLayout Docking({ PrimaryTabId });
	Docking.TabManager->RegisterTabSpawner(FloatingTabId,
		FOnSpawnTab::CreateLambda([&SpawnOwnerWindow](const FSpawnTabArgs& Args)
		{
			SpawnOwnerWindow = Args.GetOwnerWindow();
			return SNew(SDockTab).TabRole(ETabRole::PanelTab);
		}),
		FCanSpawnTab::CreateLambda([&bCanSpawnFloatingTab](const FSpawnTabArgs&)
		{
			return bCanSpawnFloatingTab;
		}));

	// The layout saved by a session that ended with the tab open in its own window.
	const TSharedRef<FTabManager::FLayout> SavedLayout = FTabManager::NewLayout("SlateDockingLayoutTest_InvalidAreaWindowLayout")
		->AddArea(FTabManager::NewPrimaryArea()->Split(FTabManager::NewStack()->AddTab(PrimaryTabId, ETabState::OpenedTab)))
		->AddArea(FTabManager::NewArea(400.0f, 300.0f)->SetWindow(FVector2D(100.0f, 100.0f), false)
			->Split(FTabManager::NewStack()->AddTab(FloatingTabId, ETabState::OpenedTab)));
	Docking.RestoredContent = Docking.TabManager->RestoreFrom(SavedLayout, TSharedPtr<SWindow>(), false, EOutputCanBeNullptr::IfNoOpenTabValid);
	if (!TestTrue(TEXT("The layout was restored"), Docking.RestoredContent.IsValid()))
	{
		return false;
	}

	bCanSpawnFloatingTab = true;
	const TSharedPtr<SDockTab> FloatingTab = Docking.TabManager->TryInvokeTab(FTabId(FloatingTabId));
	if (!TestTrue(TEXT("The tab is invoked once its spawner accepts it"), FloatingTab.IsValid())
		|| !TestTrue(TEXT("The tab is in a window"), FloatingTab->GetParentWindow().IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("The spawner got the window the tab is in"), SpawnOwnerWindow == FloatingTab->GetParentWindow());
	return true;
}

// A tab reopened from a collapsed floating area is spawned with the window the area is restored in.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateDockingLayoutCollapsedAreaTabWindowTest, "Slate.Docking.Layout.CollapsedAreaTabSpawnedWithItsWindow", UE::Slate::Test::DockingLayout::TestFlags)
bool FSlateDockingLayoutCollapsedAreaTabWindowTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::DockingLayout;
	using namespace UE::Slate::Test::DockingHelpers;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not initialized."));
		return true;
	}

	const FName PrimaryTabId("SlateDockingLayoutTest_PrimaryTab");
	const FName FloatingTabId("SlateDockingLayoutTest_FloatingTab");
	TSharedPtr<SWindow> SpawnOwnerWindow;
	FTestDockingLayout Docking({ PrimaryTabId });
	Docking.TabManager->RegisterTabSpawner(FloatingTabId, FOnSpawnTab::CreateLambda([&SpawnOwnerWindow](const FSpawnTabArgs& Args)
	{
		SpawnOwnerWindow = Args.GetOwnerWindow();
		return SNew(SDockTab).TabRole(ETabRole::PanelTab);
	}));

	// The layout saved by a session that ended after the tab's window was closed.
	const TSharedRef<FTabManager::FLayout> SavedLayout = FTabManager::NewLayout("SlateDockingLayoutTest_CollapsedAreaWindowLayout")
		->AddArea(FTabManager::NewPrimaryArea()->Split(FTabManager::NewStack()->AddTab(PrimaryTabId, ETabState::OpenedTab)))
		->AddArea(FTabManager::NewArea(400.0f, 300.0f)->SetWindow(FVector2D(100.0f, 100.0f), false)
			->Split(FTabManager::NewStack()->AddTab(FloatingTabId, ETabState::ClosedTab)));
	Docking.RestoredContent = Docking.TabManager->RestoreFrom(SavedLayout, TSharedPtr<SWindow>());
	if (!TestTrue(TEXT("The layout was restored"), Docking.RestoredContent.IsValid()))
	{
		return false;
	}

	const TSharedPtr<SDockTab> FloatingTab = Docking.TabManager->TryInvokeTab(FTabId(FloatingTabId));
	if (!TestTrue(TEXT("The tab is invoked"), FloatingTab.IsValid())
		|| !TestTrue(TEXT("The tab is in a window"), FloatingTab->GetParentWindow().IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("The spawner got the window the tab is in"), SpawnOwnerWindow == FloatingTab->GetParentWindow());
	return true;
}

// A closed tab reopened in a live floating area is spawned with that area's window.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateDockingLayoutLiveAreaTabWindowTest, "Slate.Docking.Layout.LiveAreaTabSpawnedWithItsWindow", UE::Slate::Test::DockingLayout::TestFlags)
bool FSlateDockingLayoutLiveAreaTabWindowTest::RunTest(const FString& Parameters)
{
	using namespace UE::Slate::Test::DockingLayout;
	using namespace UE::Slate::Test::DockingHelpers;

	if (!FSlateApplication::IsInitialized())
	{
		AddInfo(TEXT("Slate is not initialized."));
		return true;
	}

	const FName PrimaryTabId("SlateDockingLayoutTest_PrimaryTab");
	const FName OpenedTabId("SlateDockingLayoutTest_OpenedTab");
	const FName ReopenedTabId("SlateDockingLayoutTest_ReopenedTab");
	TSharedPtr<SWindow> SpawnOwnerWindow;
	FTestDockingLayout Docking({ PrimaryTabId, OpenedTabId });
	Docking.TabManager->RegisterTabSpawner(ReopenedTabId, FOnSpawnTab::CreateLambda([&SpawnOwnerWindow](const FSpawnTabArgs& Args)
	{
		SpawnOwnerWindow = Args.GetOwnerWindow();
		return SNew(SDockTab).TabRole(ETabRole::PanelTab);
	}));

	// A floating area restored for its opened tab, which also holds the closed tab.
	const TSharedRef<FTabManager::FLayout> SavedLayout = FTabManager::NewLayout("SlateDockingLayoutTest_LiveAreaWindowLayout")
		->AddArea(FTabManager::NewPrimaryArea()->Split(FTabManager::NewStack()->AddTab(PrimaryTabId, ETabState::OpenedTab)))
		->AddArea(FTabManager::NewArea(400.0f, 300.0f)->SetWindow(FVector2D(100.0f, 100.0f), false)
			->Split(FTabManager::NewStack()->AddTab(OpenedTabId, ETabState::OpenedTab)->AddTab(ReopenedTabId, ETabState::ClosedTab)));
	Docking.RestoredContent = Docking.TabManager->RestoreFrom(SavedLayout, TSharedPtr<SWindow>());
	const TSharedPtr<SDockTab> OpenedTab = Docking.FindTab(OpenedTabId);
	if (!TestTrue(TEXT("The layout was restored"), Docking.RestoredContent.IsValid())
		|| !TestTrue(TEXT("The opened tab is in a floating window"), OpenedTab.IsValid() && OpenedTab->GetParentWindow().IsValid()))
	{
		return false;
	}

	const TSharedPtr<SDockTab> ReopenedTab = Docking.TabManager->TryInvokeTab(FTabId(ReopenedTabId));
	if (!TestTrue(TEXT("The closed tab is invoked"), ReopenedTab.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("The tab is in the floating window"), ReopenedTab->GetParentWindow() == OpenedTab->GetParentWindow());
	TestTrue(TEXT("The spawner got the floating window"), SpawnOwnerWindow == OpenedTab->GetParentWindow());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
