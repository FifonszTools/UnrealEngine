// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestHarness.h"

#include "FastUpdate/SlateInvalidationRoot.h"
#include "Framework/Application/SlateApplication.h"
#include "Input/HittestGrid.h"
#include "Interfaces/ISlateNullRendererModule.h"
#include "Misc/AutomationTest.h"
#include "Modules/ModuleManager.h"
#include "Null/NullApplication.h"
#include "Rendering/DrawElements.h"
#include "Rendering/SlateRenderer.h"
#include "SlateGlobals.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SInvalidationPanel.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SWindow.h"

#include <iostream>

/**
 * A window can be a global invalidation root while Slate.EnableGlobalInvalidation is off (SWindow::SetForceGlobalInvalidation).
 * The widgets in such a window must behave exactly as they do when the global setting is on, and the other windows of the same
 * process must behave exactly as they do without it.
 */
namespace UE::Slate::Test::WindowGlobalInvalidation
{
	/** A Slate application without an OS behind it: no real window, cursor or input. */
	class FScopedNullSlateApplication
	{
	public:
		FScopedNullSlateApplication()
		{
			FSlateApplication::Create(MakeShareable(FNullApplication::CreateNullApplication()));
			FSlateApplication::Get().InitializeRenderer(FModuleManager::Get().LoadModuleChecked<ISlateNullRendererModule>("SlateNullRenderer").CreateSlateNullRenderer());
		}

		~FScopedNullSlateApplication()
		{
			FSlateApplication::Shutdown();
		}
	};

	/** Counts its paints and its desired size computations. A volatile one is sized again each time it is painted under global invalidation. */
	class SCountingLeaf : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(SCountingLeaf)
			: _Volatile(false)
			, _Height(nullptr)
		{}
			SLATE_ARGUMENT(bool, Volatile)
			SLATE_ARGUMENT(const int32*, Height)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			Height = InArgs._Height;
			if (InArgs._Volatile)
			{
				bVolatilityAlwaysInvalidatesPrepass = true;
				ForceVolatile(true);
				CacheVolatility();
			}
		}

		virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry, const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements, int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
		{
			++PaintCount;
			return LayerId;
		}

		virtual FVector2D ComputeDesiredSize(float) const override
		{
			++DesiredSizeCount;
			return FVector2D(50.0, Height ? *Height : 20);
		}

		mutable int32 PaintCount = 0;
		mutable int32 DesiredSizeCount = 0;

	private:
		const int32* Height = nullptr;
	};

	enum class EMode
	{
		/** Slate.EnableGlobalInvalidation on and a window that allows fast update: the game client. */
		GlobalSetting,
		/** The setting off and a window that forces global invalidation: PIE. */
		ForcedWindow,
		/** The setting off and a window that does not force it: an editor window. */
		PlainWindow,
		/** The setting off, a plain window, and the content under a panel that forces it: in-viewport PIE. */
		ForcedPanel,
	};

	/** What one frame did, for one window. Records compare equal without PositionC, which depends on when the leaves were last laid out. */
	struct FFrameRecord
	{
		bool bWindowIsRoot = false;
		bool bFastPaint = false;
		bool bPanelCaches = false;
		int32 PaintA = 0;
		int32 PaintB = 0;
		int32 PaintV = 0;
		int32 PaintC = 0;
		int32 DesiredSizeV = 0;
		float PositionC = 0.0f;
		bool bHitA = false;
		bool bHitB = false;
		bool bHitC = false;

		bool operator==(const FFrameRecord& Other) const
		{
			return bWindowIsRoot == Other.bWindowIsRoot && bFastPaint == Other.bFastPaint && bPanelCaches == Other.bPanelCaches
				&& PaintA == Other.PaintA && PaintB == Other.PaintB && PaintV == Other.PaintV && PaintC == Other.PaintC
				&& DesiredSizeV == Other.DesiredSizeV
				&& bHitA == Other.bHitA && bHitB == Other.bHitB && bHitC == Other.bHitC;
		}

		FString ToString() const
		{
			return FString::Printf(TEXT("root %d fast %d panelcaches %d | paints A %d B %d V %d C %d | V sized %d | C at %.0f | hit A %d B %d C %d"),
				bWindowIsRoot, bFastPaint, bPanelCaches, PaintA, PaintB, PaintV, PaintC, DesiredSizeV, PositionC, bHitA, bHitB, bHitC);
		}
	};

	/** A window with leaf A in a box, leaf B in an invalidation panel, volatile leaf V whose height grows each frame, and leaf C below V. */
	class FTestWindow
	{
	public:
		FTestWindow(bool bAllowFastUpdate, bool bForceGlobalInvalidation, bool bForcedPanel = false)
		{
			Window = SNew(SWindow).ClientSize(FVector2f(200.0f, 400.0f));
			const TSharedRef<SWidget> Content =
				SAssignNew(Box, SVerticalBox)
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SBox)
					[
						SAssignNew(A, SCountingLeaf)
					]
				]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SAssignNew(Panel, SInvalidationPanel)
					[
						SNew(SBox)
						[
							SAssignNew(B, SCountingLeaf)
						]
					]
				]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SBox)
					[
						SAssignNew(V, SCountingLeaf).Volatile(true).Height(&HeightV)
					]
				]
				+ SVerticalBox::Slot().AutoHeight()
				[
					SNew(SBox)
					[
						SAssignNew(C, SCountingLeaf)
					]
				];
			if (bForcedPanel)
			{
				Window->SetContent(SAssignNew(RootPanel, SInvalidationPanel)[Content]);
				RootPanel->SetGlobalInvalidationRoot(true);
			}
			else
			{
				Window->SetContent(Content);
			}
			Panel->SetCanCache(true);
			Window->SetAllowFastUpdate(bAllowFastUpdate);
			Window->SetForceGlobalInvalidation(bForceGlobalInvalidation);
		}

		/** What FSlateApplication does for a window each frame, then the paint. */
		FFrameRecord Frame()
		{
			++HeightV;
			const int32 StartA = A->PaintCount;
			const int32 StartB = B->PaintCount;
			const int32 StartV = V->PaintCount;
			const int32 StartC = C->PaintCount;
			const int32 StartSizeV = V->DesiredSizeCount;

			Window->ProcessWindowInvalidation();
			Window->SlatePrepass(1.0f);
			FSlateWindowElementList ElementList(Window);
			Window->PaintWindow(0.0, 1.0f / 60.0f, ElementList, FWidgetStyle(), true);

			FFrameRecord Record;
			Record.bWindowIsRoot = Window->Advanced_IsInvalidationRoot();
#if WITH_SLATE_DEBUGGING
			Record.bFastPaint = Record.bWindowIsRoot && Window->GetLastPaintType() == ESlateInvalidationPaintType::Fast;
#else
			Record.bFastPaint = Record.bWindowIsRoot;
#endif
			Record.bPanelCaches = Panel->GetCanCache();
			Record.PaintA = A->PaintCount - StartA;
			Record.PaintB = B->PaintCount - StartB;
			Record.PaintV = V->PaintCount - StartV;
			Record.PaintC = C->PaintCount - StartC;
			Record.DesiredSizeV = V->DesiredSizeCount - StartSizeV;
			Record.PositionC = C->GetPaintSpaceGeometry().GetAbsolutePosition().Y;
			Record.bHitA = IsHit(A);
			Record.bHitB = IsHit(B);
			Record.bHitC = IsHit(C);
			return Record;
		}

		bool IsHit(const TSharedPtr<SCountingLeaf>& Leaf) const
		{
			const FVector2f Center = Leaf->GetPaintSpaceGeometry().GetAbsolutePositionAtCoordinates(FVector2f(0.5f, 0.5f));
			const TArray<FWidgetAndPointer> Path = Window->GetHittestGrid().GetBubblePath(Center + Window->GetPositionInScreen(), 0.0f, false);
			return Path.ContainsByPredicate([&Leaf](const FWidgetAndPointer& Entry) { return Entry.Widget == Leaf; });
		}

		TSharedPtr<SWindow> Window;
		TSharedPtr<SVerticalBox> Box;
		TSharedPtr<SInvalidationPanel> RootPanel;
		TSharedPtr<SInvalidationPanel> Panel;
		TSharedPtr<SCountingLeaf> A;
		TSharedPtr<SCountingLeaf> B;
		TSharedPtr<SCountingLeaf> V;
		TSharedPtr<SCountingLeaf> C;
		int32 HeightV = 20;
	};

	constexpr int32 SettleFrames = 4;
	constexpr int32 FrameCount = 10;

	/** Frame 6 invalidates A, frame 8 invalidates B. In every frame V grows. */
	void InvalidateForFrame(FTestWindow& TestWindow, int32 FrameIndex)
	{
		if (FrameIndex == 6)
		{
			TestWindow.A->Invalidate(EInvalidateWidgetReason::Paint);
		}
		if (FrameIndex == 8)
		{
			TestWindow.B->Invalidate(EInvalidateWidgetReason::Paint);
		}
	}

	/** Runs the mode's window, and when asked a plain window in the same frames. */
	void Run(EMode Mode, TArray<FFrameRecord>& OutRecords, TArray<FFrameRecord>* OutPlainRecords = nullptr)
	{
		TGuardValue<bool> GlobalInvalidationGuard(GSlateEnableGlobalInvalidation, Mode == EMode::GlobalSetting);
		FTestWindow TestWindow(Mode == EMode::GlobalSetting || Mode == EMode::ForcedWindow, Mode == EMode::ForcedWindow, Mode == EMode::ForcedPanel);
		TUniquePtr<FTestWindow> PlainWindow = OutPlainRecords ? MakeUnique<FTestWindow>(true, false) : nullptr;
		for (int32 FrameIndex = 0; FrameIndex < FrameCount; ++FrameIndex)
		{
			InvalidateForFrame(TestWindow, FrameIndex);
			OutRecords.Add(TestWindow.Frame());
			if (PlainWindow)
			{
				InvalidateForFrame(*PlainWindow, FrameIndex);
				OutPlainRecords->Add(PlainWindow->Frame());
			}
		}
	}

	/** Runs a test of the automation framework by its class name. The framework's own list leaves out low priority tests. */
	bool RunAutomationTest(const TCHAR* TestName)
	{
		FAutomationTestFramework& Framework = FAutomationTestFramework::Get();
		if (!Framework.ContainsTest(TestName))
		{
			std::cout << "AUTOMATION | " << TCHAR_TO_UTF8(TestName) << " | not found" << std::endl;
			return false;
		}

		Framework.StartTestByName(TestName, 0);
		FAutomationTestExecutionInfo ExecutionInfo;
		const bool bSucceeded = Framework.StopTest(ExecutionInfo);
		for (const FAutomationExecutionEntry& Entry : ExecutionInfo.GetEntries())
		{
			std::cout << "AUTOMATION | " << TCHAR_TO_UTF8(TestName) << " | " << TCHAR_TO_UTF8(*Entry.ToString()) << std::endl;
		}
		std::cout << "AUTOMATION | " << TCHAR_TO_UTF8(TestName) << " | global invalidation " << GSlateEnableGlobalInvalidation << " | " << (bSucceeded ? "Success" : "Fail") << std::endl;
		return bSucceeded;
	}
}

// One test case, so the Slate application is made once: making it again in the same process crashes.
TEST_CASE("Runtime::Slate::Invalidation::WindowGlobalInvalidation", "[Slate][Invalidation]")
{
	using namespace UE::Slate::Test::WindowGlobalInvalidation;
	FScopedNullSlateApplication SlateApplication;
	TGuardValue<bool> GlobalInvalidationGuard(GSlateEnableGlobalInvalidation, false);

	// A forced window does what the global setting does, and a plain window beside it does what it did before.
	{
		TArray<FFrameRecord> GlobalRecords, ForcedRecords, PlainRecords, PlainBesideForcedRecords;
		Run(EMode::GlobalSetting, GlobalRecords);
		Run(EMode::ForcedWindow, ForcedRecords, &PlainBesideForcedRecords);
		Run(EMode::PlainWindow, PlainRecords);

		for (int32 FrameIndex = SettleFrames; FrameIndex < FrameCount; ++FrameIndex)
		{
			INFO("frame " << FrameIndex);
			INFO("global setting: " << TCHAR_TO_UTF8(*GlobalRecords[FrameIndex].ToString()));
			INFO("forced window: " << TCHAR_TO_UTF8(*ForcedRecords[FrameIndex].ToString()));
			INFO("plain window beside it: " << TCHAR_TO_UTF8(*PlainBesideForcedRecords[FrameIndex].ToString()));
			INFO("plain window: " << TCHAR_TO_UTF8(*PlainRecords[FrameIndex].ToString()));

			// The forced window does what the global setting does.
			CHECK(ForcedRecords[FrameIndex] == GlobalRecords[FrameIndex]);
			CHECK(ForcedRecords[FrameIndex].PositionC - ForcedRecords[FrameIndex - 1].PositionC == GlobalRecords[FrameIndex].PositionC - GlobalRecords[FrameIndex - 1].PositionC);
			CHECK(ForcedRecords[FrameIndex].bWindowIsRoot);
			CHECK(ForcedRecords[FrameIndex].bFastPaint);
			CHECK(!ForcedRecords[FrameIndex].bPanelCaches);

			// A plain window does what it did before, also while a forced window is painted in the same frames.
			CHECK(PlainBesideForcedRecords[FrameIndex] == PlainRecords[FrameIndex]);
			CHECK(PlainBesideForcedRecords[FrameIndex].PositionC == PlainRecords[FrameIndex].PositionC);
			CHECK(!PlainRecords[FrameIndex].bWindowIsRoot);
			CHECK(PlainRecords[FrameIndex].bPanelCaches);

			// Every leaf can be hit.
			CHECK((ForcedRecords[FrameIndex].bHitA && ForcedRecords[FrameIndex].bHitB && ForcedRecords[FrameIndex].bHitC));
			CHECK((PlainRecords[FrameIndex].bHitA && PlainRecords[FrameIndex].bHitB && PlainRecords[FrameIndex].bHitC));

			// The volatile leaf is sized again every frame. In a plain window the leaf below it follows in the same frame.
			CHECK(ForcedRecords[FrameIndex].DesiredSizeV > 0);
			CHECK(PlainRecords[FrameIndex].PositionC == PlainRecords[FrameIndex - 1].PositionC + 1.0f);

			// Under global invalidation only invalidated or volatile widgets are painted again.
			CHECK(ForcedRecords[FrameIndex].PaintA == (FrameIndex == 6 ? 1 : 0));
			CHECK(ForcedRecords[FrameIndex].PaintB == (FrameIndex == 8 ? 1 : 0));

			// In a plain window everything is painted every frame, except what the panel keeps cached.
			CHECK(PlainRecords[FrameIndex].PaintA == 1);
			CHECK(PlainRecords[FrameIndex].PaintB == (FrameIndex == 8 ? 1 : 0));
		}
	}

	// A panel that forces global invalidation, in a plain window, gives the widgets under it what the global setting does.
	{
		TArray<FFrameRecord> GlobalRecords, PanelRecords;
		Run(EMode::GlobalSetting, GlobalRecords);
		Run(EMode::ForcedPanel, PanelRecords);
		for (int32 FrameIndex = SettleFrames; FrameIndex < FrameCount; ++FrameIndex)
		{
			INFO("frame " << FrameIndex);
			INFO("global setting: " << TCHAR_TO_UTF8(*GlobalRecords[FrameIndex].ToString()));
			INFO("forced panel: " << TCHAR_TO_UTF8(*PanelRecords[FrameIndex].ToString()));
			const FFrameRecord& G = GlobalRecords[FrameIndex];
			const FFrameRecord& P = PanelRecords[FrameIndex];
			CHECK(!P.bWindowIsRoot);
			CHECK(P.bPanelCaches == G.bPanelCaches);
			CHECK(P.PaintA == G.PaintA);
			CHECK(P.PaintB == G.PaintB);
			CHECK(P.PaintV == G.PaintV);
			CHECK(P.PaintC == G.PaintC);
			CHECK(P.DesiredSizeV == G.DesiredSizeV);
			CHECK((P.bHitA && P.bHitB && P.bHitC));
		}
	}

	// The force can be turned off and on again, and a panel moved out of a forced window caches again.
	{
		FTestWindow TestWindow(true, true);
		for (int32 FrameIndex = 0; FrameIndex < SettleFrames; ++FrameIndex)
		{
			TestWindow.Frame();
		}
		REQUIRE(TestWindow.Window->Advanced_IsInvalidationRoot());
		REQUIRE(!TestWindow.Panel->GetCanCache());

		TestWindow.Window->SetForceGlobalInvalidation(false);
		FFrameRecord Record;
		for (int32 FrameIndex = 0; FrameIndex < SettleFrames; ++FrameIndex)
		{
			Record = TestWindow.Frame();
		}
		{
			INFO("turned off: " << TCHAR_TO_UTF8(*Record.ToString()));
			CHECK(!Record.bWindowIsRoot);
			CHECK(Record.bPanelCaches);
			CHECK(Record.PaintB == 0);
			CHECK((Record.bHitA && Record.bHitB && Record.bHitC));
		}

		TestWindow.Window->SetForceGlobalInvalidation(true);
		for (int32 FrameIndex = 0; FrameIndex < SettleFrames; ++FrameIndex)
		{
			Record = TestWindow.Frame();
		}
		{
			INFO("turned on again: " << TCHAR_TO_UTF8(*Record.ToString()));
			CHECK(Record.bFastPaint);
			CHECK(!Record.bPanelCaches);
			CHECK(Record.PaintB == 0);
			CHECK((Record.bHitA && Record.bHitB && Record.bHitC));
			TestWindow.B->Invalidate(EInvalidateWidgetReason::Paint);
			CHECK(TestWindow.Frame().PaintB == 1);
		}

		// A panel, with another panel in it, added to the settled forced window is drawn and can be hit from its first frame,
		// then behaves as under the global setting.
		{
			TSharedPtr<SInvalidationPanel> OuterPanel;
			TSharedPtr<SInvalidationPanel> InnerPanel;
			TSharedPtr<SCountingLeaf> D;
			TestWindow.Box->AddSlot().AutoHeight()
			[
				SAssignNew(OuterPanel, SInvalidationPanel)
				[
					SNew(SBox)
					[
						SAssignNew(InnerPanel, SInvalidationPanel)
						[
							SNew(SBox)
							[
								SAssignNew(D, SCountingLeaf)
							]
						]
					]
				]
			];
			OuterPanel->SetCanCache(true);
			InnerPanel->SetCanCache(true);
			TestWindow.Frame();
			CHECK(D->PaintCount >= 1);
			CHECK(TestWindow.IsHit(D));
			for (int32 FrameIndex = 0; FrameIndex < SettleFrames; ++FrameIndex)
			{
				TestWindow.Frame();
			}
			CHECK(!OuterPanel->GetCanCache());
			CHECK(!InnerPanel->GetCanCache());
			CHECK(TestWindow.IsHit(D));
			const int32 PaintsBefore = D->PaintCount;
			TestWindow.Frame();
			CHECK(D->PaintCount == PaintsBefore);
			D->Invalidate(EInvalidateWidgetReason::Paint);
			TestWindow.Frame();
			CHECK(D->PaintCount == PaintsBefore + 1);
		}

		// The panel moves from the forced window to a plain one and caches there.
		FTestWindow PlainWindow(true, false);
		TSharedRef<SInvalidationPanel> Panel = TestWindow.Panel.ToSharedRef();
		TestWindow.Window->SetContent(SNullWidget::NullWidget);
		PlainWindow.Window->SetContent(Panel);
		for (int32 FrameIndex = 0; FrameIndex < SettleFrames; ++FrameIndex)
		{
			TestWindow.Frame();
			PlainWindow.Frame();
		}
		const int32 PaintsBefore = TestWindow.B->PaintCount;
		PlainWindow.Frame();
		CHECK(Panel->GetCanCache());
		CHECK(TestWindow.B->PaintCount == PaintsBefore);

		// The panel moves back into the forced window and stops caching there.
		PlainWindow.Window->SetContent(SNullWidget::NullWidget);
		TestWindow.Window->SetContent(Panel);
		for (int32 FrameIndex = 0; FrameIndex < SettleFrames; ++FrameIndex)
		{
			TestWindow.Frame();
		}
		CHECK(!Panel->GetCanCache());
		CHECK(TestWindow.IsHit(TestWindow.B));
	}

	// A panel that stops forcing global invalidation gives the widgets under it what a panel that never forced it gives them.
	{
		FTestWindow TestWindow(true, false, true);
		FTestWindow NeverForcedWindow(true, false, true);
		NeverForcedWindow.RootPanel->SetGlobalInvalidationRoot(false);
		for (int32 FrameIndex = 0; FrameIndex < SettleFrames; ++FrameIndex)
		{
			TestWindow.Frame();
			NeverForcedWindow.Frame();
		}
		REQUIRE(!TestWindow.Panel->GetCanCache());

		TestWindow.RootPanel->SetGlobalInvalidationRoot(false);
		FFrameRecord Record, NeverForcedRecord;
		for (int32 FrameIndex = 0; FrameIndex < SettleFrames; ++FrameIndex)
		{
			Record = TestWindow.Frame();
			NeverForcedRecord = NeverForcedWindow.Frame();
		}
		INFO("turned off: " << TCHAR_TO_UTF8(*Record.ToString()));
		INFO("never forced: " << TCHAR_TO_UTF8(*NeverForcedRecord.ToString()));
		CHECK(Record == NeverForcedRecord);
		CHECK(Record.bPanelCaches);
		CHECK((Record.bHitA && Record.bHitB && Record.bHitC));
	}

	// A panel added under a forced window or a forcing panel is not a caching root from its very first frame, and is not rebuilt after it.
	for (const bool bUnderForcingPanel : { false, true })
	{
		INFO((bUnderForcingPanel ? "under a forcing panel" : "under a forced window"));
		FTestWindow TestWindow(true, !bUnderForcingPanel, bUnderForcingPanel);
		for (int32 FrameIndex = 0; FrameIndex < SettleFrames; ++FrameIndex)
		{
			TestWindow.Frame();
		}
		TSharedPtr<SInvalidationPanel> NewPanel;
		TSharedPtr<SCountingLeaf> Leaf;
		TestWindow.Box->AddSlot().AutoHeight()
		[
			SAssignNew(NewPanel, SInvalidationPanel)
			[
				SNew(SBox)
				[
					SAssignNew(Leaf, SCountingLeaf)
				]
			]
		];
		NewPanel->SetCanCache(true);
		TestWindow.Frame();
		CHECK(!NewPanel->GetCanCache());
		CHECK(Leaf->PaintCount == 1);
		CHECK(TestWindow.IsHit(Leaf));
		TestWindow.Frame();
		TestWindow.Frame();
		CHECK(Leaf->PaintCount == 1);
	}

	// A caching panel that is the direct content of a forcing panel stops caching, and its content still updates.
	{
		TSharedPtr<SInvalidationPanel> RootPanel;
		TSharedPtr<SInvalidationPanel> InnerPanel;
		TSharedPtr<SCountingLeaf> Leaf;
		TSharedPtr<SWindow> Window = SNew(SWindow).ClientSize(FVector2f(200.0f, 200.0f));
		Window->SetContent(
			SAssignNew(RootPanel, SInvalidationPanel)
			[
				SAssignNew(InnerPanel, SInvalidationPanel)
				[
					SNew(SBox)
					[
						SAssignNew(Leaf, SCountingLeaf)
					]
				]
			]);
		RootPanel->SetGlobalInvalidationRoot(true);
		InnerPanel->SetCanCache(true);
		Window->SetAllowFastUpdate(true);
		auto Paint = [&Window]()
		{
			Window->ProcessWindowInvalidation();
			Window->SlatePrepass(1.0f);
			FSlateWindowElementList ElementList(Window);
			Window->PaintWindow(0.0, 1.0f / 60.0f, ElementList, FWidgetStyle(), true);
		};
		Paint();
		CHECK(!InnerPanel->GetCanCache());
		CHECK(Leaf->PaintCount == 1);
		for (int32 FrameIndex = 1; FrameIndex < SettleFrames; ++FrameIndex)
		{
			Paint();
		}
		CHECK(!InnerPanel->GetCanCache());
		const int32 PaintsBefore = Leaf->PaintCount;
		Paint();
		CHECK(Leaf->PaintCount == PaintsBefore);
		Leaf->Invalidate(EInvalidateWidgetReason::Paint);
		Paint();
		CHECK(Leaf->PaintCount == PaintsBefore + 1);
	}

#if WITH_SLATE_DEBUGGING
	// The existing invalidation tests pass with the setting off and on. They are only built with Slate debugging.
	{
		// Slate.Invalidation.HittestGridVisibilityWithChildOrder runs with the setting off and on.
		for (const bool bGlobalInvalidation : { false, true })
		{
			TGuardValue<bool> SettingGuard(GSlateEnableGlobalInvalidation, bGlobalInvalidation);
			INFO("FSlateHittestGridVisibilityWithChildOrderTest global invalidation " << bGlobalInvalidation);
			CHECK(RunAutomationTest(TEXT("FSlateHittestGridVisibilityWithChildOrderTest")));
		}
		// Slate.Invalidation.VisibilityChangedDuringPaint skips itself while the setting is on, so it only runs with it off.
		CHECK(RunAutomationTest(TEXT("FSlateVisibilityDuringPaintTest")));
	}
#endif
}
