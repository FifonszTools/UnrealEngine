// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_WORKER && PLATFORM_DESKTOP

#if PLATFORM_MICROSOFT
// Needed to be able to use RECT
#include "Microsoft/WindowsHWrapper.h"
#elif PLATFORM_MAC || PLATFORM_IOS
#include "Apple/AppleTagRect.h"
#elif PLATFORM_LINUX
#include "Unix/UnixSystemIncludes.h"
#endif
#include "SlateGlobals.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Application/SlateUser.h"
#include "Input/Reply.h"
#include "Layout/WidgetPath.h"
#include "Widgets/SWindow.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/SCompoundWidget.h"
#include "Layout/Children.h"
#include "GenericPlatform/GenericWindow.h"
#include "GenericPlatform/GenericWindowDefinition.h"
#include "GenericPlatform/ICursor.h"
#include "HAL/PlatformApplicationMisc.h"
#include "Misc/App.h"

namespace
{
	using namespace UE::Slate;

	/**
	 * Mock window implementation that always reports itself as being in the foreground.
	 * This allows cursor lock tests to run without depending on desktop window manager behavior,
	 * which varies across platforms (e.g., macOS and Wayland may not allow forcing windows to foreground).
	 */
	class FMockForegroundWindow : public FGenericWindow
	{
	public:
		FMockForegroundWindow()
		{
			// Initialize a minimal window definition
			Definition = MakeShareable(new FGenericWindowDefinition());
			Definition->Type = EWindowType::Normal;
			Definition->XDesiredPositionOnScreen = 0.0f;
			Definition->YDesiredPositionOnScreen = 0.0f;
			Definition->WidthDesiredOnScreen = 100.0f;
			Definition->HeightDesiredOnScreen = 100.0f;
			Definition->TransparencySupport = EWindowTransparency::None;
			Definition->HasOSWindowBorder = false;
			Definition->AppearsInTaskbar = false;
			Definition->IsTopmostWindow = false;
			Definition->AcceptsInput = true;
			Definition->ActivationPolicy = EWindowActivationPolicy::Always;
			Definition->FocusWhenFirstShown = true;
			Definition->HasCloseButton = false;
			Definition->SupportsMinimize = false;
			Definition->SupportsMaximize = false;
			Definition->IsModalWindow = false;
			Definition->IsRegularWindow = true;
			Definition->HasSizingFrame = false;
			Definition->SizeWillChangeOften = false;
			Definition->ShouldPreserveAspectRatio = false;
			Definition->ExpectedMaxWidth = 0;
			Definition->ExpectedMaxHeight = 0;
			Definition->Opacity = 1.0f;
			Definition->CornerRadius = 0;
		}

		virtual bool IsForegroundWindow() const override
		{
			return true; // Always report as foreground for testing
		}

		virtual float GetDPIScaleFactor() const override
		{
			return 1.0f;
		}

		virtual bool IsDefinitionValid() const override
		{
			return Definition.IsValid();
		}

		virtual const FGenericWindowDefinition& GetDefinition() const override
		{
			return *Definition;
		}
	};

	/**
	 * Mock cursor implementation that captures the RECT passed to Lock() for verification.
	 */
	class FMockCursorForLockTest : public ICursor
	{
	public:
		FMockCursorForLockTest() = default;

		// ICursor interface
		virtual FVector2D GetPosition() const override
		{
			return CursorPosition;
		}
		virtual void SetPosition(const int32 X, const int32 Y) override
		{
			CursorPosition = FVector2D(X, Y);
		}
		virtual void SetType(const EMouseCursor::Type InNewCursor) override
		{
			CurrentType = InNewCursor;
		}
		virtual EMouseCursor::Type GetType() const override
		{
			return CurrentType;
		}
		virtual void GetSize(int32& Width, int32& Height) const override
		{
			Width = 16; Height = 16;
		}
		virtual void Show(bool bShow) override
		{
			bIsVisible = bShow;
		}

		virtual void Lock(const RECT* const Bounds) override
		{
			bLockWasCalled = true;
			if (Bounds)
			{
				bHasCapturedBounds = true;
				CapturedBounds = *Bounds;
			}
			else
			{
				bHasCapturedBounds = false;
			}
		}

		virtual void SetTypeShape(EMouseCursor::Type InCursorType, void* CursorHandle) override
		{
		}
		// end ICursor interface

		void Reset()
		{
			bLockWasCalled = false;
			bHasCapturedBounds = false;
			CapturedBounds = {};
		}

		bool bLockWasCalled = false;
		bool bHasCapturedBounds = false;
		RECT CapturedBounds = {};
	private:
		FVector2D CursorPosition = FVector2D::ZeroVector;
		EMouseCursor::Type CurrentType = EMouseCursor::Default;
		bool bIsVisible = true;
	};

	/**
	 * Custom leaf widget for testing that reports a specific desired size.
	 */
	class STestWidgetWithKnownSize : public SLeafWidget
	{
	public:
		SLATE_BEGIN_ARGS(STestWidgetWithKnownSize)
			: _DesiredWidth(100.0f)
			, _DesiredHeight(100.0f)
		{}
		SLATE_ARGUMENT(float, DesiredWidth)
		SLATE_ARGUMENT(float, DesiredHeight)
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs)
		{
			DesiredWidth = InArgs._DesiredWidth;
			DesiredHeight = InArgs._DesiredHeight;
		}

		virtual FVector2D ComputeDesiredSize(float) const override
		{
			return FVector2D(DesiredWidth, DesiredHeight);
		}

		virtual int32 OnPaint(const FPaintArgs& Args, const FGeometry& AllottedGeometry,
			const FSlateRect& MyCullingRect, FSlateWindowElementList& OutDrawElements,
			int32 LayerId, const FWidgetStyle& InWidgetStyle, bool bParentEnabled) const override
		{
			return LayerId;
		}

	private:
		float DesiredWidth = 100.0f;
		float DesiredHeight = 100.0f;
	};

	/**
	 * Container widget that positions its child at a specific fractional offset.
	 * Used to achieve fractional widget geometry bounds for testing cursor lock rounding.
	 */
	class SFractionalOffsetBox : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SFractionalOffsetBox)
			: _OffsetX(0.0f)
			, _OffsetY(0.0f)
		{}
		SLATE_ARGUMENT(float, OffsetX)
		SLATE_ARGUMENT(float, OffsetY)
		SLATE_DEFAULT_SLOT(FArguments, Content)
		SLATE_END_ARGS()

		SFractionalOffsetBox()
			: OffsetX(0.0f)
			, OffsetY(0.0f)
			, ChildSlot(this)
		{
		}

		void Construct(const FArguments& InArgs)
		{
			OffsetX = InArgs._OffsetX;
			OffsetY = InArgs._OffsetY;

			ChildSlot
			[
				InArgs._Content.Widget
			];
		}

		virtual void OnArrangeChildren(const FGeometry& AllottedGeometry, FArrangedChildren& ArrangedChildren) const override
		{
			if (ChildSlot.GetWidget()->GetVisibility() != EVisibility::Collapsed)
			{
				const FVector2f ChildDesiredSize = ChildSlot.GetWidget()->GetDesiredSize();
				ArrangedChildren.AddWidget(
					AllottedGeometry.MakeChild(
						ChildSlot.GetWidget(),
						FVector2f(OffsetX, OffsetY),
						ChildDesiredSize
					)
				);
			}
		}

		virtual FChildren* GetChildren() override
		{
			return &ChildSlot;
		}

		virtual FVector2D ComputeDesiredSize(float LayoutScaleMultiplier) const override
		{
			const FVector2f ChildDesiredSize = ChildSlot.GetWidget()->GetDesiredSize();
			return FVector2D(OffsetX + ChildDesiredSize.X, OffsetY + ChildDesiredSize.Y);
		}

	private:
		float OffsetX;
		float OffsetY;
		FSingleWidgetChildrenWithBasicLayoutSlot ChildSlot;
	};

	/**
	 * Test case parameters for cursor lock rounding tests.
	 * Uses fractional offset within window to achieve desired geometry bounds.
	 */
	struct FCursorLockTestCase
	{
		// Fractional offset of widget within window
		float OffsetX;
		float OffsetY;
		// Widget dimensions (can be fractional to achieve fractional right/bottom bounds)
		float WidgetWidth;
		float WidgetHeight;
		// Expected clip rect after rounding (offset by window origin)
		int32 ExpectedLeft;
		int32 ExpectedTop;
		int32 ExpectedRight;
		int32 ExpectedBottom;
		const ANSICHAR* Description;
	};

	// Fixed window position for all tests (integral coordinates)
	constexpr float WindowOriginX = 100.0f;
	constexpr float WindowOriginY = 100.0f;

	/**
	 * Function to test cursor lock behavior for a specific geometry and window configuration.
	 * Returns true if the test passed, false otherwise.
	 */
	bool TestCursorLockRounding(
		FAutomationTestBase* Test,
		bool bUseOSWindowBorder,
		const FCursorLockTestCase& TestCase,
		const ANSICHAR* WindowDescription)
	{
		if (!FSlateApplication::IsInitialized())
		{
			Test->AddError(TEXT("FSlateApplication is not initialized"));
			return false;
		}

		// Window client size needs to accommodate the offset plus widget size
		const float ClientWidth = TestCase.OffsetX + TestCase.WidgetWidth;
		const float ClientHeight = TestCase.OffsetY + TestCase.WidgetHeight;

		// Create the test widget with the specified size
		TSharedRef<STestWidgetWithKnownSize> TestWidget = SNew(STestWidgetWithKnownSize)
			.DesiredWidth(TestCase.WidgetWidth)
			.DesiredHeight(TestCase.WidgetHeight);

		// Wrap in offset container to achieve fractional positioning
		TSharedRef<SFractionalOffsetBox> OffsetBox = SNew(SFractionalOffsetBox)
			.OffsetX(TestCase.OffsetX)
			.OffsetY(TestCase.OffsetY)
			[
				TestWidget
			];

		// Create the test window at integral coordinates
		TSharedRef<SWindow> TestWindow = SNew(SWindow)
			.UseOSWindowBorder(bUseOSWindowBorder)
			.ClientSize(FVector2f(FMath::CeilToFloat(ClientWidth), FMath::CeilToFloat(ClientHeight)))
			.ScreenPosition(FVector2f(WindowOriginX, WindowOriginY))
			.AutoCenter(EAutoCenter::None)
			.CreateTitleBar(false)
			.SizingRule(ESizingRule::FixedSize)
			.SupportsMaximize(false)
			.SupportsMinimize(false)
			.HasCloseButton(false)
			[
				OffsetBox
			];
		TSharedRef<FMockForegroundWindow> MockWindow = MakeShared<FMockForegroundWindow>();
		TestWindow->SetNativeWindow(MockWindow);

		FSlateApplication::Get().ForceRedrawWindow(TestWindow);

		TSharedRef<FMockCursorForLockTest> MockCursor = MakeShared<FMockCursorForLockTest>();
		TSharedPtr<FSlateUser> CursorUser = FSlateApplication::Get().GetCursorUser();
		if (!CursorUser.IsValid())
		{
			Test->AddError(FString::Printf(TEXT("%S %S: Could not get cursor user"), WindowDescription, TestCase.Description));
			FSlateApplication::Get().DestroyWindowImmediately(TestWindow);
			return false;
		}

		// Until we have a way of constructing SWindow from a custom native window AND registering it to Slate Application's window list
		bool bWasFastWidgetPathEnabled = GSlateFastWidgetPath;
		GSlateFastWidgetPath = true;

		// Store to restore later
		TSharedPtr<ICursor> OriginalCursor = CursorUser->GetCursor();

		CursorUser->OverrideCursor(MockCursor);
		CursorUser->LockCursor(TestWidget);

		bool bTestPassed = true;

		if (!MockCursor->bLockWasCalled)
		{
			Test->AddError(FString::Printf(TEXT("%S %S: Cursor Lock() was not called"), WindowDescription, TestCase.Description));
			bTestPassed = false;
		}
		else if (!MockCursor->bHasCapturedBounds)
		{
			Test->AddError(FString::Printf(TEXT("%S %S: Cursor Lock() was called with null bounds"), WindowDescription, TestCase.Description));
			bTestPassed = false;
		}
		else
		{
			const RECT& CapturedRect = MockCursor->CapturedBounds;

			const FVector2f ClientLocation = OffsetBox->GetCachedGeometry().GetAbsolutePosition();
			const float InputLeft = ClientLocation.X + TestCase.OffsetX;
			const float InputTop = ClientLocation.Y + TestCase.OffsetY;
			const float InputRight = InputLeft + TestCase.WidgetWidth;
			const float InputBottom = InputTop + TestCase.WidgetHeight;
			int32 OffsetExpectedLeft = ClientLocation.X + TestCase.ExpectedLeft;
			int32 OffsetExpectedTop = ClientLocation.Y + TestCase.ExpectedTop;
			int32 OffsetExpectedRight = ClientLocation.X + TestCase.ExpectedRight;
			int32 OffsetExpectedBottom = ClientLocation.Y + TestCase.ExpectedBottom;

			// Verify the captured rect matches expectations
			if (CapturedRect.left != OffsetExpectedLeft)
			{
				Test->AddError(FString::Printf(TEXT("%S %S: Clip rect left mismatch. Expected %i, got %i (input: %.1f)"),
					WindowDescription, TestCase.Description, OffsetExpectedLeft, CapturedRect.left, InputLeft));
				bTestPassed = false;
			}
			if (CapturedRect.top != OffsetExpectedTop)
			{
				Test->AddError(FString::Printf(TEXT("%S %S: Clip rect top mismatch. Expected %i, got %i (input: %.1f)"),
					WindowDescription, TestCase.Description, OffsetExpectedTop, CapturedRect.top, InputTop));
				bTestPassed = false;
			}
			if (CapturedRect.right != OffsetExpectedRight)
			{
				Test->AddError(FString::Printf(TEXT("%S %S: Clip rect right mismatch. Expected %i, got %i (input: %.1f)"),
					WindowDescription, TestCase.Description, OffsetExpectedRight, CapturedRect.right, InputRight));
				bTestPassed = false;
			}
			if (CapturedRect.bottom != OffsetExpectedBottom)
			{
				Test->AddError(FString::Printf(TEXT("%S %S: Clip rect bottom mismatch. Expected %i, got %i (input: %.1f)"),
					WindowDescription, TestCase.Description, OffsetExpectedBottom, CapturedRect.bottom, InputBottom));
				bTestPassed = false;
			}
		}

		// Cleanup
		CursorUser->UnlockCursor();
		CursorUser->OverrideCursor(OriginalCursor);
		GSlateFastWidgetPath = bWasFastWidgetPathEnabled;
		FSlateApplication::Get().DestroyWindowImmediately(TestWindow);

		return bTestPassed;
	}

	/**
	 * Run all cursor lock rounding tests for a specific window configuration.
	 */
	bool RunCursorLockRoundingTestsForWindowConfig(
		FAutomationTestBase* Test,
		bool bUseOSWindowBorder,
		const ANSICHAR* WindowDescription)
	{
		// Test cases enumerated:
		// - All 16 combinations of .4/.6 for left, top, right, bottom
		// - 1 case with fully integral coordinates
		//
		// Expected rounding behavior (to stay inside the widget):
		// - Left/Top (min coords): Round UP (ceiling) - 100.4 -> 101, 100.6 -> 101
		// - Right/Bottom (max coords): Round DOWN (floor/truncate) - 200.4 -> 200, 200.6 -> 200
		//
		// Test case format: { OffsetX, OffsetY, Width, Height, ExpectedLeft, ExpectedTop, ExpectedRight, ExpectedBottom, Description }
		// Window is at (100, 100), so geometry bounds are:
		//   Left = 100 + OffsetX, Top = 100 + OffsetY
		//   Right = Left + Width, Bottom = Top + Height

		const TArray<FCursorLockTestCase> TestCases = {
			// Fully integral case - should remain unchanged
			// Bounds: (100, 100, 200, 200)
			{ 0.0f, 0.0f, 100.0f, 100.0f, 0, 0, 100, 100, "Integral bounds" },

			// Left=.4, Top=.4 (OffsetX=0.4, OffsetY=0.4)
			{ 0.4f, 0.4f, 100.0f, 100.0f, 1, 1, 100, 100, "L.4 T.4 R.4 B.4" },
			{ 0.4f, 0.4f, 100.0f, 100.2f, 1, 1, 100, 100, "L.4 T.4 R.4 B.6" },
			{ 0.4f, 0.4f, 100.2f, 100.0f, 1, 1, 100, 100, "L.4 T.4 R.6 B.4" },
			{ 0.4f, 0.4f, 100.2f, 100.2f, 1, 1, 100, 100, "L.4 T.4 R.6 B.6" },

			// Left=.4, Top=.6 (OffsetX=0.4, OffsetY=0.6)
			{ 0.4f, 0.6f,  99.8f,  99.8f, 1, 1, 100, 100, "L.4 T.6 R.4 B.4" },
			{ 0.4f, 0.6f,  99.8f, 100.0f, 1, 1, 100, 100, "L.4 T.6 R.4 B.6" },
			{ 0.4f, 0.6f, 100.0f,  99.8f, 1, 1, 100, 100, "L.4 T.6 R.6 B.4" },
			{ 0.4f, 0.6f, 100.0f, 100.0f, 1, 1, 100, 100, "L.4 T.6 R.6 B.6" },

			// Left=.6, Top=.4 (OffsetX=0.6, OffsetY=0.4)
			{ 0.6f, 0.4f,  99.8f,  99.8f, 1, 1, 100, 100, "L.6 T.4 R.4 B.4" },
			{ 0.6f, 0.4f,  99.8f, 100.0f, 1, 1, 100, 100, "L.6 T.4 R.4 B.6" },
			{ 0.6f, 0.4f, 100.0f,  99.8f, 1, 1, 100, 100, "L.6 T.4 R.6 B.4" },
			{ 0.6f, 0.4f, 100.0f, 100.0f, 1, 1, 100, 100, "L.6 T.4 R.6 B.6" },

			// Left=.6, Top=.6 (OffsetX=0.6, OffsetY=0.6)
			{ 0.6f, 0.6f,  99.8f,  99.8f, 1, 1, 100, 100, "L.6 T.6 R.4 B.4" },
			{ 0.6f, 0.6f,  99.8f, 100.0f, 1, 1, 100, 100, "L.6 T.6 R.4 B.6" },
			{ 0.6f, 0.6f, 100.0f,  99.8f, 1, 1, 100, 100, "L.6 T.6 R.6 B.4" },
			{ 0.6f, 0.6f, 100.0f, 100.0f, 1, 1, 100, 100, "L.6 T.6 R.6 B.6" },
		};

		bool bAllPassed = true;
		for (const FCursorLockTestCase& TestCase : TestCases)
		{
			if (!TestCursorLockRounding(Test, bUseOSWindowBorder, TestCase, WindowDescription))
			{
				bAllPassed = false;
			}
		}

		return bAllPassed;
	}
	
	bool TestClipRectEquals(
		FAutomationTestBase* Test,
		const TCHAR* What,
		const FMockCursorForLockTest& MockCursor,
		int32 Left,
		int32 Top,
		int32 Right,
		int32 Bottom)
	{
		if (!Test->TestTrue(FString::Printf(TEXT("%s: Lock() was called with bounds"), What),
			MockCursor.bLockWasCalled && MockCursor.bHasCapturedBounds))
		{
			return false;
		}

		const RECT& Captured = MockCursor.CapturedBounds;
		const bool bMatches = Captured.left == Left && Captured.top == Top && Captured.right == Right && Captured.bottom == Bottom;
		if (!bMatches)
		{
			Test->AddError(FString::Printf(TEXT("%s: expected clip rect (%i, %i, %i, %i), got (%i, %i, %i, %i)"), What,
				Left, Top, Right, Bottom, Captured.left, Captured.top, Captured.right, Captured.bottom));
		}
		return bMatches;
	}

	bool TestClipCleared(FAutomationTestBase* Test, const TCHAR* What, const FMockCursorForLockTest& MockCursor)
	{
		return Test->TestTrue(FString::Printf(TEXT("%s: Lock() was called with null bounds"), What),
			MockCursor.bLockWasCalled && !MockCursor.bHasCapturedBounds);
	}

	/** Swaps a mock cursor into the cursor user for the scope of a test, and restores the user's lock and cursor afterwards. */
	struct FScopedMockCursor
	{
		explicit FScopedMockCursor(const TSharedRef<FSlateUser>& InUser)
			: User(InUser)
			, MockCursor(MakeShared<FMockCursorForLockTest>())
			, OriginalCursor(InUser->GetCursor())
		{
			User->OverrideCursor(MockCursor);
			User->UnlockCursor();
			MockCursor->Reset();
		}

		~FScopedMockCursor()
		{
			User->UnlockCursor();
			User->OverrideCursor(OriginalCursor);
		}

		TSharedRef<FSlateUser> User;
		TSharedRef<FMockCursorForLockTest> MockCursor;
		TSharedPtr<ICursor> OriginalCursor;
	};

	/**
	 * Runs the scope as an embedded application whose focus the test sets, so the rect lock's foreground check doesn't depend on, or change,
	 * the application's activation state. Deactivating the application would dismiss menus and drop input state, and an embedded application
	 * ignores activation changes.
	 */
	struct FScopedEmbeddedAppFocus
	{
		explicit FScopedEmbeddedAppFocus(bool bInHasFocus)
			: bWasEmbedded(GUELibraryOverrideSettings.bIsEmbedded)
		{
			bHasFocus = bInHasFocus;
			GUELibraryOverrideSettings.bIsEmbedded = true;
			FApp::SetHasFocusFunction(&HasFocus);
		}

		~FScopedEmbeddedAppFocus()
		{
			// Every desktop platform installs this function at startup, and FApp doesn't expose the current one
			FApp::SetHasFocusFunction(&FPlatformApplicationMisc::IsThisApplicationForeground);
			GUELibraryOverrideSettings.bIsEmbedded = bWasEmbedded;
		}

		void SetHasFocus(bool bInHasFocus)
		{
			bHasFocus = bInHasFocus;
		}

	private:
		static bool HasFocus()
		{
			return bHasFocus;
		}

		static inline bool bHasFocus = true;
		bool bWasEmbedded;
	};

	/** Sets the application's activation through the platform message handler, and restores the state the test found when the scope ends. */
	struct FScopedApplicationActivation
	{
		explicit FScopedApplicationActivation(bool bActive)
			: bWasActive(FSlateApplication::Get().IsActive())
		{
			Set(bActive);
		}

		~FScopedApplicationActivation()
		{
			Set(bWasActive);
		}

		void Set(bool bActive)
		{
			FSlateApplication::Get().OnApplicationActivationChanged(bActive);
		}

	private:
		bool bWasActive;
	};

	/** Creates a window whose native window reports itself as foreground, so a widget lock inside it applies. */
	TSharedRef<SWindow> MakeCursorLockTestWindow(const TSharedRef<SWidget>& Content)
	{
		TSharedRef<SWindow> TestWindow = SNew(SWindow)
			.UseOSWindowBorder(false)
			.ClientSize(FVector2f(100.0f, 100.0f))
			.ScreenPosition(FVector2f(WindowOriginX, WindowOriginY))
			.AutoCenter(EAutoCenter::None)
			.CreateTitleBar(false)
			.SizingRule(ESizingRule::FixedSize)
			.SupportsMaximize(false)
			.SupportsMinimize(false)
			.HasCloseButton(false)
			[
				Content
			];
		TestWindow->SetNativeWindow(MakeShared<FMockForegroundWindow>());
		FSlateApplication::Get().ForceRedrawWindow(TestWindow);
		return TestWindow;
	}

	constexpr EAutomationTestFlags SlateUserCursorLockTestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext |
		EAutomationTestFlags::ProgramContext | EAutomationTestFlags::LowPriority | EAutomationTestFlags::EngineFilter;

}

namespace UE::Slate::Test
{
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateUserCursorLockBorderlessTest, "Slate.User.CursorLock.Borderless", SlateUserCursorLockTestFlags)

	bool FSlateUserCursorLockBorderlessTest::RunTest(const FString& Parameters)
	{
		return RunCursorLockRoundingTestsForWindowConfig(this, /*bUseOSWindowBorder*/ false, "Borderless");
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateUserCursorLockBorderedTest, "Slate.User.CursorLock.Bordered", SlateUserCursorLockTestFlags)

	bool FSlateUserCursorLockBorderedTest::RunTest(const FString& Parameters)
	{
		return RunCursorLockRoundingTestsForWindowConfig(this, /*bUseOSWindowBorder*/ true, "Bordered");
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateUserCursorLockRectTest, "Slate.User.CursorLock.Rect", SlateUserCursorLockTestFlags)

	bool FSlateUserCursorLockRectTest::RunTest(const FString& Parameters)
	{
		if (!TestTrue(TEXT("FSlateApplication is initialized"), FSlateApplication::IsInitialized()))
		{
			return false;
		}

		TSharedPtr<FSlateUser> CursorUser = FSlateApplication::Get().GetCursorUser();
		if (!TestNotNull(TEXT("Cursor user"), CursorUser.Get()))
		{
			return false;
		}

		{
			FScopedEmbeddedAppFocus AppFocus(/*bHasFocus*/ true);
			FScopedMockCursor Scope(CursorUser.ToSharedRef());
			FMockCursorForLockTest& MockCursor = *Scope.MockCursor;

			// Fractional edges round inward so the clip stays inside the rect
			CursorUser->LockCursorToRect(FSlateRect(100.4f, 200.6f, 300.6f, 400.4f));
			TestClipRectEquals(this, TEXT("Rect lock"), MockCursor, 101, 201, 300, 400);
			TestTrue(TEXT("Rect lock: IsCursorLocked"), CursorUser->IsCursorLocked());

			MockCursor.Reset();
			CursorUser->LockCursorToRect(FSlateRect(100.4f, 200.6f, 300.6f, 400.4f));
			TestFalse(TEXT("Unchanged rect: Lock() isn't called again"), MockCursor.bLockWasCalled);

			MockCursor.Reset();
			CursorUser->UpdateCursor();
			TestFalse(TEXT("UpdateCursor keeps the rect lock: Lock() isn't called"), MockCursor.bLockWasCalled);
			TestTrue(TEXT("UpdateCursor keeps the rect lock: IsCursorLocked"), CursorUser->IsCursorLocked());

			MockCursor.Reset();
			CursorUser->LockCursorToRect(FSlateRect(10.0f, 20.0f, 30.0f, 40.0f));
			TestClipRectEquals(this, TEXT("Changed rect"), MockCursor, 10, 20, 30, 40);

			MockCursor.Reset();
			CursorUser->UnlockCursor();
			TestClipCleared(this, TEXT("UnlockCursor"), MockCursor);
			TestFalse(TEXT("UnlockCursor: IsCursorLocked"), CursorUser->IsCursorLocked());

			// The clip isn't applied while another application has focus, and a rect lock held at that point is released
			CursorUser->LockCursorToRect(FSlateRect(10.0f, 20.0f, 30.0f, 40.0f));
			AppFocus.SetHasFocus(false);
			MockCursor.Reset();
			CursorUser->LockCursorToRect(FSlateRect(10.0f, 20.0f, 30.0f, 40.0f));
			TestClipCleared(this, TEXT("Unfocused application, held lock"), MockCursor);
			TestFalse(TEXT("Unfocused application: IsCursorLocked"), CursorUser->IsCursorLocked());

			MockCursor.Reset();
			CursorUser->LockCursorToRect(FSlateRect(10.0f, 20.0f, 30.0f, 40.0f));
			TestFalse(TEXT("Unfocused application, no lock held: Lock() isn't called"), MockCursor.bLockWasCalled);

			AppFocus.SetHasFocus(true);
			MockCursor.Reset();
			CursorUser->LockCursorToRect(FSlateRect(10.0f, 20.0f, 30.0f, 40.0f));
			TestClipRectEquals(this, TEXT("Refocused application"), MockCursor, 10, 20, 30, 40);
		}

		// Outside an embedded application the check follows the application's activation, which is left as the test found it
		if (!GUELibraryOverrideSettings.bIsEmbedded)
		{
			FScopedMockCursor Scope(CursorUser.ToSharedRef());
			FMockCursorForLockTest& MockCursor = *Scope.MockCursor;

			CursorUser->LockCursorToRect(FSlateRect(10.0f, 20.0f, 30.0f, 40.0f));
			if (FSlateApplication::Get().IsActive())
			{
				TestClipRectEquals(this, TEXT("Active application"), MockCursor, 10, 20, 30, 40);
			}
			else
			{
				TestFalse(TEXT("Inactive application: Lock() isn't called"), MockCursor.bLockWasCalled);
			}
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateUserCursorLockRectNoWholePixelTest, "Slate.User.CursorLock.RectNoWholePixel", SlateUserCursorLockTestFlags)

	bool FSlateUserCursorLockRectNoWholePixelTest::RunTest(const FString& Parameters)
	{
		if (!TestTrue(TEXT("FSlateApplication is initialized"), FSlateApplication::IsInitialized()))
		{
			return false;
		}

		TSharedPtr<FSlateUser> CursorUser = FSlateApplication::Get().GetCursorUser();
		if (!TestNotNull(TEXT("Cursor user"), CursorUser.Get()))
		{
			return false;
		}

		// The refused rect reports an ensure, once per session
		AddExpectedError(TEXT("Ensure condition failed"), EAutomationExpectedErrorFlags::Contains, -1);
		AddExpectedError(TEXT("Attempting to LockCursorToRect()"), EAutomationExpectedErrorFlags::Contains, -1);
		AddExpectedError(TEXT("Handled ensure"), EAutomationExpectedErrorFlags::Contains, -1);
		AddExpectedError(TEXT("Stack:"), EAutomationExpectedErrorFlags::Contains, -1);
		AddExpectedError(TEXT("\\[Callstack\\]"), EAutomationExpectedErrorFlags::Contains, -1);
		AddExpectedError(TEXT("^$"), EAutomationExpectedErrorFlags::Contains, -1);

		{
			FScopedEmbeddedAppFocus AppFocus(/*bHasFocus*/ true);
			FScopedMockCursor Scope(CursorUser.ToSharedRef());
			FMockCursorForLockTest& MockCursor = *Scope.MockCursor;

			// Rounding inward leaves no whole pixel, and the platform cursors can't clip to an inverted rect
			CursorUser->LockCursorToRect(FSlateRect(100.2f, 200.2f, 100.8f, 200.8f));
			TestFalse(TEXT("Sub-pixel rect: Lock() isn't called"), MockCursor.bLockWasCalled);
			TestFalse(TEXT("Sub-pixel rect: IsCursorLocked"), CursorUser->IsCursorLocked());

			// A refused rect leaves a held lock alone
			CursorUser->LockCursorToRect(FSlateRect(10.0f, 20.0f, 30.0f, 40.0f));
			MockCursor.Reset();
			CursorUser->LockCursorToRect(FSlateRect(10.2f, 20.0f, 10.8f, 40.0f));
			TestFalse(TEXT("Sub-pixel width with a lock held: Lock() isn't called"), MockCursor.bLockWasCalled);
			TestTrue(TEXT("Sub-pixel width with a lock held: IsCursorLocked"), CursorUser->IsCursorLocked());
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateUserCursorLockRectCursorSwapTest, "Slate.User.CursorLock.RectCursorSwap", SlateUserCursorLockTestFlags)

	bool FSlateUserCursorLockRectCursorSwapTest::RunTest(const FString& Parameters)
	{
		if (!TestTrue(TEXT("FSlateApplication is initialized"), FSlateApplication::IsInitialized()))
		{
			return false;
		}

		TSharedPtr<FSlateUser> CursorUser = FSlateApplication::Get().GetCursorUser();
		if (!TestNotNull(TEXT("Cursor user"), CursorUser.Get()))
		{
			return false;
		}

		{
			FScopedEmbeddedAppFocus AppFocus(/*bHasFocus*/ true);
			FScopedMockCursor Scope(CursorUser.ToSharedRef());
			FMockCursorForLockTest& FirstCursor = *Scope.MockCursor;
			const TSharedRef<FMockCursorForLockTest> SecondCursorRef = MakeShared<FMockCursorForLockTest>();
			FMockCursorForLockTest& SecondCursor = *SecondCursorRef;

			// Swapping cursors the way UsePlatformCursorForCursorUser does, then repeating the rect, moves the lock to the new cursor
			CursorUser->LockCursorToRect(FSlateRect(10.0f, 20.0f, 30.0f, 40.0f));
			CursorUser->OverrideCursor(SecondCursorRef);
			FirstCursor.Reset();
			CursorUser->LockCursorToRect(FSlateRect(10.0f, 20.0f, 30.0f, 40.0f));
			TestClipRectEquals(this, TEXT("Same rect after a cursor swap"), SecondCursor, 10, 20, 30, 40);
			TestClipCleared(this, TEXT("Same rect after a cursor swap, replaced cursor"), FirstCursor);

			// UpdateCursor moves the lock without another call
			CursorUser->OverrideCursor(Scope.MockCursor);
			FirstCursor.Reset();
			SecondCursor.Reset();
			CursorUser->UpdateCursor();
			TestClipRectEquals(this, TEXT("UpdateCursor after a cursor swap"), FirstCursor, 10, 20, 30, 40);
			TestClipCleared(this, TEXT("UpdateCursor after a cursor swap, replaced cursor"), SecondCursor);

			FirstCursor.Reset();
			CursorUser->UpdateCursor();
			TestFalse(TEXT("UpdateCursor once the lock has moved: Lock() isn't called"), FirstCursor.bLockWasCalled);

			// UnlockCursor releases the replaced cursor's clip as well
			CursorUser->OverrideCursor(SecondCursorRef);
			FirstCursor.Reset();
			SecondCursor.Reset();
			CursorUser->UnlockCursor();
			TestClipCleared(this, TEXT("UnlockCursor after a cursor swap"), SecondCursor);
			TestClipCleared(this, TEXT("UnlockCursor after a cursor swap, replaced cursor"), FirstCursor);
			TestFalse(TEXT("UnlockCursor after a cursor swap: IsCursorLocked"), CursorUser->IsCursorLocked());
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateUserCursorLockRectReleaseMouseLockTest, "Slate.User.CursorLock.RectReleaseMouseLock",
		SlateUserCursorLockTestFlags)

	bool FSlateUserCursorLockRectReleaseMouseLockTest::RunTest(const FString& Parameters)
	{
		if (!TestTrue(TEXT("FSlateApplication is initialized"), FSlateApplication::IsInitialized()))
		{
			return false;
		}

		TSharedPtr<FSlateUser> CursorUser = FSlateApplication::Get().GetCursorUser();
		if (!TestNotNull(TEXT("Cursor user"), CursorUser.Get()))
		{
			return false;
		}

		// ProcessReply applies a reply's mouse lock only while the application is active, and an embedded application ignores activation changes
		if (GUELibraryOverrideSettings.bIsEmbedded)
		{
			AddInfo(TEXT("Skipped: the application is embedded"));
			return true;
		}

		TSharedRef<STestWidgetWithKnownSize> TestWidget = SNew(STestWidgetWithKnownSize)
			.DesiredWidth(100.0f)
			.DesiredHeight(100.0f);
		TSharedRef<SWindow> TestWindow = MakeCursorLockTestWindow(TestWidget);

		const bool bWasFastWidgetPathEnabled = GSlateFastWidgetPath;
		GSlateFastWidgetPath = true;

		{
			FScopedApplicationActivation Activation(/*bActive*/ true);
			FScopedEmbeddedAppFocus AppFocus(/*bHasFocus*/ true);
			FScopedMockCursor Scope(CursorUser.ToSharedRef());
			FMockCursorForLockTest& MockCursor = *Scope.MockCursor;
			const int32 UserIndex = CursorUser->GetUserIndex();

			// A game viewport whose lock mode isn't DoNotLock sends LockMouseToWidget on every mouse down and ReleaseMouseLock on mouse up with
			// a visible cursor, so neither reply may release a rect lock
			CursorUser->LockCursorToRect(FSlateRect(10.0f, 20.0f, 30.0f, 40.0f));
			MockCursor.Reset();
			FSlateApplication::Get().ProcessReply(FWidgetPath(), FReply::Handled().LockMouseToWidget(TestWidget), nullptr, nullptr, UserIndex);
			TestFalse(TEXT("LockMouseToWidget reply: Lock() isn't called"), MockCursor.bLockWasCalled);
			TestTrue(TEXT("LockMouseToWidget reply: rect lock is kept"), CursorUser->IsCursorLockedToRect());

			MockCursor.Reset();
			FSlateApplication::Get().ProcessReply(FWidgetPath(), FReply::Handled().ReleaseMouseLock(), nullptr, nullptr, UserIndex);
			TestFalse(TEXT("ReleaseMouseLock reply: Lock() isn't called"), MockCursor.bLockWasCalled);
			TestTrue(TEXT("ReleaseMouseLock reply: IsCursorLocked"), CursorUser->IsCursorLocked());

			MockCursor.Reset();
			CursorUser->LockCursorToRect(FSlateRect(10.0f, 20.0f, 30.0f, 40.0f));
			TestFalse(TEXT("Same rect after the replies: Lock() isn't called"), MockCursor.bLockWasCalled);

			MockCursor.Reset();
			FSlateApplication::Get().ResetToDefaultPointerInputSettings();
			TestClipCleared(this, TEXT("ResetToDefaultPointerInputSettings"), MockCursor);
			TestFalse(TEXT("ResetToDefaultPointerInputSettings: IsCursorLocked"), CursorUser->IsCursorLocked());

			// Without a rect lock, the reply locks to its widget as before
			const FSlateRect WidgetRect = TestWidget->GetCachedGeometry().GetLayoutBoundingRect();
			MockCursor.Reset();
			FSlateApplication::Get().ProcessReply(FWidgetPath(), FReply::Handled().LockMouseToWidget(TestWidget), nullptr, nullptr, UserIndex);
			TestClipRectEquals(this, TEXT("LockMouseToWidget reply without a rect lock"), MockCursor,
				FMath::RoundToPositiveInfinity(WidgetRect.Left), FMath::RoundToPositiveInfinity(WidgetRect.Top),
				FMath::RoundToNegativeInfinity(WidgetRect.Right), FMath::RoundToNegativeInfinity(WidgetRect.Bottom));
			TestTrue(TEXT("LockMouseToWidget reply without a rect lock: IsCursorLocked"), CursorUser->IsCursorLocked());
			TestFalse(TEXT("LockMouseToWidget reply without a rect lock: IsCursorLockedToRect"), CursorUser->IsCursorLockedToRect());

			MockCursor.Reset();
			FSlateApplication::Get().ProcessReply(FWidgetPath(), FReply::Handled().ReleaseMouseLock(), nullptr, nullptr, UserIndex);
			TestClipCleared(this, TEXT("ReleaseMouseLock reply after the reply's widget lock"), MockCursor);
			TestFalse(TEXT("ReleaseMouseLock reply after the reply's widget lock: IsCursorLocked"), CursorUser->IsCursorLocked());
		}

		FSlateApplication::Get().DestroyWindowImmediately(TestWindow);
		GSlateFastWidgetPath = bWasFastWidgetPathEnabled;

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateUserCursorLockRectAppDeactivationTest, "Slate.User.CursorLock.RectAppDeactivation",
		SlateUserCursorLockTestFlags)

	bool FSlateUserCursorLockRectAppDeactivationTest::RunTest(const FString& Parameters)
	{
		if (!TestTrue(TEXT("FSlateApplication is initialized"), FSlateApplication::IsInitialized()))
		{
			return false;
		}

		TSharedPtr<FSlateUser> CursorUser = FSlateApplication::Get().GetCursorUser();
		if (!TestNotNull(TEXT("Cursor user"), CursorUser.Get()))
		{
			return false;
		}

		// An embedded application ignores activation changes
		if (GUELibraryOverrideSettings.bIsEmbedded)
		{
			AddInfo(TEXT("Skipped: the application is embedded"));
			return true;
		}

		{
			// Linux deactivates the application without deactivating its windows, so this is the only notification it gets
			FScopedApplicationActivation Activation(/*bActive*/ true);
			FScopedMockCursor Scope(CursorUser.ToSharedRef());
			FMockCursorForLockTest& MockCursor = *Scope.MockCursor;

			CursorUser->LockCursorToRect(FSlateRect(10.0f, 20.0f, 30.0f, 40.0f));
			TestClipRectEquals(this, TEXT("Rect lock"), MockCursor, 10, 20, 30, 40);

			MockCursor.Reset();
			Activation.Set(false);
			TestClipCleared(this, TEXT("Application deactivation"), MockCursor);
			TestFalse(TEXT("Application deactivation: IsCursorLocked"), CursorUser->IsCursorLocked());

			Activation.Set(true);
			TestFalse(TEXT("Application reactivation: IsCursorLocked"), CursorUser->IsCursorLocked());
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateUserCursorLockRectAndWidgetTest, "Slate.User.CursorLock.RectAndWidget", SlateUserCursorLockTestFlags)

	bool FSlateUserCursorLockRectAndWidgetTest::RunTest(const FString& Parameters)
	{
		if (!TestTrue(TEXT("FSlateApplication is initialized"), FSlateApplication::IsInitialized()))
		{
			return false;
		}

		TSharedPtr<FSlateUser> CursorUser = FSlateApplication::Get().GetCursorUser();
		if (!TestNotNull(TEXT("Cursor user"), CursorUser.Get()))
		{
			return false;
		}

		TSharedRef<STestWidgetWithKnownSize> TestWidget = SNew(STestWidgetWithKnownSize)
			.DesiredWidth(100.0f)
			.DesiredHeight(100.0f);

		TSharedRef<SWindow> TestWindow = MakeCursorLockTestWindow(TestWidget);

		const bool bWasFastWidgetPathEnabled = GSlateFastWidgetPath;
		GSlateFastWidgetPath = true;

		{
			FScopedEmbeddedAppFocus AppFocus(/*bHasFocus*/ true);
			FScopedMockCursor Scope(CursorUser.ToSharedRef());
			FMockCursorForLockTest& MockCursor = *Scope.MockCursor;

			const FSlateRect WidgetRect = TestWidget->GetCachedGeometry().GetLayoutBoundingRect();
			const int32 WidgetLeft = FMath::RoundToPositiveInfinity(WidgetRect.Left);
			const int32 WidgetTop = FMath::RoundToPositiveInfinity(WidgetRect.Top);
			const int32 WidgetRight = FMath::RoundToNegativeInfinity(WidgetRect.Right);
			const int32 WidgetBottom = FMath::RoundToNegativeInfinity(WidgetRect.Bottom);

			CursorUser->LockCursor(TestWidget);
			TestClipRectEquals(this, TEXT("Widget lock"), MockCursor, WidgetLeft, WidgetTop, WidgetRight, WidgetBottom);
			TestTrue(TEXT("Widget lock: IsCursorLocked"), CursorUser->IsCursorLocked());

			MockCursor.Reset();
			FSlateApplication::Get().ProcessReply(FWidgetPath(), FReply::Handled().ReleaseMouseLock(), nullptr, nullptr, CursorUser->GetUserIndex());
			TestClipCleared(this, TEXT("ReleaseMouseLock reply after widget lock"), MockCursor);
			TestFalse(TEXT("ReleaseMouseLock reply after widget lock: IsCursorLocked"), CursorUser->IsCursorLocked());

			MockCursor.Reset();
			CursorUser->LockCursor(TestWidget);
			TestClipRectEquals(this, TEXT("Widget lock again"), MockCursor, WidgetLeft, WidgetTop, WidgetRight, WidgetBottom);

			MockCursor.Reset();
			CursorUser->LockCursorToRect(FSlateRect(500.0f, 600.0f, 700.0f, 800.0f));
			TestClipRectEquals(this, TEXT("Rect lock replaces widget lock"), MockCursor, 500, 600, 700, 800);

			MockCursor.Reset();
			CursorUser->LockCursor(TestWidget);
			TestClipRectEquals(this, TEXT("Widget lock replaces rect lock"), MockCursor, WidgetLeft, WidgetTop, WidgetRight, WidgetBottom);

			MockCursor.Reset();
			CursorUser->LockCursorToRect(FSlateRect(500.0f, 600.0f, 700.0f, 800.0f));
			TestClipRectEquals(this, TEXT("Rect lock replaces widget lock again"), MockCursor, 500, 600, 700, 800);

			// The replaced widget lock mustn't come back to release the rect lock once its widget is gone
			FSlateApplication::Get().DestroyWindowImmediately(TestWindow);
			MockCursor.Reset();
			CursorUser->UpdateCursor();
			TestFalse(TEXT("Replaced widget lock: Lock() isn't called when its widget goes away"), MockCursor.bLockWasCalled);
			TestTrue(TEXT("Replaced widget lock: rect lock is kept"), CursorUser->IsCursorLocked());

			MockCursor.Reset();
			CursorUser->UnlockCursor();
			TestClipCleared(this, TEXT("UnlockCursor after rect lock"), MockCursor);
			TestFalse(TEXT("UnlockCursor after rect lock: IsCursorLocked"), CursorUser->IsCursorLocked());
		}

		GSlateFastWidgetPath = bWasFastWidgetPathEnabled;

		return true;
	}
} // namespace UE::Slate::Test

#endif // WITH_AUTOMATION_WORKER && PLATFORM_DESKTOP
