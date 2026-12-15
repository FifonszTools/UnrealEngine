// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "Blueprint/ScriptExceptionCapture.h"
#include "Misc/AutomationTest.h"
#include "NavLogTypes.h"
#include "SlateDebuggerSubsystem.h"
#include "SlateDebuggerTestPermissionProvider.h"
#include "ToolsetCore/ToolsetProvider.h"
#include "ToolsetRegistry/ToolsetRegistry.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_SLATE_DEBUGGING
#include "Debugging/SlateDebugging.h"
#include "Features/IModularFeatures.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Application/SlateUser.h"
#include "Input/CursorReply.h"
#include "Input/Events.h"
#include "Input/HittestGrid.h"
#include "Input/NavigationReply.h"
#include "InputCoreTypes.h"
#include "Layout/ArrangedChildren.h"
#include "Layout/ArrangedWidget.h"
#include "Layout/WidgetPath.h"
#include "SlateDebuggerFocusContextProvider.h"
#include "SlateNavigationRecorder.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Layout/SSpacer.h"
#include "Widgets/SBoxPanel.h"
#endif

#if WITH_SLATE_DEBUGGING
namespace UE::SlateDebugger::Tests
{
	const TCHAR* const TestContextSource = TEXT("SlateDebuggerTest");

	class FTestFocusContextProvider final : public ISlateDebuggerFocusContextProvider
	{
	public:
		virtual void GatherFocusContext(int32 UserIndex, TArray<FNavLogContextEntry>& OutContext) const override
		{
			FNavLogContextEntry& Entry = OutContext.AddDefaulted_GetRef();
			Entry.Source = TestContextSource;
			Entry.Key = TEXT("UserIndex");
			Entry.Value = FString::FromInt(UserIndex);
		}
	};
}
#endif

BEGIN_DEFINE_SPEC(
	FSlateDebuggerSubsystemTest,
	"Editor.SlateDebugger.Navigation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter | EAutomationTestFlags::CriticalPriority)

#if WITH_SLATE_DEBUGGING
UE::SlateDebugger::Tests::FTestFocusContextProvider ContextProvider;

/** Arranged path with empty geometry; the recorder only reads which widgets are on it. */
FWidgetPath MakeWidgetPath(const TArray<TSharedRef<SWidget>>& RootToLeaf);

/**
 * Stand ins for FSlateApplication's own broadcasts. Reaching them for real needs a visible window and
 * platform input; broadcasting here exercises everything the recorder owns, which is the bindings and handlers.
 */
void SimulateFocusReceived(const TSharedRef<SWidget>& Widget, EFocusCause Cause = EFocusCause::SetDirectly, int32 UserIndex = 0);
void SimulateNavigation(const TSharedRef<SWidget>& Source, const TSharedRef<SWidget>& Destination, EUINavigation Direction, int32 UserIndex = 0);
void SimulateKeyDown(const FKey& Key, const TSharedRef<SWidget>& Handler, int32 UserIndex = 0);

bool HasTestContext(const TArray<FNavLogContextEntry>& Context) const;
#endif

END_DEFINE_SPEC(FSlateDebuggerSubsystemTest)

#if WITH_SLATE_DEBUGGING
FWidgetPath FSlateDebuggerSubsystemTest::MakeWidgetPath(const TArray<TSharedRef<SWidget>>& RootToLeaf)
{
	FArrangedChildren Arranged(EVisibility::All);
	for (const TSharedRef<SWidget>& Widget : RootToLeaf)
	{
		Arranged.AddWidget(FArrangedWidget(Widget, FGeometry()));
	}
	return FWidgetPath(nullptr, Arranged);
}

void FSlateDebuggerSubsystemTest::SimulateFocusReceived(const TSharedRef<SWidget>& Widget, EFocusCause Cause, int32 UserIndex)
{
	FSlateDebugging::BroadcastFocusReceived(FFocusEvent(Cause, static_cast<uint32>(UserIndex)), FWeakWidgetPath(), nullptr, MakeWidgetPath({ Widget }), Widget);
}

void FSlateDebuggerSubsystemTest::SimulateNavigation(const TSharedRef<SWidget>& Source, const TSharedRef<SWidget>& Destination, EUINavigation Direction, int32 UserIndex)
{
	const FNavigationEvent NavigationEvent(FModifierKeysState(), UserIndex, Direction, ENavigationGenesis::Keyboard);
	FSlateDebugging::BroadcastAttemptNavigation(NavigationEvent, FNavigationReply::Explicit(Destination), MakeWidgetPath({ Source }), Destination, ESlateDebuggingNavigationMethod::Explicit);
}

void FSlateDebuggerSubsystemTest::SimulateKeyDown(const FKey& Key, const TSharedRef<SWidget>& Handler, int32 UserIndex)
{
	const FKeyEvent KeyEvent(Key, FModifierKeysState(), static_cast<uint32>(UserIndex), /*bIsRepeat*/ false, /*CharacterCode*/ 0, /*KeyCode*/ 0);
	FSlateDebugging::FScopeProcessInputEvent ProcessScope(ESlateDebuggingInputEvent::KeyDown, KeyEvent);
	FSlateDebugging::BroadcastInputEvent(ESlateDebuggingInputEvent::KeyDown, &KeyEvent, FReply::Handled(), Handler);
}

bool FSlateDebuggerSubsystemTest::HasTestContext(const TArray<FNavLogContextEntry>& Context) const
{
	return Context.ContainsByPredicate([](const FNavLogContextEntry& Entry)
	{
		return Entry.Source == UE::SlateDebugger::Tests::TestContextSource;
	});
}
#endif

void FSlateDebuggerSubsystemTest::Define()
{
#if WITH_SLATE_DEBUGGING
	Describe("FocusRecording", [this]()
	{
		BeforeEach([this]()
		{
			USlateDebuggerSubsystem::Get()->StartFocusRecording(/*bCaptureCallstack*/ false, /*bCaptureContext*/ false, /*BufferSize*/ 256);
		});

		AfterEach([this]()
		{
			USlateDebuggerSubsystem::Get()->StopFocusRecording();
			USlateDebuggerSubsystem::Get()->ClearFocusLog();
		});

		It("Records a focus change with its widget path, which queries can omit", [this]()
		{
			const TSharedRef<SVerticalBox> Root = SNew(SVerticalBox);
			const TSharedRef<SButton> Leaf = SNew(SButton);
			FSlateDebugging::BroadcastFocusReceived(FFocusEvent(EFocusCause::SetDirectly, 0), FWeakWidgetPath(), nullptr, MakeWidgetPath({ Root, Leaf }), Leaf);

			TArray<FNavLogRecord> Events = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("FocusReceived"));
			TestEqual(TEXT("One FocusReceived"), Events.Num(), 1);
			if (Events.Num() == 1)
			{
				TestEqual(TEXT("Focused widget"), Events[0].NewWidget.ClassName, FString(TEXT("SButton")));
				TestEqual(TEXT("Cause"), Events[0].FocusCause, FString(TEXT("SetDirectly")));
				TestEqual(TEXT("User"), Events[0].UserIndex, 0);
				TestTrue(TEXT("Compact path ends at the focused widget"), Events[0].NewWidgetPath.Num() > 0 && Events[0].NewWidgetPath.Last().ClassName == TEXT("SButton"));

				const FFocusPathResult Detail = USlateDebuggerSubsystem::Get()->GetFocusEventDetail(Events[0].Seq);
				TestEqual(TEXT("Detail keeps the full path"), Detail.FocusRecord.NewWidgetPath.Num(), 2);
				if (Detail.FocusRecord.NewWidgetPath.Num() == 2)
				{
					TestEqual(TEXT("Path starts at the root"), Detail.FocusRecord.NewWidgetPath[0].ClassName, FString(TEXT("SVerticalBox")));
				}
			}

			TArray<FNavLogRecord> Lean = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT(""), TEXT(""), -1, 50, /*bIncludePath*/ false);
			TestTrue(TEXT("Path omitted, leaf kept"), Lean.Num() == 1 && Lean[0].NewWidgetPath.IsEmpty() && Lean[0].NewWidget.ClassName == TEXT("SButton"));
		});

		It("Records an attempted navigation with its hit-test candidates", [this]()
		{
			const TSharedRef<SButton> Source = SNew(SButton);
			const TSharedRef<SCheckBox> Destination = SNew(SCheckBox);
			const TSharedRef<SSpacer> Rejected = SNew(SSpacer);

			FHittestGrid::FDebuggingFindNextFocusableWidgetArgs Search{ FArrangedWidget(Source, FGeometry()), EUINavigation::Down, FNavigationReply::Escape(), FArrangedWidget(Source, FGeometry()), 0, Destination };
			Search.IntermediateResults.Emplace(Rejected, HittestGridDebuggingText::DoesNotIntersect);
			Search.IntermediateResults.Emplace(Destination, HittestGridDebuggingText::Valid);
			FHittestGrid::OnFindNextFocusableWidgetExecuted.Broadcast(nullptr, Search);
			SimulateNavigation(Source, Destination, EUINavigation::Down);
			// Carries no payload; its effect shows up as a FocusReceived with cause Navigation.
			FSlateDebugging::BroadcastExecuteNavigation();

			TArray<FNavLogRecord> Events = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("AttemptNavigation"));
			TestEqual(TEXT("One AttemptNavigation"), Events.Num(), 1);
			if (Events.Num() == 1)
			{
				TestEqual(TEXT("Direction"), Events[0].NavDirection, FString(TEXT("Down")));
				TestEqual(TEXT("Source"), Events[0].SourceWidget.ClassName, FString(TEXT("SButton")));
				TestEqual(TEXT("Destination"), Events[0].DestinationWidget.ClassName, FString(TEXT("SCheckBox")));
				TestEqual(TEXT("Both candidates"), Events[0].NavCandidates.Num(), 2);
				if (Events[0].NavCandidates.Num() == 2)
				{
					TestFalse(TEXT("Rejected candidate is not the winner"), Events[0].NavCandidates[0].bIsWinner);
					TestFalse(TEXT("Rejected candidate keeps its reason"), Events[0].NavCandidates[0].Reason.IsEmpty());
					TestTrue(TEXT("Destination is the winner"), Events[0].NavCandidates[1].bIsWinner);
				}
			}
			TestEqual(TEXT("ExecuteNavigation is not recorded"), USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("ExecuteNavigation")).Num(), 0);
		});

		It("Ignores everything once recording has stopped", [this]()
		{
			USlateDebuggerSubsystem::Get()->StopFocusRecording();

			const TSharedRef<SButton> Button = SNew(SButton);
			SimulateKeyDown(EKeys::Down, Button);
			SimulateNavigation(Button, Button, EUINavigation::Down);
			SimulateFocusReceived(Button);

			TestEqual(TEXT("Nothing recorded"), USlateDebuggerSubsystem::Get()->GetFocusLogStatus().RecordCount, 0);
		});

		It("Reports status, clears the log and restarts sequence numbers on start", [this]()
		{
			SimulateFocusReceived(SNew(SButton));
			SimulateFocusReceived(SNew(SCheckBox));

			FNavLogStatus Status = USlateDebuggerSubsystem::Get()->GetFocusLogStatus();
			TestTrue(TEXT("Recording"), Status.bRecording);
			TestEqual(TEXT("Two records"), Status.RecordCount, 2);
			TestTrue(TEXT("Timestamps set"), Status.LastTimeSeconds >= Status.FirstTimeSeconds && Status.LastTimeSeconds > 0.0);

			USlateDebuggerSubsystem::Get()->ClearFocusLog();
			Status = USlateDebuggerSubsystem::Get()->GetFocusLogStatus();
			TestEqual(TEXT("Cleared"), Status.RecordCount, 0);
			TestTrue(TEXT("Still recording after clear"), Status.bRecording);
			TestEqual(TEXT("No events after clear"), USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("")).Num(), 0);

			SimulateFocusReceived(SNew(SButton));
			USlateDebuggerSubsystem::Get()->StartFocusRecording(false, false, 256);
			SimulateFocusReceived(SNew(SCheckBox));

			TArray<FNavLogRecord> Events = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT(""));
			TestEqual(TEXT("Earlier events discarded"), Events.Num(), 1);
			if (Events.Num() == 1)
			{
				TestEqual(TEXT("Sequence starts again at 0"), Events[0].Seq, static_cast<int64>(0));
			}
		});

		It("Filters by widget name case insensitively and by user", [this]()
		{
			SimulateFocusReceived(SNew(SCheckBox), EFocusCause::Navigation, 0);
			SimulateFocusReceived(SNew(SSpacer), EFocusCause::Navigation, 1);

			TArray<FNavLogRecord> Events = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT("sCHECKbox"), TEXT(""));
			TestTrue(TEXT("Name matched the check box"), Events.Num() == 1 && Events[0].NewWidget.ClassName == TEXT("SCheckBox"));

			Events = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT(""), TEXT(""), 1);
			TestTrue(TEXT("User 1 matched the spacer"), Events.Num() == 1 && Events[0].NewWidget.ClassName == TEXT("SSpacer"));
			TestEqual(TEXT("-1 matches every user"), USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT(""), TEXT(""), -1).Num(), 2);
		});

		It("Filters by event type and by focus cause, dropping non-focus records", [this]()
		{
			const TSharedRef<SButton> Old = SNew(SButton);
			const TSharedRef<SCheckBox> New = SNew(SCheckBox);
			const FFocusEvent FocusEvent(EFocusCause::SetDirectly, 0);
			FSlateDebugging::BroadcastFocusChanging(FocusEvent, FWeakWidgetPath(), Old, MakeWidgetPath({ New }), New);
			FSlateDebugging::BroadcastFocusLost(FocusEvent, FWeakWidgetPath(), Old, MakeWidgetPath({ New }), New);
			FSlateDebugging::BroadcastFocusReceived(FocusEvent, FWeakWidgetPath(), Old, MakeWidgetPath({ New }), New);
			SimulateNavigation(Old, New, EUINavigation::Right);

			TArray<FNavLogRecord> Events = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("focuslost"));
			TestEqual(TEXT("One FocusLost"), Events.Num(), 1);
			if (Events.Num() == 1)
			{
				TestTrue(TEXT("Typed FocusLost"), Events[0].EventType == ENavLogEventType::FocusLost);
				TestEqual(TEXT("Lost by the old widget"), Events[0].OldWidget.ClassName, FString(TEXT("SButton")));
			}
			TestEqual(TEXT("Empty type matches all four"), USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("")).Num(), 4);

			SimulateFocusReceived(SNew(SSpacer), EFocusCause::Mouse);
			Events = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT(""), TEXT("mouse"));
			TestTrue(TEXT("Cause matched only the mouse focus"), Events.Num() == 1 && Events[0].NewWidget.ClassName == TEXT("SSpacer"));
			// The three SetDirectly focus records match; the navigation record has no cause and drops out.
			TestEqual(TEXT("Timeline applies the same cause filter"), USlateDebuggerSubsystem::Get()->GetFocusTimeline(200, TEXT(""), TEXT("SetDirectly")).Num(), 3);
		});

		It("Returns newest events first and honours MaxCount", [this]()
		{
			SimulateFocusReceived(SNew(SButton));
			SimulateFocusReceived(SNew(SCheckBox));

			TArray<FNavLogRecord> All = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT(""));
			TestEqual(TEXT("Both events returned"), All.Num(), 2);
			if (All.Num() == 2)
			{
				TestEqual(TEXT("Newest first"), All[0].NewWidget.ClassName, FString(TEXT("SCheckBox")));
				TestTrue(TEXT("Sequence descends"), All[0].Seq > All[1].Seq);
			}

			TArray<FNavLogRecord> Limited = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT(""), TEXT(""), -1, 1);
			TestEqual(TEXT("MaxCount honoured"), Limited.Num(), 1);
			if (Limited.Num() == 1)
			{
				TestEqual(TEXT("Kept the newest"), Limited[0].NewWidget.ClassName, FString(TEXT("SCheckBox")));
			}
		});

		It("Returns the timeline oldest first", [this]()
		{
			const TSharedRef<SButton> Source = SNew(SButton);
			const TSharedRef<SCheckBox> Destination = SNew(SCheckBox);
			SimulateKeyDown(EKeys::Down, Source);
			SimulateNavigation(Source, Destination, EUINavigation::Down);
			SimulateFocusReceived(Destination, EFocusCause::Navigation);

			TArray<FNavLogTimelineEntry> Timeline = USlateDebuggerSubsystem::Get()->GetFocusTimeline();
			TestEqual(TEXT("Three entries"), Timeline.Num(), 3);
			if (Timeline.Num() == 3)
			{
				TestTrue(TEXT("Input first"), Timeline[0].EventType == ENavLogEventType::Input);
				TestEqual(TEXT("Input carries its key"), Timeline[0].KeyName, FString(TEXT("Down")));
				TestTrue(TEXT("Navigation second"), Timeline[1].EventType == ENavLogEventType::AttemptNavigation);
				TestTrue(TEXT("Focus last"), Timeline[2].EventType == ENavLogEventType::FocusReceived);
				TestTrue(TEXT("Sequence ascends"), Timeline[0].Seq < Timeline[1].Seq && Timeline[1].Seq < Timeline[2].Seq);
				TestTrue(TEXT("Focus entry names the focused leaf"), Timeline[2].ToLeaf.StartsWith(TEXT("SCheckBox")));
			}

			TArray<FNavLogTimelineEntry> Capped = USlateDebuggerSubsystem::Get()->GetFocusTimeline(1);
			TestTrue(TEXT("MaxCount keeps the newest"), Capped.Num() == 1 && Capped[0].EventType == ENavLogEventType::FocusReceived);
		});

		It("Reconstructs the causal chain for the Nth most recent focus of a widget", [this]()
		{
			const TSharedRef<SButton> Source = SNew(SButton);
			const TSharedRef<SCheckBox> Target = SNew(SCheckBox);
			SimulateKeyDown(EKeys::Down, Source);
			SimulateNavigation(Source, Target, EUINavigation::Down);
			SimulateFocusReceived(Target, EFocusCause::Navigation);
			SimulateKeyDown(EKeys::Up, Source);
			SimulateNavigation(Source, Target, EUINavigation::Up);
			SimulateFocusReceived(Target, EFocusCause::Navigation);

			const FFocusPathResult Latest = USlateDebuggerSubsystem::Get()->ReconstructFocusPath(TEXT("scheckbox"), 0);
			TestTrue(TEXT("Latest found"), Latest.bFound);
			TestEqual(TEXT("Latest came from navigating up"), Latest.NavigationRecord.NavDirection, FString(TEXT("Up")));
			TestEqual(TEXT("Latest came from the Up key"), Latest.InputRecord.KeyName, FName(TEXT("Up")));
			TestFalse(TEXT("Latest is not ambiguous"), Latest.bCorrelationAmbiguous);

			const FFocusPathResult Previous = USlateDebuggerSubsystem::Get()->ReconstructFocusPath(TEXT("SCheckBox"), 1);
			TestTrue(TEXT("Previous found"), Previous.bFound);
			TestEqual(TEXT("Previous came from navigating down"), Previous.NavigationRecord.NavDirection, FString(TEXT("Down")));
			TestEqual(TEXT("Previous came from the Down key"), Previous.InputRecord.KeyName, FName(TEXT("Down")));

			TestFalse(TEXT("No third occurrence"), USlateDebuggerSubsystem::Get()->ReconstructFocusPath(TEXT("SCheckBox"), 2).bFound);
		});

		It("Keeps detail lookups by seq exact after the buffer evicts", [this]()
		{
			USlateDebuggerSubsystem::Get()->StartFocusRecording(false, false, FNavLogRecorderConfig::MinBufferSize);
			SimulateFocusReceived(SNew(SButton));
			SimulateFocusReceived(SNew(SCheckBox));
			for (int32 Index = 0; Index < FNavLogRecorderConfig::MinBufferSize - 1; ++Index)
			{
				SimulateFocusReceived(SNew(SSpacer));
			}

			TestEqual(TEXT("One record dropped"), USlateDebuggerSubsystem::Get()->GetFocusLogStatus().DroppedCount, 1);
			TestFalse(TEXT("Seq 0 was evicted"), USlateDebuggerSubsystem::Get()->GetFocusEventDetail(0).bFound);

			const FFocusPathResult Detail = USlateDebuggerSubsystem::Get()->GetFocusEventDetail(1);
			TestTrue(TEXT("Seq 1 survives"), Detail.bFound);
			TestEqual(TEXT("Seq 1 is that exact record"), Detail.FocusRecord.Seq, static_cast<int64>(1));
			TestEqual(TEXT("Seq 1 is the check box focus"), Detail.FocusRecord.NewWidget.ClassName, FString(TEXT("SCheckBox")));
		});

		It("Reports the live focus for a user", [this]()
		{
			const FNavLogRecord KeyboardFocus = USlateDebuggerSubsystem::Get()->GetCurrentFocus(-1);
			TestTrue(TEXT("Reported as FocusReceived"), KeyboardFocus.EventType == ENavLogEventType::FocusReceived);
			if (FSlateApplication::IsInitialized())
			{
				TestEqual(TEXT("-1 resolves to the keyboard user"), KeyboardFocus.UserIndex, FSlateApplication::Get().GetUserIndexForKeyboard());
				TestEqual(TEXT("An explicit user is honoured"), USlateDebuggerSubsystem::Get()->GetCurrentFocus(1).UserIndex, 1);
			}
		});

		It("Answers queries before anything is recorded", [this]()
		{
			USlateDebuggerSubsystem::Get()->StopFocusRecording();
			USlateDebuggerSubsystem::Get()->ClearFocusLog();

			TestEqual(TEXT("No records"), USlateDebuggerSubsystem::Get()->GetFocusLogStatus().RecordCount, 0);
			TestEqual(TEXT("No events"), USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("")).Num(), 0);
			TestEqual(TEXT("No timeline"), USlateDebuggerSubsystem::Get()->GetFocusTimeline().Num(), 0);
			TestFalse(TEXT("No path"), USlateDebuggerSubsystem::Get()->ReconstructFocusPath(TEXT("SButton")).bFound);
			TestFalse(TEXT("No detail"), USlateDebuggerSubsystem::Get()->GetFocusEventDetail(0).bFound);

			// The subsystem's buffer has usually been sized by an earlier test; a never-started recorder has not.
			FSlateNavigationRecorder NeverStarted;
			TArray<FNavLogRecord> Records;
			NeverStarted.GetRecordsNewestFirst(Records);
			TestEqual(TEXT("Never-started recorder holds nothing"), Records.Num(), 0);
			TestEqual(TEXT("Never-started recorder reports nothing"), NeverStarted.GetStatus().RecordCount, 0);
		});

		It("Records key and KeyChar input but skips noisy pointer input", [this]()
		{
			const TSharedRef<SButton> Button = SNew(SButton);
			// KeyChar arrives as an FCharacterEvent; reading it as an FKeyEvent crashed.
			const FCharacterEvent CharacterEvent(TEXT('a'), FModifierKeysState(), 0, false);
			{
				FSlateDebugging::FScopeProcessInputEvent ProcessScope(ESlateDebuggingInputEvent::KeyChar, CharacterEvent);
				FSlateDebugging::BroadcastInputEvent(ESlateDebuggingInputEvent::KeyChar, &CharacterEvent, FReply::Handled(), Button);
			}
			FSlateDebugging::BroadcastInputEvent(ESlateDebuggingInputEvent::MouseMove, nullptr, FReply::Unhandled(), Button);
			FSlateDebugging::BroadcastNoReplyInputEvent(ESlateDebuggingInputEvent::MouseEnter, nullptr, Button);
			FSlateDebugging::BroadcastNoReplyInputEvent(ESlateDebuggingInputEvent::MouseLeave, nullptr, Button);
			SimulateKeyDown(EKeys::Enter, Button);

			TArray<FNavLogRecord> Events = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("Input"));
			TestEqual(TEXT("Only the KeyChar and key inputs recorded"), Events.Num(), 2);
			if (Events.Num() == 2)
			{
				TestEqual(TEXT("The key"), Events[0].KeyName, FName(TEXT("Enter")));
				TestTrue(TEXT("KeyChar carries no key name"), Events[1].KeyName.IsNone());
			}
		});

		It("Ignores events from its own tab", [this]()
		{
			const TSharedRef<SVerticalBox> OwnRoot = SNew(SVerticalBox);
			const TSharedRef<SButton> Inside = SNew(SButton);
			OwnRoot->AddSlot()[ Inside ];
			const TSharedRef<SCheckBox> Outside = SNew(SCheckBox);
			FSlateNavigationRecorder& Recorder = USlateDebuggerSubsystem::Get()->GetNavigationRecorder();
			Recorder.SetOwnWindowRoot(OwnRoot);

			const FFocusEvent FocusEvent(EFocusCause::SetDirectly, 0);
			FSlateDebugging::BroadcastFocusReceived(FocusEvent, FWeakWidgetPath(), nullptr, MakeWidgetPath({ OwnRoot, Inside }), Inside);
			// Focus leaving the tab: only the old widget is ours.
			FSlateDebugging::BroadcastFocusLost(FocusEvent, FWeakWidgetPath(), Inside, MakeWidgetPath({ Outside }), Outside);
			SimulateNavigation(Inside, Outside, EUINavigation::Down);
			SimulateKeyDown(EKeys::Enter, Inside);
			const int32 OwnRecords = USlateDebuggerSubsystem::Get()->GetFocusLogStatus().RecordCount;

			SimulateFocusReceived(Outside);
			const int32 AllRecords = USlateDebuggerSubsystem::Get()->GetFocusLogStatus().RecordCount;
			Recorder.ClearOwnWindowRootIf(&OwnRoot.Get());

			TestEqual(TEXT("Nothing from inside the tab"), OwnRecords, 0);
			TestEqual(TEXT("Focus outside the tab is recorded"), AllRecords, 1);
		});

		It("Captures a callstack only when asked", [this]()
		{
			USlateDebuggerSubsystem::Get()->StartFocusRecording(/*bCaptureCallstack*/ true, false, 256);
			SimulateFocusReceived(SNew(SButton));
			TestTrue(TEXT("Callstack when requested"), USlateDebuggerSubsystem::Get()->ReconstructFocusPath(TEXT("SButton")).Callstack.Num() > 0);

			USlateDebuggerSubsystem::Get()->StartFocusRecording(/*bCaptureCallstack*/ false, false, 256);
			SimulateFocusReceived(SNew(SButton));
			TestEqual(TEXT("No callstack otherwise"), USlateDebuggerSubsystem::Get()->ReconstructFocusPath(TEXT("SButton")).Callstack.Num(), 0);
		});

		It("Rejects a buffer size outside the documented range", [this]()
		{
			USlateDebuggerSubsystem::Get()->StopFocusRecording();
			AddExpectedError(TEXT("StartFocusRecording: BufferSize must be between"), EAutomationExpectedErrorFlags::Contains, 0);

			FString BelowMinMessage;
			{
				FScopedScriptExceptionCapture Capture;
				FScopedScriptExceptionCapture::CallWithinScriptContext([]()
				{
					USlateDebuggerSubsystem::Get()->StartFocusRecording(false, false, FNavLogRecorderConfig::MinBufferSize - 1);
				});
				BelowMinMessage = Capture.GetCapturedMessage();
			}
			TestTrue(TEXT("Below the minimum raises"), BelowMinMessage.Contains(TEXT("BufferSize must be between")));
			TestFalse(TEXT("Below the minimum is not recording"), USlateDebuggerSubsystem::Get()->GetFocusLogStatus().bRecording);

			FString AboveMaxMessage;
			{
				FScopedScriptExceptionCapture Capture;
				FScopedScriptExceptionCapture::CallWithinScriptContext([]()
				{
					USlateDebuggerSubsystem::Get()->StartFocusRecording(false, false, FNavLogRecorderConfig::MaxBufferSize + 1);
				});
				AboveMaxMessage = Capture.GetCapturedMessage();
			}
			TestTrue(TEXT("Above the maximum raises"), AboveMaxMessage.Contains(TEXT("BufferSize must be between")));
			TestFalse(TEXT("Above the maximum is not recording"), USlateDebuggerSubsystem::Get()->GetFocusLogStatus().bRecording);

			USlateDebuggerSubsystem::Get()->StartFocusRecording(false, false, FNavLogRecorderConfig::MinBufferSize);
			TestTrue(TEXT("The minimum itself is accepted"), USlateDebuggerSubsystem::Get()->GetFocusLogStatus().bRecording);
		});

		It("Rejects a MaxCount below 1", [this]()
		{
			AddExpectedError(TEXT("MaxCount must be at least 1"), EAutomationExpectedErrorFlags::Contains, 2);

			FString EventsMessage;
			{
				FScopedScriptExceptionCapture Capture;
				FScopedScriptExceptionCapture::CallWithinScriptContext([]()
				{
					USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT(""), TEXT(""), -1, 0);
				});
				EventsMessage = Capture.GetCapturedMessage();
			}
			TestTrue(TEXT("GetFocusEvents raises for 0"), EventsMessage.Contains(TEXT("MaxCount must be at least 1")));

			FString TimelineMessage;
			{
				FScopedScriptExceptionCapture Capture;
				FScopedScriptExceptionCapture::CallWithinScriptContext([]()
				{
					USlateDebuggerSubsystem::Get()->GetFocusTimeline(-1);
				});
				TimelineMessage = Capture.GetCapturedMessage();
			}
			TestTrue(TEXT("GetFocusTimeline raises for -1"), TimelineMessage.Contains(TEXT("MaxCount must be at least 1")));
		});

		It("Rejects an unknown event type or focus cause filter", [this]()
		{
			AddExpectedError(TEXT("Unknown EventTypeFilter"), EAutomationExpectedErrorFlags::Contains, 0);
			AddExpectedError(TEXT("Unknown FocusCauseFilter"), EAutomationExpectedErrorFlags::Contains, 0);

			FString EventTypeMessage;
			{
				FScopedScriptExceptionCapture Capture;
				FScopedScriptExceptionCapture::CallWithinScriptContext([]()
				{
					USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("NotAnEventType"));
				});
				EventTypeMessage = Capture.GetCapturedMessage();
			}
			TestTrue(TEXT("An unknown event type raises"), EventTypeMessage.Contains(TEXT("Unknown EventTypeFilter 'NotAnEventType'")));

			FString CauseMessage;
			{
				FScopedScriptExceptionCapture Capture;
				FScopedScriptExceptionCapture::CallWithinScriptContext([]()
				{
					USlateDebuggerSubsystem::Get()->GetFocusTimeline(200, TEXT(""), TEXT("Keyboard"));
				});
				CauseMessage = Capture.GetCapturedMessage();
			}
			TestTrue(TEXT("Unknown focus cause raises"), CauseMessage.Contains(TEXT("Unknown FocusCauseFilter 'Keyboard'")));

			FScopedScriptExceptionCapture Capture;
			FScopedScriptExceptionCapture::CallWithinScriptContext([]()
			{
				USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("focusreceived"), TEXT("mouse"));
			});
			TestTrue(TEXT("Known names are accepted, case-insensitively"), Capture.GetCapturedMessage().IsEmpty());
		});

		Describe("MouseCaptureAndCursor", [this]()
		{
			BeforeEach([this]()
			{
				// Slate drops a cursor query that repeats the last one; start from one no test repeats.
				FSlateDebugging::BroadcastCursorQuery(nullptr, FCursorReply::Cursor(EMouseCursor::None));
				USlateDebuggerSubsystem::Get()->ClearFocusLog();
			});

			It("Records mouse capture gained and lost with the captor and pointer", [this]()
			{
				const int32 CursorPointer = ETouchIndex::CursorPointerIndex;
				const TSharedRef<SButton> Captor = SNew(SButton);
				FSlateDebugging::BroadcastMouseCapture(1, CursorPointer, Captor);
				FSlateDebugging::BroadcastMouseCaptureLost(1, CursorPointer, Captor);

				TArray<FNavLogRecord> Gained = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("MouseCaptureGained"));
				TArray<FNavLogRecord> Lost = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("MouseCaptureLost"));
				if (TestEqual(TEXT("One capture gained"), Gained.Num(), 1) && TestEqual(TEXT("One capture lost"), Lost.Num(), 1))
				{
					TestEqual(TEXT("Captor"), Gained[0].HandlerWidget.ClassName, FString(TEXT("SButton")));
					TestEqual(TEXT("User"), Gained[0].UserIndex, 1);
					TestEqual(TEXT("Pointer"), Gained[0].PointerIndex, CursorPointer);
					TestEqual(TEXT("Lost by the same widget"), Lost[0].HandlerWidget.WidgetId, Gained[0].HandlerWidget.WidgetId);
					TestTrue(TEXT("Lost after gained"), Lost[0].Seq > Gained[0].Seq);
				}
				TestEqual(TEXT("A name filter matches the captor"), USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT("sbutton"), TEXT("")).Num(), 2);
			});

			It("Records a cursor change with the widget that chose it, the default cursor and a cursor widget", [this]()
			{
				const TSharedRef<SButton> Chooser = SNew(SButton);
				const TSharedRef<SSpacer> CursorWidget = SNew(SSpacer);
				FCursorReply WidgetReply = FCursorReply::Cursor(EMouseCursor::Default);
				WidgetReply.SetCursorWidget(nullptr, CursorWidget);
				FSlateDebugging::BroadcastCursorQuery(Chooser, FCursorReply::Cursor(EMouseCursor::TextEditBeam));
				FSlateDebugging::BroadcastCursorQuery(nullptr, FCursorReply::Cursor(EMouseCursor::Default));
				FSlateDebugging::BroadcastCursorQuery(Chooser, WidgetReply);

				TArray<FNavLogRecord> Events = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("CursorChanged"));
				if (TestEqual(TEXT("Three cursor changes"), Events.Num(), 3))
				{
					TestEqual(TEXT("Cursor type"), Events[2].CursorType, FString(TEXT("TextEditBeam")));
					TestEqual(TEXT("Widget that chose it"), Events[2].HandlerWidget.ClassName, FString(TEXT("SButton")));
					TestEqual(TEXT("The mouse user"), Events[2].UserIndex, FSlateApplication::Get().GetUserIndexForMouse());
					TestEqual(TEXT("Default cursor"), Events[1].CursorType, FString(TEXT("Default")));
					TestTrue(TEXT("No widget chose the default"), Events[1].HandlerWidget.ClassName.IsEmpty());
					TestTrue(TEXT("A cursor widget leaves the type empty"), Events[0].CursorType.IsEmpty());
					TestEqual(TEXT("The cursor widget"), Events[0].NewWidget.ClassName, FString(TEXT("SSpacer")));
				}
			});

			It("Lists capture and cursor events in the timeline with the widget and the cursor type", [this]()
			{
				const TSharedRef<SButton> Captor = SNew(SButton);
				FSlateDebugging::BroadcastMouseCapture(0, ETouchIndex::CursorPointerIndex, Captor);
				FSlateDebugging::BroadcastCursorQuery(Captor, FCursorReply::Cursor(EMouseCursor::Hand));

				TArray<FNavLogTimelineEntry> Timeline = USlateDebuggerSubsystem::Get()->GetFocusTimeline();
				if (TestEqual(TEXT("Two entries"), Timeline.Num(), 2))
				{
					TestTrue(TEXT("Capture first"), Timeline[0].EventType == ENavLogEventType::MouseCaptureGained);
					TestTrue(TEXT("Capture names the captor"), Timeline[0].ToLeaf.StartsWith(TEXT("SButton")));
					TestTrue(TEXT("Cursor second"), Timeline[1].EventType == ENavLogEventType::CursorChanged);
					TestEqual(TEXT("Cursor type"), Timeline[1].CursorType, FString(TEXT("Hand")));
					TestTrue(TEXT("Cursor names the widget that chose it"), Timeline[1].ToLeaf.StartsWith(TEXT("SButton")));
				}
				TestEqual(TEXT("Timeline filters by the new types"), USlateDebuggerSubsystem::Get()->GetFocusTimeline(200, TEXT("CursorChanged")).Num(), 1);
			});

			It("Ignores capture and cursor events from its own tab and once stopped", [this]()
			{
				const TSharedRef<SVerticalBox> OwnRoot = SNew(SVerticalBox);
				const TSharedRef<SButton> Inside = SNew(SButton);
				OwnRoot->AddSlot()[ Inside ];
				FSlateNavigationRecorder& Recorder = USlateDebuggerSubsystem::Get()->GetNavigationRecorder();
				Recorder.SetOwnWindowRoot(OwnRoot);
				FSlateDebugging::BroadcastMouseCapture(0, ETouchIndex::CursorPointerIndex, Inside);
				FSlateDebugging::BroadcastMouseCaptureLost(0, ETouchIndex::CursorPointerIndex, Inside);
				FSlateDebugging::BroadcastCursorQuery(Inside, FCursorReply::Cursor(EMouseCursor::Hand));
				Recorder.ClearOwnWindowRootIf(&OwnRoot.Get());
				TestEqual(TEXT("Nothing from inside the tab"), USlateDebuggerSubsystem::Get()->GetFocusLogStatus().RecordCount, 0);

				USlateDebuggerSubsystem::Get()->StopFocusRecording();
				const TSharedRef<SButton> Outside = SNew(SButton);
				FSlateDebugging::BroadcastMouseCapture(0, ETouchIndex::CursorPointerIndex, Outside);
				FSlateDebugging::BroadcastCursorQuery(Outside, FCursorReply::Cursor(EMouseCursor::GrabHand));
				TestEqual(TEXT("Nothing once stopped"), USlateDebuggerSubsystem::Get()->GetFocusLogStatus().RecordCount, 0);
			});

			It("Accepts the capture and cursor event types, and a misspelled type lists them", [this]()
			{
				AddExpectedError(TEXT("Unknown EventTypeFilter"), EAutomationExpectedErrorFlags::Contains, 1);

				FString MisspelledMessage;
				{
					FScopedScriptExceptionCapture Capture;
					FScopedScriptExceptionCapture::CallWithinScriptContext([]()
					{
						USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("MouseCapture"));
					});
					MisspelledMessage = Capture.GetCapturedMessage();
				}
				TestTrue(TEXT("The message lists the new types"), MisspelledMessage.Contains(TEXT("MouseCaptureGained, MouseCaptureLost, CursorChanged")));

				FScopedScriptExceptionCapture Capture;
				FScopedScriptExceptionCapture::CallWithinScriptContext([]()
				{
					USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("mousecapturegained"));
					USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("CursorChanged"));
					USlateDebuggerSubsystem::Get()->GetFocusTimeline(200, TEXT("MouseCaptureLost"));
				});
				TestTrue(TEXT("The new names are accepted"), Capture.GetCapturedMessage().IsEmpty());
			});

			It("Reports the live mouse captor and rejects a negative pointer or a user with no Slate user", [this]()
			{
				const FNavLogRecord Live = USlateDebuggerSubsystem::Get()->GetCurrentMouseCapture();
				const int32 MouseUser = FSlateApplication::Get().GetUserIndexForMouse();
				const int32 CursorPointer = ETouchIndex::CursorPointerIndex;
				const TSharedPtr<FSlateUser> MouseSlateUser = FSlateApplication::Get().GetUser(MouseUser);
				const TSharedPtr<SWidget> SlateCaptor = MouseSlateUser ? MouseSlateUser->GetCursorCaptor() : nullptr;
				TestTrue(TEXT("Reported as MouseCaptureGained"), Live.EventType == ENavLogEventType::MouseCaptureGained);
				TestEqual(TEXT("-1 resolves to the mouse user"), Live.UserIndex, MouseUser);
				TestEqual(TEXT("The mouse cursor by default"), Live.PointerIndex, CursorPointer);
				TestEqual(TEXT("Names Slate's own captor, or nothing"), Live.HandlerWidget.ClassName, SlateCaptor ? SlateCaptor->GetTypeAsString() : FString());

				AddExpectedError(TEXT("GetCurrentMouseCapture:"), EAutomationExpectedErrorFlags::Contains, 2);
				FString PointerMessage;
				{
					FScopedScriptExceptionCapture Capture;
					FScopedScriptExceptionCapture::CallWithinScriptContext([]()
					{
						USlateDebuggerSubsystem::Get()->GetCurrentMouseCapture(-1, -1);
					});
					PointerMessage = Capture.GetCapturedMessage();
				}
				TestTrue(TEXT("A negative pointer raises"), PointerMessage.Contains(TEXT("PointerIndex must be 0 or more, got -1")));

				FString UserMessage;
				{
					FScopedScriptExceptionCapture Capture;
					FScopedScriptExceptionCapture::CallWithinScriptContext([]()
					{
						USlateDebuggerSubsystem::Get()->GetCurrentMouseCapture(99);
					});
					UserMessage = Capture.GetCapturedMessage();
				}
				TestTrue(TEXT("A user with no Slate user raises"), UserMessage.Contains(TEXT("UserIndex 99 has no Slate user")));
			});

			It("Reports and records a capture that Slate sets and releases", [this]()
			{
				// A touch pointer of the mouse user, which nothing else captures while a test runs.
				const int32 TouchPointer = ETouchIndex::Touch6;
				const TSharedRef<SButton> Captor = SNew(SButton);
				const TSharedPtr<FSlateUser> MouseSlateUser = FSlateApplication::Get().GetUser(FSlateApplication::Get().GetUserIndexForMouse());
				if (!TestNotNull(TEXT("The mouse user"), MouseSlateUser.Get())
					|| !TestTrue(TEXT("Slate sets the capture"), MouseSlateUser->SetPointerCaptor(TouchPointer, Captor, MakeWidgetPath({ Captor }))))
				{
					return;
				}
				const FNavLogRecord Live = USlateDebuggerSubsystem::Get()->GetCurrentMouseCapture(-1, TouchPointer);
				MouseSlateUser->ReleaseCapture(TouchPointer);

				TestEqual(TEXT("The live captor"), Live.HandlerWidget.ClassName, FString(TEXT("SButton")));
				TestEqual(TEXT("The pointer asked for"), Live.PointerIndex, TouchPointer);
				TestTrue(TEXT("Nothing holds it after the release"), USlateDebuggerSubsystem::Get()->GetCurrentMouseCapture(-1, TouchPointer).HandlerWidget.ClassName.IsEmpty());
				TArray<FNavLogRecord> Events = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT(""));
				if (TestEqual(TEXT("Slate's capture and release are recorded"), Events.Num(), 2))
				{
					TestTrue(TEXT("Gained first"), Events[1].EventType == ENavLogEventType::MouseCaptureGained && Events[1].PointerIndex == TouchPointer);
					TestTrue(TEXT("Lost on release"), Events[0].EventType == ENavLogEventType::MouseCaptureLost && Events[0].HandlerWidget.WidgetId == Live.HandlerWidget.WidgetId);
				}
			});
		});

		Describe("FocusContext", [this]()
		{
			BeforeEach([this]()
			{
				IModularFeatures::Get().RegisterModularFeature(ISlateDebuggerFocusContextProvider::GetModularFeatureName(), &ContextProvider);
				USlateDebuggerSubsystem::Get()->StartFocusRecording(false, /*bCaptureContext*/ true, 256);
			});

			AfterEach([this]()
			{
				IModularFeatures::Get().UnregisterModularFeature(ISlateDebuggerFocusContextProvider::GetModularFeatureName(), &ContextProvider);
			});

			It("Adds provider context to focus records, events and reconstructed paths", [this]()
			{
				const TSharedRef<SButton> Source = SNew(SButton);
				SimulateNavigation(Source, Source, EUINavigation::Down, 1);
				SimulateFocusReceived(Source, EFocusCause::Navigation, 1);

				TArray<FNavLogRecord> Focus = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("FocusReceived"));
				TestTrue(TEXT("FocusReceived carries the provider's entry"), Focus.Num() == 1 && HasTestContext(Focus[0].Context));
				if (Focus.Num() == 1)
				{
					const FNavLogContextEntry* Entry = Focus[0].Context.FindByPredicate([](const FNavLogContextEntry& Candidate)
					{
						return Candidate.Source == UE::SlateDebugger::Tests::TestContextSource;
					});
					TestTrue(TEXT("Provider was asked about the focused user"), Entry && Entry->Value == TEXT("1"));
				}

				TArray<FNavLogRecord> Navigation = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("AttemptNavigation"));
				TestTrue(TEXT("Non-focus records carry no context"), Navigation.Num() == 1 && Navigation[0].Context.IsEmpty());

				const FFocusPathResult Path = USlateDebuggerSubsystem::Get()->ReconstructFocusPath(TEXT("SButton"));
				TestTrue(TEXT("Reconstructed path surfaces the context"), Path.bFound && HasTestContext(Path.Context));
			});

			It("Adds no context when capture is off or the provider is unregistered", [this]()
			{
				USlateDebuggerSubsystem::Get()->StartFocusRecording(false, /*bCaptureContext*/ false, 256);
				SimulateFocusReceived(SNew(SButton));
				TArray<FNavLogRecord> Focus = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("FocusReceived"));
				TestTrue(TEXT("No provider entry with capture off"), Focus.Num() == 1 && !HasTestContext(Focus[0].Context));

				USlateDebuggerSubsystem::Get()->StartFocusRecording(false, /*bCaptureContext*/ true, 256);
				IModularFeatures::Get().UnregisterModularFeature(ISlateDebuggerFocusContextProvider::GetModularFeatureName(), &ContextProvider);
				SimulateFocusReceived(SNew(SButton));
				Focus = USlateDebuggerSubsystem::Get()->GetFocusEvents(TEXT(""), TEXT("FocusReceived"));
				TestTrue(TEXT("No provider entry once unregistered"), Focus.Num() == 1 && !HasTestContext(Focus[0].Context));
			});
		});
	});
#endif // WITH_SLATE_DEBUGGING

	Describe("Toolset", [this]()
	{
		It("Is a toolset provider that dispatches to the editor subsystem and hides from restricted hosts", [this]()
		{
			const UClass* SubsystemClass = USlateDebuggerSubsystem::StaticClass();
			TestTrue(TEXT("Implements IToolsetProvider"), SubsystemClass->ImplementsInterface(UToolsetProvider::StaticClass()));

			const IToolsetProvider* Provider = Cast<IToolsetProvider>(SubsystemClass->GetDefaultObject());
			if (TestNotNull(TEXT("Native provider"), Provider))
			{
				TestTrue(TEXT("Uses live instance dispatch"), Provider->UsesInstanceDispatch());
				TestTrue(TEXT("Dispatches to the editor subsystem"), Provider->ResolveToolDispatchTarget() == USlateDebuggerSubsystem::Get());
			}

			const TStrongObjectPtr<USlateDebuggerTestPermissionProvider> Permissions(NewObject<USlateDebuggerTestPermissionProvider>());
			TestFalse(TEXT("Visible to an unrestricted host"), IToolsetProvider::Execute_IsToolsetHidden(SubsystemClass->GetDefaultObject(), Permissions.Get()));
			Permissions->bRestricted = true;
			TestTrue(TEXT("Hidden from a restricted host"), IToolsetProvider::Execute_IsToolsetHidden(SubsystemClass->GetDefaultObject(), Permissions.Get()));
		});

		It("Executes a tool through the registry", [this]()
		{
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("Registry"), Registry))
			{
				return;
			}

			TFuture<TValueOrError<FString, FString>> Result = Registry->ExecuteTool(
				UE::ToolsetRegistry::FToolDescriptor{TEXT("SlateDebugger.SlateDebuggerSubsystem"), TEXT("GetFocusLogStatus")}, TEXT("{}"));
			if (!TestTrue(TEXT("Read operation completes synchronously"), Result.IsReady()))
			{
				return;
			}

			const TValueOrError<FString, FString> Value = Result.Get();
			TestTrue(TEXT("Registry dispatch succeeds"), Value.HasValue());
			if (Value.HasValue())
			{
				TestTrue(TEXT("Returns the recording status"), Value.GetValue().Contains(TEXT("bRecording")));
			}
		});

		It("Executes the mouse capture tools through the registry", [this]()
		{
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("Registry"), Registry))
			{
				return;
			}

			TFuture<TValueOrError<FString, FString>> Events = Registry->ExecuteTool(
				UE::ToolsetRegistry::FToolDescriptor{TEXT("SlateDebugger.SlateDebuggerSubsystem"), TEXT("GetFocusEvents")},
				TEXT("{\"widgetNameFilter\":\"\",\"eventTypeFilter\":\"MouseCaptureGained\"}"));
			TestTrue(TEXT("A capture filter is accepted"), Events.IsReady() && Events.Get().HasValue());

			TFuture<TValueOrError<FString, FString>> Captor = Registry->ExecuteTool(
				UE::ToolsetRegistry::FToolDescriptor{TEXT("SlateDebugger.SlateDebuggerSubsystem"), TEXT("GetCurrentMouseCapture")}, TEXT("{}"));
			TestTrue(TEXT("The live captor is returned"), Captor.IsReady() && Captor.Get().HasValue() && Captor.Get().GetValue().Contains(TEXT("handlerWidget")));
		});
	});
}

// ---- Widget activity ----

#if WITH_SLATE_DEBUGGING
#include "Containers/Ticker.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Rendering/DrawElements.h"
#include "SlateWidgetActivityRecorder.h"
#include "Types/PaintArgs.h"
#include "Types/ReflectionMetadata.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SWindow.h"

namespace UE::SlateDebugger::Tests
{
	/** A widget that can be marked as project content, as Slate marks widgets inside a game viewport. */
	class SWidgetActivityTestWidget : public SCompoundWidget
	{
	public:
		SLATE_BEGIN_ARGS(SWidgetActivityTestWidget) {}
		SLATE_END_ARGS()

		void Construct(const FArguments& InArgs) {}
		using SWidget::SetIsProjectContent;
	};
}

BEGIN_DEFINE_SPEC(
	FSlateWidgetActivityTest,
	"Editor.SlateDebugger.WidgetActivity",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter | EAutomationTestFlags::CriticalPriority)

TSharedPtr<SWindow> PaintWindow;

/** Stand in for SWidget::Paint, which needs a window being drawn; the recorder only reads which widget painted. */
void SimulatePaint(const TSharedRef<SWidget>& Widget) const;
FString IdOf(const SWidget& Widget) const;
/** Every recorded widget; the editor's own widgets can be among them, so tests look theirs up by id. */
FSlateWidgetActivityResult GetAll(ESlateWidgetActivitySort SortBy = ESlateWidgetActivitySort::FramesActive) const;
const FSlateWidgetActivity* FindActivity(const FSlateWidgetActivityResult& Result, const FString& WidgetId) const;
/** The row would dangle once the temporary result is gone. */
const FSlateWidgetActivity* FindActivity(FSlateWidgetActivityResult&& Result, const FString& WidgetId) const = delete;
int32 IndexOf(const FSlateWidgetActivityResult& Result, const FString& WidgetId) const;
/** Runs a call inside a script frame and returns the error it raised, empty when none. */
FString CaptureScriptError(TFunctionRef<void()> Call) const;
FString StartError(const FSlateWidgetActivityOptions& Options) const;

END_DEFINE_SPEC(FSlateWidgetActivityTest)

void FSlateWidgetActivityTest::SimulatePaint(const TSharedRef<SWidget>& Widget) const
{
	FHittestGrid HittestGrid;
	const FPaintArgs PaintArgs(PaintWindow.Get(), HittestGrid, FVector2f::ZeroVector, FApp::GetCurrentTime(), FApp::GetDeltaTime());
	const FGeometry Geometry = FGeometry::MakeRoot(FVector2f(100.f, 100.f), FSlateLayoutTransform());
	const FSlateWindowElementList ElementList(PaintWindow);
	FSlateDebugging::BeginWidgetPaint.Broadcast(&Widget.Get(), PaintArgs, Geometry, Geometry.GetLayoutBoundingRect(), ElementList, 0);
}

FString FSlateWidgetActivityTest::IdOf(const SWidget& Widget) const
{
	return NavLogTypes::MakeWidgetRef(&Widget).WidgetId;
}

FSlateWidgetActivityResult FSlateWidgetActivityTest::GetAll(ESlateWidgetActivitySort SortBy) const
{
	return USlateDebuggerSubsystem::Get()->GetWidgetActivity(TEXT(""), SortBy, 0, FSlateWidgetActivityRecorder::MaxWidgetCap);
}

const FSlateWidgetActivity* FSlateWidgetActivityTest::FindActivity(const FSlateWidgetActivityResult& Result, const FString& WidgetId) const
{
	return Result.Widgets.FindByPredicate([&WidgetId](const FSlateWidgetActivity& Activity)
	{
		return Activity.Widget.WidgetId == WidgetId;
	});
}

int32 FSlateWidgetActivityTest::IndexOf(const FSlateWidgetActivityResult& Result, const FString& WidgetId) const
{
	return Result.Widgets.IndexOfByPredicate([&WidgetId](const FSlateWidgetActivity& Activity)
	{
		return Activity.Widget.WidgetId == WidgetId;
	});
}

FString FSlateWidgetActivityTest::CaptureScriptError(TFunctionRef<void()> Call) const
{
	FScopedScriptExceptionCapture Capture;
	FScopedScriptExceptionCapture::CallWithinScriptContext([&Call]()
	{
		Call();
	});
	return Capture.GetCapturedMessage();
}

FString FSlateWidgetActivityTest::StartError(const FSlateWidgetActivityOptions& Options) const
{
	return CaptureScriptError([&Options]()
	{
		USlateDebuggerSubsystem::Get()->StartWidgetActivityRecording(Options);
	});
}

void FSlateWidgetActivityTest::Define()
{
	BeforeEach([this]()
	{
		PaintWindow = SNew(SWindow).CreateTitleBar(false);
		USlateDebuggerSubsystem::Get()->StartWidgetActivityRecording(FSlateWidgetActivityOptions());
	});

	AfterEach([this]()
	{
		USlateDebuggerSubsystem::Get()->StopWidgetActivityRecording();
		USlateDebuggerSubsystem::Get()->ClearWidgetActivity();
		PaintWindow.Reset();
	});

	It("Counts paints and real prepasses of a widget", [this]()
	{
		const TSharedRef<SSpacer> Widget = SNew(SSpacer);
		SimulatePaint(Widget);
		SimulatePaint(Widget);
		Widget->SlatePrepass(1.f);

		const FSlateWidgetActivityResult Result = GetAll();
		const FSlateWidgetActivity* Activity = FindActivity(Result, IdOf(*Widget));
		if (TestNotNull(TEXT("Widget recorded"), Activity))
		{
			TestEqual(TEXT("Class"), Activity->Widget.ClassName, FString(TEXT("SSpacer")));
			TestEqual(TEXT("Two paints"), Activity->PaintCount, 2);
			TestEqual(TEXT("One prepass"), Activity->PrepassCount, 1);
			TestFalse(TEXT("Alive"), Activity->bDestroyed);
			TestFalse(TEXT("Editor UI is not project content"), Activity->bProjectContent);
		}
	});

	It("Counts invalidations with their reasons, root reasons and the widget that caused them", [this]()
	{
		const TSharedRef<SVerticalBox> Parent = SNew(SVerticalBox);
		const TSharedRef<SButton> Child = SNew(SButton);
		// A widget that never had a prepass adds Prepass and Layout to any invalidation.
		Parent->SlatePrepass(1.f);
		Parent->Invalidate(EInvalidateWidgetReason::Paint);
		FSlateDebugging::BroadcastWidgetInvalidate(&Parent.Get(), &Child.Get(), EInvalidateWidgetReason::Layout);
		FSlateDebugging::BroadcastInvalidationRootInvalidate(&Parent.Get(), nullptr, ESlateDebuggingInvalidateRootReason::ChildOrder);

		FSlateWidgetActivityResult Result = GetAll();
		const FSlateWidgetActivity* Activity = FindActivity(Result, IdOf(*Parent));
		if (TestNotNull(TEXT("Parent recorded"), Activity))
		{
			TestEqual(TEXT("Three invalidations"), Activity->InvalidationCount, 3);
			TestEqual(TEXT("Widget reasons"), Activity->InvalidationReasons, FString(TEXT("Layout|Paint")));
			TestEqual(TEXT("Root reasons"), Activity->InvalidationRootReasons, FString(TEXT("ChildOrder")));
			TestTrue(TEXT("The latest invalidation had no invalidator"), Activity->LastInvalidator.ClassName.IsEmpty());
		}

		FSlateDebugging::BroadcastWidgetInvalidate(&Parent.Get(), &Child.Get(), EInvalidateWidgetReason::Layout);
		Result = GetAll();
		Activity = FindActivity(Result, IdOf(*Parent));
		if (TestNotNull(TEXT("Parent still recorded"), Activity))
		{
			TestEqual(TEXT("The child caused the latest invalidation"), Activity->LastInvalidator.WidgetId, IdOf(*Child));
			TestEqual(TEXT("Invalidator class"), Activity->LastInvalidator.ClassName, FString(TEXT("SButton")));
		}
	});

	It("Counts updates that carry flags with the union of their flags and ignores flagless ones", [this]()
	{
		const TSharedRef<SSpacer> Ticking = SNew(SSpacer);
		const TSharedRef<SSpacer> Idle = SNew(SSpacer);
		FSlateDebugging::BroadcastWidgetUpdated(&Ticking.Get(), EWidgetUpdateFlags::NeedsTick);
		FSlateDebugging::BroadcastWidgetUpdatedByPaint(&Ticking.Get(), EWidgetUpdateFlags::NeedsVolatilePaint);
		FSlateDebugging::BroadcastWidgetUpdatedByPaint(&Ticking.Get(), EWidgetUpdateFlags::None);
		FSlateDebugging::BroadcastWidgetUpdatedByPaint(&Idle.Get(), EWidgetUpdateFlags::None);

		const FSlateWidgetActivityResult Result = GetAll();
		const FSlateWidgetActivity* Activity = FindActivity(Result, IdOf(*Ticking));
		if (TestNotNull(TEXT("Ticking widget recorded"), Activity))
		{
			TestEqual(TEXT("Two flagged updates"), Activity->UpdateCount, 2);
			TestEqual(TEXT("Flags"), Activity->UpdateFlags, FString(TEXT("NeedsTick|NeedsVolatilePaint")));
		}
		TestNull(TEXT("A widget with only flagless updates is not recorded"), FindActivity(Result, IdOf(*Idle)));
	});

	It("Sorts by the chosen count, filters by name case-insensitively and caps the list", [this]()
	{
		const TSharedRef<SSpacer> Painter = SNew(SSpacer);
		const TSharedRef<SButton> Invalidated = SNew(SButton);
		SimulatePaint(Painter);
		SimulatePaint(Painter);
		SimulatePaint(Painter);
		SimulatePaint(Invalidated);
		FSlateDebugging::BroadcastWidgetInvalidate(&Invalidated.Get(), nullptr, EInvalidateWidgetReason::Paint);
		FSlateDebugging::BroadcastWidgetInvalidate(&Invalidated.Get(), nullptr, EInvalidateWidgetReason::Paint);

		const FSlateWidgetActivityResult ByPaints = GetAll(ESlateWidgetActivitySort::Paints);
		TestTrue(TEXT("Paints put the painter first"), IndexOf(ByPaints, IdOf(*Painter)) != INDEX_NONE
			&& IndexOf(ByPaints, IdOf(*Painter)) < IndexOf(ByPaints, IdOf(*Invalidated)));
		const FSlateWidgetActivityResult ByInvalidations = GetAll(ESlateWidgetActivitySort::Invalidations);
		TestTrue(TEXT("Invalidations put the invalidated widget first"), IndexOf(ByInvalidations, IdOf(*Invalidated)) != INDEX_NONE
			&& IndexOf(ByInvalidations, IdOf(*Invalidated)) < IndexOf(ByInvalidations, IdOf(*Painter)));

		const FSlateWidgetActivityResult Filtered =
			USlateDebuggerSubsystem::Get()->GetWidgetActivity(TEXT("sBUTTON"), ESlateWidgetActivitySort::Paints, 0, 1000);
		TestNotNull(TEXT("The filter keeps the button"), FindActivity(Filtered, IdOf(*Invalidated)));
		TestNull(TEXT("The filter drops the spacer"), FindActivity(Filtered, IdOf(*Painter)));

		const FSlateWidgetActivityResult Capped = USlateDebuggerSubsystem::Get()->GetWidgetActivity(TEXT(""), ESlateWidgetActivitySort::Paints, 0, 1);
		TestEqual(TEXT("MaxCount caps the list"), Capped.Widgets.Num(), 1);
		TestTrue(TEXT("NumMatching counts past the cap"), Capped.NumMatching >= 2);
	});

	It("Keeps a destroyed widget's counts", [this]()
	{
		FString DestroyedId;
		{
			const TSharedRef<SSpacer> Destroyed = SNew(SSpacer);
			DestroyedId = IdOf(*Destroyed);
			SimulatePaint(Destroyed);
			SimulatePaint(Destroyed);
		}

		const FSlateWidgetActivityResult Result = GetAll();
		const FSlateWidgetActivity* Activity = FindActivity(Result, DestroyedId);
		if (TestNotNull(TEXT("Destroyed widget still listed"), Activity))
		{
			TestTrue(TEXT("Marked destroyed"), Activity->bDestroyed);
			TestEqual(TEXT("Counts kept"), Activity->PaintCount, 2);
			TestEqual(TEXT("Class kept"), Activity->Widget.ClassName, FString(TEXT("SSpacer")));
		}
	});

	It("Keeps only project content when asked", [this]()
	{
		FSlateWidgetActivityOptions Options;
		Options.bProjectContentOnly = true;
		USlateDebuggerSubsystem::Get()->StartWidgetActivityRecording(Options);

		const TSharedRef<UE::SlateDebugger::Tests::SWidgetActivityTestWidget> Game = SNew(UE::SlateDebugger::Tests::SWidgetActivityTestWidget);
		const TSharedRef<UE::SlateDebugger::Tests::SWidgetActivityTestWidget> Editor = SNew(UE::SlateDebugger::Tests::SWidgetActivityTestWidget);
		Game->SetIsProjectContent(true);
		SimulatePaint(Game);
		SimulatePaint(Editor);

		const FSlateWidgetActivityResult Result = GetAll();
		const FSlateWidgetActivity* Activity = FindActivity(Result, IdOf(*Game));
		TestTrue(TEXT("Project content recorded"), Activity && Activity->bProjectContent && Activity->PaintCount == 1);
		TestNull(TEXT("Editor UI skipped"), FindActivity(Result, IdOf(*Editor)));
	});

	It("Records only the captures the options turn on", [this]()
	{
		FSlateWidgetActivityOptions Options;
		Options.bCaptureInvalidations = false;
		Options.bCapturePaints = false;
		Options.bCaptureUpdates = false;
		USlateDebuggerSubsystem::Get()->StartWidgetActivityRecording(Options);

		const TSharedRef<SSpacer> Widget = SNew(SSpacer);
		SimulatePaint(Widget);
		FSlateDebugging::BroadcastWidgetInvalidate(&Widget.Get(), nullptr, EInvalidateWidgetReason::Paint);
		FSlateDebugging::BroadcastWidgetUpdated(&Widget.Get(), EWidgetUpdateFlags::NeedsTick);
		Widget->SlatePrepass(1.f);

		const FSlateWidgetActivityResult Result = GetAll();
		const FSlateWidgetActivity* Activity = FindActivity(Result, IdOf(*Widget));
		if (TestNotNull(TEXT("Widget recorded by its prepass"), Activity))
		{
			TestEqual(TEXT("Prepass counted"), Activity->PrepassCount, 1);
			TestEqual(TEXT("Paint ignored"), Activity->PaintCount, 0);
			TestEqual(TEXT("Invalidation ignored"), Activity->InvalidationCount, 0);
			TestEqual(TEXT("Update ignored"), Activity->UpdateCount, 0);
		}
	});

	It("Reports status, clears, ignores everything once stopped and discards counts on start", [this]()
	{
		const TSharedRef<SSpacer> First = SNew(SSpacer);
		SimulatePaint(First);
		FSlateWidgetActivityStatus Status = USlateDebuggerSubsystem::Get()->GetWidgetActivityStatus();
		TestTrue(TEXT("Recording"), Status.bRecording);
		TestTrue(TEXT("Widget tracked"), Status.NumWidgets >= 1);
		TestEqual(TEXT("Options of the start"), Status.Options.MaxWidgets, FSlateWidgetActivityOptions().MaxWidgets);
		TestTrue(TEXT("Duration measured"), Status.DurationSeconds >= 0.0);

		USlateDebuggerSubsystem::Get()->ClearWidgetActivity();
		Status = USlateDebuggerSubsystem::Get()->GetWidgetActivityStatus();
		TestEqual(TEXT("Cleared"), Status.NumWidgets, 0);
		TestTrue(TEXT("Still recording after clear"), Status.bRecording);

		SimulatePaint(First);
		USlateDebuggerSubsystem::Get()->StopWidgetActivityRecording();
		const TSharedRef<SSpacer> Late = SNew(SSpacer);
		SimulatePaint(Late);
		SimulatePaint(First);
		const FSlateWidgetActivityResult Result = GetAll();
		TestFalse(TEXT("Stopped"), USlateDebuggerSubsystem::Get()->GetWidgetActivityStatus().bRecording);
		TestNull(TEXT("Nothing recorded once stopped"), FindActivity(Result, IdOf(*Late)));
		const FSlateWidgetActivity* Kept = FindActivity(Result, IdOf(*First));
		TestTrue(TEXT("Counts stay queryable, without the paint after the stop"), Kept && Kept->PaintCount == 1);

		USlateDebuggerSubsystem::Get()->StartWidgetActivityRecording(FSlateWidgetActivityOptions());
		TestEqual(TEXT("A start discards earlier counts"), USlateDebuggerSubsystem::Get()->GetWidgetActivityStatus().NumWidgets, 0);
	});

	It("Drops widgets past MaxWidgets and counts their events", [this]()
	{
		FSlateWidgetActivityOptions Options;
		Options.MaxWidgets = FSlateWidgetActivityRecorder::MinWidgetCap;
		USlateDebuggerSubsystem::Get()->StartWidgetActivityRecording(Options);

		TArray<TSharedRef<SSpacer>> Widgets;
		while (USlateDebuggerSubsystem::Get()->GetWidgetActivityStatus().NumWidgets < Options.MaxWidgets && Widgets.Num() < Options.MaxWidgets)
		{
			SimulatePaint(Widgets.Add_GetRef(SNew(SSpacer)));
		}
		const TSharedRef<SSpacer> Untracked = SNew(SSpacer);
		SimulatePaint(Untracked);
		SimulatePaint(Untracked);
		SimulatePaint(Widgets[0]);

		const int64 ExpectedDrops = 2;
		const FSlateWidgetActivityStatus Status = USlateDebuggerSubsystem::Get()->GetWidgetActivityStatus();
		TestEqual(TEXT("Tracking stops at MaxWidgets"), Status.NumWidgets, Options.MaxWidgets);
		TestEqual(TEXT("Both events of the untracked widget are dropped"), Status.NumEventsDropped, ExpectedDrops);
		const FSlateWidgetActivityResult Result = GetAll();
		TestEqual(TEXT("The result reports the drops too"), Result.NumEventsDropped, ExpectedDrops);
		TestNull(TEXT("The untracked widget is not listed"), FindActivity(Result, IdOf(*Untracked)));
		const FSlateWidgetActivity* First = FindActivity(Result, IdOf(*Widgets[0]));
		TestTrue(TEXT("A tracked widget keeps counting"), First && First->PaintCount == 2);
	});

	It("Rejects out-of-range options and query arguments, and keeps the running recording", [this]()
	{
		AddExpectedError(TEXT("MaxWidgets must be between"), EAutomationExpectedErrorFlags::Contains, 2);
		AddExpectedError(TEXT("MaxFrames must be between"), EAutomationExpectedErrorFlags::Contains, 2);
		AddExpectedError(TEXT("Turn on at least one of"), EAutomationExpectedErrorFlags::Contains, 1);
		AddExpectedError(TEXT("MaxCount must be at least 1"), EAutomationExpectedErrorFlags::Contains, 1);
		AddExpectedError(TEXT("MinFramesActive must be 0 or more"), EAutomationExpectedErrorFlags::Contains, 1);

		FSlateWidgetActivityOptions Options;
		Options.MaxWidgets = FSlateWidgetActivityRecorder::MinWidgetCap - 1;
		TestTrue(TEXT("MaxWidgets below the range raises"), StartError(Options).Contains(TEXT("MaxWidgets must be between")));
		Options.MaxWidgets = FSlateWidgetActivityRecorder::MaxWidgetCap + 1;
		TestTrue(TEXT("MaxWidgets above the range raises"), StartError(Options).Contains(TEXT("MaxWidgets must be between")));
		Options = FSlateWidgetActivityOptions();
		Options.MaxFrames = -1;
		TestTrue(TEXT("Negative MaxFrames raises"), StartError(Options).Contains(TEXT("MaxFrames must be between")));
		Options.MaxFrames = FSlateWidgetActivityRecorder::MaxFrameCap + 1;
		TestTrue(TEXT("MaxFrames above the range raises"), StartError(Options).Contains(TEXT("MaxFrames must be between")));
		Options = FSlateWidgetActivityOptions();
		Options.bCaptureInvalidations = false;
		Options.bCapturePaints = false;
		Options.bCapturePrepasses = false;
		Options.bCaptureUpdates = false;
		TestTrue(TEXT("Every capture off raises"), StartError(Options).Contains(TEXT("Turn on at least one of")));

		const FSlateWidgetActivityStatus Status = USlateDebuggerSubsystem::Get()->GetWidgetActivityStatus();
		TestTrue(TEXT("A rejected start leaves the running recording on"), Status.bRecording);
		TestEqual(TEXT("A rejected start leaves its options"), Status.Options.MaxWidgets, FSlateWidgetActivityOptions().MaxWidgets);

		TestTrue(TEXT("MaxCount 0 raises"), CaptureScriptError([]()
		{
			USlateDebuggerSubsystem::Get()->GetWidgetActivity(TEXT(""), ESlateWidgetActivitySort::Paints, 0, 0);
		}).Contains(TEXT("MaxCount must be at least 1")));
		TestTrue(TEXT("Negative MinFramesActive raises"), CaptureScriptError([]()
		{
			USlateDebuggerSubsystem::Get()->GetWidgetActivity(TEXT(""), ESlateWidgetActivitySort::Paints, -1);
		}).Contains(TEXT("MinFramesActive must be 0 or more")));

		Options = FSlateWidgetActivityOptions();
		Options.MaxWidgets = FSlateWidgetActivityRecorder::MinWidgetCap;
		Options.MaxFrames = FSlateWidgetActivityRecorder::MaxFrameCap;
		TestTrue(TEXT("The range limits are accepted"), StartError(Options).IsEmpty());
	});

	LatentIt("Stops by itself after MaxFrames whole frames and keeps its counts", FTimespan::FromSeconds(30), [this](const FDoneDelegate& Done)
	{
		FSlateWidgetActivityOptions Options;
		Options.MaxFrames = 2;
		USlateDebuggerSubsystem::Get()->StartWidgetActivityRecording(Options);
		const TSharedRef<SSpacer> Widget = SNew(SSpacer);
		SimulatePaint(Widget);

		// Polling ends before the test times out, so the ticker never outlives the test.
		const double Deadline = FPlatformTime::Seconds() + 20.0;
		FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda([this, Done, Widget, Deadline](float)
		{
			const FSlateWidgetActivityStatus Status = USlateDebuggerSubsystem::Get()->GetWidgetActivityStatus();
			if (Status.bRecording && FPlatformTime::Seconds() < Deadline)
			{
				return true;
			}
			TestFalse(TEXT("Stopped by itself"), Status.bRecording);
			TestEqual(TEXT("Exactly MaxFrames whole frames"), Status.FramesRecorded, 2);
			const FSlateWidgetActivityResult Result = GetAll();
			TestEqual(TEXT("Results report the same frames"), Result.FramesRecorded, 2);
			const FSlateWidgetActivity* Activity = FindActivity(Result, IdOf(*Widget));
			TestTrue(TEXT("Counts survive the stop"), Activity && Activity->PaintCount == 1);
			Done.Execute();
			return false;
		}));
	});

	It("Names a widget by its current UMG metadata, also when the widget got it after its first event", [this]()
	{
		const TSharedRef<SSpacer> Widget = SNew(SSpacer);
		SimulatePaint(Widget);
		Widget->AddMetadata(MakeShared<FReflectionMetaData>(
			FName("ActivityNamedLater"), USlateDebuggerSubsystem::StaticClass(), nullptr, USlateDebuggerSubsystem::StaticClass()));

		const FSlateWidgetActivityResult Result =
			USlateDebuggerSubsystem::Get()->GetWidgetActivity(TEXT("activitynamedlater"), ESlateWidgetActivitySort::Paints, 0, 10);
		const FSlateWidgetActivity* Activity = FindActivity(Result, IdOf(*Widget));
		TestTrue(TEXT("The filter matches the later name"), Activity && Activity->Widget.DebugName.Contains(TEXT("ActivityNamedLater")));
	});

	It("Executes the widget activity tools through the registry", [this]()
	{
		UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
		if (!TestNotNull(TEXT("Registry"), Registry))
		{
			return;
		}
		AddExpectedError(TEXT("MaxWidgets must be between"), EAutomationExpectedErrorFlags::Contains, -1);

		TFuture<TValueOrError<FString, FString>> Status = Registry->ExecuteTool(
			UE::ToolsetRegistry::FToolDescriptor{TEXT("SlateDebugger.SlateDebuggerSubsystem"), TEXT("GetWidgetActivityStatus")}, TEXT("{}"));
		TestTrue(TEXT("Status returns whole frames"),
			Status.IsReady() && Status.Get().HasValue() && Status.Get().GetValue().Contains(TEXT("framesRecorded")));

		TFuture<TValueOrError<FString, FString>> Rejected = Registry->ExecuteTool(
			UE::ToolsetRegistry::FToolDescriptor{TEXT("SlateDebugger.SlateDebuggerSubsystem"), TEXT("StartWidgetActivityRecording")},
			TEXT("{\"options\":{\"maxWidgets\":10}}"));
		TestTrue(TEXT("A partial options object is checked"),
			Rejected.IsReady() && Rejected.Get().HasError() && Rejected.Get().GetError().Contains(TEXT("MaxWidgets")));
	});
}
#endif // WITH_SLATE_DEBUGGING

#endif // WITH_DEV_AUTOMATION_TESTS
