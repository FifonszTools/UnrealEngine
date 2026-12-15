// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "HAL/PlatformMisc.h"
#include "Install/SUnrealCanvasInstallChecklist.h"
#include "Install/UnrealCanvasChildEnvironment.h"
#include "Install/UnrealCanvasChildProcess.h"
#include "Install/UnrealCanvasInstallChecklist.h"
#include "Internationalization/Culture.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/StringTableCore.h"
#include "Internationalization/StringTableRegistry.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "UnrealCanvasExternalNames.h"

using namespace UE::UnrealCanvasBridge;

namespace UE::UnrealCanvasBridge::InstallChecklistTests
{
	using EState = FUnrealCanvasInstallChecklistItem::EState;

	const FString& Tag()
	{
		static const FString Value = UE::UnrealCanvas::ExternalNames::InstallProgressTag;
		return Value;
	}

	const FString& LegacyTag()
	{
		static const FString Value = UE::UnrealCanvas::ExternalNames::LegacyInstallProgressTag;
		return Value;
	}

	/** The contract's sample plan plus one item, as install-assets.py prints it. */
	FString SamplePlanJson()
	{
		return TEXT(R"({"v":1,"items":[)"
			R"({"id":"sam2.1-base-plus-encoder","ns":"UnrealCanvasInstaller","key":"sam2.1-base-plus-encoder","label":"SAM 2.1 base-plus encoder","bytes":277472674},)"
			R"({"id":"da3-source","ns":"UnrealCanvasInstaller","key":"da3-source","label":"Depth Anything 3 code","bytes":1000}]})");
	}

	FUnrealCanvasInstallEvent ParseOrFail(FAutomationTestBase& Test, const FString& Line)
	{
		FUnrealCanvasInstallEvent Event;
		Test.TestEqual(*FString::Printf(TEXT("parses: %s"), *Line),
			static_cast<int32>(TryParseInstallEvent(Line, Event)), static_cast<int32>(EUnrealCanvasInstallLineKind::Event));
		return Event;
	}

	EUnrealCanvasInstallLineKind Kind(const FString& Line)
	{
		FUnrealCanvasInstallEvent Unused;
		return TryParseInstallEvent(Line, Unused);
	}

	/** A checklist that has received SamplePlanJson. */
	FUnrealCanvasInstallChecklist MakePlannedChecklist(FAutomationTestBase& Test)
	{
		FUnrealCanvasInstallChecklist Checklist;
		Checklist.ApplyEvent(ParseOrFail(Test, Tag() + TEXT(" plan ") + SamplePlanJson()));
		return Checklist;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUnrealCanvasInstallEventParsePlan,
	"UnrealCanvas.Install.Checklist.Parse.Plan",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUnrealCanvasInstallEventParsePlan::RunTest(const FString& Parameters)
{
	using namespace UE::UnrealCanvasBridge::InstallChecklistTests;

	for (const FString& AnyTag : { Tag(), LegacyTag() })
	{
		const FUnrealCanvasInstallEvent Event = ParseOrFail(*this, AnyTag + TEXT(" plan ") + SamplePlanJson());
		TestTrue(*(AnyTag + TEXT(": a plan")), Event.Type == EUnrealCanvasInstallEventType::Plan);
		if (!TestEqual(*(AnyTag + TEXT(": both items, in order")), Event.PlanItems.Num(), 2))
		{
			continue;
		}
		const FUnrealCanvasInstallPlanItem& First = Event.PlanItems[0];
		TestEqual(TEXT("id"), First.Id, TEXT("sam2.1-base-plus-encoder"));
		TestEqual(TEXT("ns"), First.Namespace, TEXT("UnrealCanvasInstaller"));
		TestEqual(TEXT("key"), First.Key, TEXT("sam2.1-base-plus-encoder"));
		TestEqual(TEXT("label"), First.Label, TEXT("SAM 2.1 base-plus encoder"));
		TestEqual(TEXT("bytes"), First.Bytes, static_cast<int64>(277472674));
		TestEqual(TEXT("second id"), Event.PlanItems[1].Id, TEXT("da3-source"));
	}

	// Quotes, a backslash, a \u escape and raw non-ASCII in a label; unknown fields at both levels;
	// a plan with ns and key left out falls back to the contract's constants.
	const FString Tricky = Tag() + TEXT(" plan ")
		+ TEXT(R"({"v":1,"future":{"x":[1,2]},"items":[{"id":"new.item_1","label":"Le \"modèle\" \\ 深度 é","bytes":5,"sha":"ab"}]})");
	const FUnrealCanvasInstallEvent TrickyEvent = ParseOrFail(*this, Tricky);
	if (TestEqual(TEXT("one item"), TrickyEvent.PlanItems.Num(), 1))
	{
		const FUnrealCanvasInstallPlanItem& Item = TrickyEvent.PlanItems[0];
		TestEqual(TEXT("quotes, backslash and non-ASCII survive"), Item.Label, FString(TEXT("Le \"modèle\" \\ 深度 é")));
		TestEqual(TEXT("missing ns is the String Table id"), Item.Namespace, FString(UE::UnrealCanvas::ExternalNames::InstallerStringTableId));
		TestEqual(TEXT("missing key is the id"), Item.Key, TEXT("new.item_1"));
	}

	// An empty plan is still a plan.
	TestEqual(TEXT("empty items"), ParseOrFail(*this, Tag() + TEXT(R"( plan {"v":1,"items":[]})")).PlanItems.Num(), 0);

	// Negative sizes clamp, as the manifest parser's do.
	const FUnrealCanvasInstallEvent Negative = ParseOrFail(*this, Tag() + TEXT(R"( plan {"v":1,"items":[{"id":"a","bytes":-4}]})"));
	TestEqual(TEXT("negative bytes clamp"), Negative.PlanItems.Num() == 1 ? Negative.PlanItems[0].Bytes : -1, static_cast<int64>(0));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUnrealCanvasInstallEventParseItemVerbs,
	"UnrealCanvas.Install.Checklist.Parse.ItemVerbs",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUnrealCanvasInstallEventParseItemVerbs::RunTest(const FString& Parameters)
{
	using namespace UE::UnrealCanvasBridge::InstallChecklistTests;

	for (const FString& AnyTag : { Tag(), LegacyTag() })
	{
		const FString Item = AnyTag + TEXT(" item sam2.1-large-encoder ");

		const FUnrealCanvasInstallEvent Start = ParseOrFail(*this, Item + TEXT("start"));
		TestTrue(TEXT("start"), Start.Type == EUnrealCanvasInstallEventType::ItemStart);
		TestEqual(TEXT("start id"), Start.ItemId, TEXT("sam2.1-large-encoder"));

		const FUnrealCanvasInstallEvent Bytes = ParseOrFail(*this, Item + TEXT("bytes 1048576 277472674"));
		TestTrue(TEXT("bytes"), Bytes.Type == EUnrealCanvasInstallEventType::ItemBytes);
		TestEqual(TEXT("bytes done"), Bytes.BytesDone, static_cast<int64>(1048576));
		TestEqual(TEXT("bytes total"), Bytes.BytesTotal, static_cast<int64>(277472674));

		// Past 2^32, as a multi-gigabyte model is.
		TestEqual(TEXT("64-bit counts"), ParseOrFail(*this, Item + TEXT("bytes 5000000000 6000000000")).BytesDone, static_cast<int64>(5000000000));

		TestTrue(TEXT("done"), ParseOrFail(*this, Item + TEXT("done")).Type == EUnrealCanvasInstallEventType::ItemDone);
		TestTrue(TEXT("skipped"), ParseOrFail(*this, Item + TEXT("skipped")).Type == EUnrealCanvasInstallEventType::ItemSkipped);

		const FUnrealCanvasInstallEvent Failed = ParseOrFail(*this, Item + TEXT("failed sha256 mismatch: expected \"ab\", got \"cd\" (données)"));
		TestTrue(TEXT("failed"), Failed.Type == EUnrealCanvasInstallEventType::ItemFailed);
		TestEqual(TEXT("failed message runs to the end of the line"), Failed.Message,
			FString(TEXT("sha256 mismatch: expected \"ab\", got \"cd\" (données)")));

		TestEqual(TEXT("failed without a message"), ParseOrFail(*this, Item + TEXT("failed")).Message, FString());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUnrealCanvasInstallEventParseMalformed,
	"UnrealCanvas.Install.Checklist.Parse.MalformedAndUnknown",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUnrealCanvasInstallEventParseMalformed::RunTest(const FString& Parameters)
{
	using namespace UE::UnrealCanvasBridge::InstallChecklistTests;

	const int32 NotEvent = static_cast<int32>(EUnrealCanvasInstallLineKind::NotEvent);
	const int32 Ignored = static_cast<int32>(EUnrealCanvasInstallLineKind::Ignored);

	// Not events at all: the drains handle these exactly as before.
	TestEqual(TEXT("untagged output"), static_cast<int32>(Kind(TEXT("Downloading SAM 2.1 ..."))), NotEvent);
	TestEqual(TEXT("empty line"), static_cast<int32>(Kind(FString())), NotEvent);
	TestEqual(TEXT("a progress line is TryGetProgressRemainder's"), static_cast<int32>(Kind(Tag() + TEXT(" progress 42 Extracting"))), NotEvent);
	TestEqual(TEXT("a legacy progress line too"), static_cast<int32>(Kind(LegacyTag() + TEXT(" progress 42 Extracting"))), NotEvent);
	TestEqual(TEXT("a tag mid-line is no event"), static_cast<int32>(Kind(TEXT("echo ") + Tag() + TEXT(" item a done"))), NotEvent);

	// Unknown verbs and item events are dropped, not errors.
	TestEqual(TEXT("unknown verb"), static_cast<int32>(Kind(Tag() + TEXT(" summary {\"ok\":true}"))), Ignored);
	TestEqual(TEXT("unknown item event"), static_cast<int32>(Kind(Tag() + TEXT(" item a paused"))), Ignored);
	TestEqual(TEXT("verbs are case-sensitive"), static_cast<int32>(Kind(Tag() + TEXT(" ITEM a done"))), Ignored);

	// Malformed.
	TestEqual(TEXT("bare tag"), static_cast<int32>(Kind(Tag())), Ignored);
	TestEqual(TEXT("tag glued to its verb"), static_cast<int32>(Kind(Tag() + TEXT("plan {}"))), Ignored);
	TestEqual(TEXT("item without id"), static_cast<int32>(Kind(Tag() + TEXT(" item"))), Ignored);
	TestEqual(TEXT("item without event"), static_cast<int32>(Kind(Tag() + TEXT(" item a"))), Ignored);
	TestEqual(TEXT("id outside the allowed set"), static_cast<int32>(Kind(Tag() + TEXT(" item a/b done"))), Ignored);
	TestEqual(TEXT("non-ASCII id"), static_cast<int32>(Kind(Tag() + TEXT(" item 深度 done"))), Ignored);
	TestEqual(TEXT("two spaces before the id"), static_cast<int32>(Kind(Tag() + TEXT(" item  a done"))), Ignored);
	TestEqual(TEXT("bytes with one count"), static_cast<int32>(Kind(Tag() + TEXT(" item a bytes 10"))), Ignored);
	TestEqual(TEXT("bytes not a number"), static_cast<int32>(Kind(Tag() + TEXT(" item a bytes ten 20"))), Ignored);
	TestEqual(TEXT("negative bytes"), static_cast<int32>(Kind(Tag() + TEXT(" item a bytes -1 20"))), Ignored);
	TestEqual(TEXT("plan that is not JSON"), static_cast<int32>(Kind(Tag() + TEXT(" plan {\"v\":1,\"items\":["))), Ignored);
	TestEqual(TEXT("plan that is a JSON array"), static_cast<int32>(Kind(Tag() + TEXT(" plan [1]"))), Ignored);
	TestEqual(TEXT("plan without items"), static_cast<int32>(Kind(Tag() + TEXT(" plan {\"v\":1}"))), Ignored);
	TestEqual(TEXT("plan of a breaking version"), static_cast<int32>(Kind(Tag() + TEXT(" plan {\"v\":2,\"items\":[]}"))), Ignored);
	TestEqual(TEXT("plan without a version"), static_cast<int32>(Kind(Tag() + TEXT(" plan {\"items\":[]}"))), Ignored);
	TestEqual(TEXT("plan item without id"), static_cast<int32>(Kind(Tag() + TEXT(" plan {\"v\":1,\"items\":[{\"label\":\"x\"}]}"))), Ignored);
	TestEqual(TEXT("plan naming an item twice"),
		static_cast<int32>(Kind(Tag() + TEXT(" plan {\"v\":1,\"items\":[{\"id\":\"a\"},{\"id\":\"a\"}]}"))), Ignored);

	// The drain keeps going after a bad line, and keeps protocol noise out of the failure card.
	FUnrealCanvasChildProcess Child;
	Child.AppendOutput(Tag() + TEXT(" plan {broken\n") + Tag() + TEXT(" frobnicate\n") + Tag() + TEXT(" plan ") + SamplePlanJson() + TEXT("\n"));
	TestTrue(TEXT("a good plan after bad lines still lands"), Child.GetChecklist().HasPlan());
	TestFalse(TEXT("ignored lines stay out of the tail"), Child.GetOutputTail().Contains(Tag()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUnrealCanvasInstallChecklistStateMachine,
	"UnrealCanvas.Install.Checklist.StateMachine",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUnrealCanvasInstallChecklistStateMachine::RunTest(const FString& Parameters)
{
	using namespace UE::UnrealCanvasBridge::InstallChecklistTests;

	FUnrealCanvasInstallChecklist Checklist;
	TestFalse(TEXT("no plan yet"), Checklist.HasPlan());
	const uint32 EmptyGeneration = Checklist.GetPlanGeneration();

	// An item event before any plan has nothing to land on.
	TestFalse(TEXT("item before plan is dropped"), Checklist.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item da3-source start"))));
	TestEqual(TEXT("still no rows"), Checklist.GetItems().Num(), 0);

	Checklist = MakePlannedChecklist(*this);
	TestTrue(TEXT("plan"), Checklist.HasPlan());
	TestNotEqual(TEXT("a plan changes the generation"), Checklist.GetPlanGeneration(), EmptyGeneration);
	if (!TestEqual(TEXT("two rows"), Checklist.GetItems().Num(), 2))
	{
		return false;
	}
	const FUnrealCanvasInstallChecklistItem& Encoder = Checklist.GetItems()[0];
	const FUnrealCanvasInstallChecklistItem& Source = Checklist.GetItems()[1];
	TestTrue(TEXT("rows start pending"), Encoder.State == EState::Pending && Source.State == EState::Pending);
	TestEqual(TEXT("pending shows no progress"), Encoder.GetProgress(), 0.0f);
	TestEqual(TEXT("size from the plan"), Encoder.GetDisplaySize(), static_cast<int64>(277472674));

	// A second plan in one run is ignored rather than reordering the rows.
	TestFalse(TEXT("second plan ignored"), Checklist.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(R"( plan {"v":1,"items":[{"id":"x"}]})"))));
	TestEqual(TEXT("rows unchanged"), Checklist.GetItems().Num(), 2);

	// Pending -> Downloading -> Installed, under the legacy tag for good measure.
	TestTrue(TEXT("start"), Checklist.ApplyEvent(ParseOrFail(*this, LegacyTag() + TEXT(" item sam2.1-base-plus-encoder start"))));
	TestTrue(TEXT("downloading"), Encoder.State == EState::Downloading);
	TestFalse(TEXT("a repeated start changes nothing"), Checklist.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item sam2.1-base-plus-encoder start"))));

	Checklist.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item sam2.1-base-plus-encoder bytes 138736337 277472674")));
	TestEqual(TEXT("half way"), Encoder.GetProgress(), 0.5f);
	TestEqual(TEXT("percent text"), SUnrealCanvasInstallChecklist::DescribeState(Encoder).ToString(),
		FText::Format(NSLOCTEXT("UnrealCanvasInstall", "ChecklistDownloading", "Downloading {0}"), FText::AsPercent(0.5f)).ToString());

	// A total of 0 falls back on the plan's size, and progress never passes 1.
	Checklist.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item sam2.1-base-plus-encoder bytes 277472674 0")));
	TestEqual(TEXT("unknown total uses the plan's"), Encoder.GetProgress(), 1.0f);
	Checklist.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item sam2.1-base-plus-encoder bytes 900 100")));
	TestEqual(TEXT("clamped"), Encoder.GetProgress(), 1.0f);

	TestTrue(TEXT("done"), Checklist.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item sam2.1-base-plus-encoder done"))));
	TestTrue(TEXT("installed"), Encoder.State == EState::Installed);
	TestEqual(TEXT("installed is complete"), Encoder.GetProgress(), 1.0f);

	// Terminal states are final.
	TestFalse(TEXT("failed after done is ignored"), Checklist.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item sam2.1-base-plus-encoder failed late"))));
	TestFalse(TEXT("bytes after done is ignored"), Checklist.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item sam2.1-base-plus-encoder bytes 1 2"))));
	TestTrue(TEXT("still installed"), Encoder.State == EState::Installed);

	// Ids are matched exactly, and ids outside the plan are dropped.
	TestFalse(TEXT("unplanned id"), Checklist.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item ffmpeg done"))));
	TestFalse(TEXT("ids are case-sensitive"), Checklist.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item DA3-SOURCE done"))));

	// Pending -> AlreadyInstalled.
	FUnrealCanvasInstallChecklist Skipped = MakePlannedChecklist(*this);
	Skipped.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item da3-source skipped")));
	TestTrue(TEXT("already installed"), Skipped.GetItems()[1].State == EState::AlreadyInstalled);
	TestEqual(TEXT("already installed text"), SUnrealCanvasInstallChecklist::DescribeState(Skipped.GetItems()[1]).ToString(), TEXT("Already installed"));

	// Downloading -> Failed, keeping the runner's message for the tooltip.
	Checklist.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item da3-source bytes 10 1000")));
	TestTrue(TEXT("failed"), Checklist.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item da3-source failed HTTP 503 from \"huggingface.co\""))));
	TestTrue(TEXT("failed state"), Source.State == EState::Failed);
	TestEqual(TEXT("failure message"), Source.FailureMessage.ToString(), FString(TEXT("HTTP 503 from \"huggingface.co\"")));
	TestEqual(TEXT("failed text"), SUnrealCanvasInstallChecklist::DescribeState(Source).ToString(), TEXT("Failed"));

	// A failed run settles whatever it left open as Failed, and nothing it finished.
	FUnrealCanvasInstallChecklist Cut = MakePlannedChecklist(*this);
	Cut.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item sam2.1-base-plus-encoder start")));
	Cut.MarkRunEnded(false);
	TestTrue(TEXT("interrupted download fails"), Cut.GetItems()[0].State == EState::Failed);
	TestFalse(TEXT("with a reason"), Cut.GetItems()[0].FailureMessage.IsEmpty());
	TestTrue(TEXT("unreached item fails"), Cut.GetItems()[1].State == EState::Failed);
	Checklist.MarkRunEnded(false);
	TestTrue(TEXT("a finished item stays installed"), Encoder.State == EState::Installed);
	TestTrue(TEXT("a failed item stays failed"), Source.State == EState::Failed);

	// A successful run settles them as FinishDownloadItems does: downloading -> Installed, unreached -> AlreadyInstalled.
	FUnrealCanvasInstallChecklist Clean = MakePlannedChecklist(*this);
	Clean.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item sam2.1-base-plus-encoder start")));
	Clean.MarkRunEnded(true);
	TestTrue(TEXT("unreported download installed after a clean exit"), Clean.GetItems()[0].State == EState::Installed);
	TestTrue(TEXT("unreached item already installed after a clean exit"), Clean.GetItems()[1].State == EState::AlreadyInstalled);
	TestTrue(TEXT("no failure text after a clean exit"), Clean.GetItems()[0].FailureMessage.IsEmpty() && Clean.GetItems()[1].FailureMessage.IsEmpty());

	// A clean exit does not undo an item the runner reported failed.
	FUnrealCanvasInstallChecklist Partial = MakePlannedChecklist(*this);
	Partial.ApplyEvent(ParseOrFail(*this, Tag() + TEXT(" item da3-source failed disk full")));
	Partial.MarkRunEnded(true);
	TestTrue(TEXT("reported failure survives a clean exit"), Partial.GetItems()[1].State == EState::Failed);

	// Reset is a new run: no plan, and a new generation for the view.
	const uint32 PlannedGeneration = Cut.GetPlanGeneration();
	Cut.Reset();
	TestFalse(TEXT("reset clears the plan"), Cut.HasPlan());
	TestEqual(TEXT("reset clears the rows"), Cut.GetItems().Num(), 0);
	TestNotEqual(TEXT("reset changes the generation"), Cut.GetPlanGeneration(), PlannedGeneration);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUnrealCanvasInstallChecklistNoPlanBackCompat,
	"UnrealCanvas.Install.Checklist.NoPlanBackCompat",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUnrealCanvasInstallChecklistNoPlanBackCompat::RunTest(const FString& Parameters)
{
	using namespace UE::UnrealCanvasBridge::InstallChecklistTests;

	// What install-assets.py in a server build older than C2 prints: progress lines and prose.
	const FString OldRunnerOutput = LegacyTag() + TEXT(" progress 0 Starting SAM 2.1 base-plus encoder\n")
		+ TEXT("error: sam2.1-base-plus-decoder: download failed\n")
		+ LegacyTag() + TEXT(" progress 40 Downloading SAM 2.1 base-plus encoder\n")
		+ LegacyTag() + TEXT(" progress 100 Installed\n");

	FUnrealCanvasChildProcess Child;
	TArray<FString> OutputLines;
	TArray<FString> ProgressMessages;
	int32 InstallEvents = 0;
	Child.OnOutputLine().BindLambda([&OutputLines](const FString& Line) { OutputLines.Add(Line); });
	Child.OnProgressLine().BindLambda([&ProgressMessages](float, const FString& Message) { ProgressMessages.Add(Message); });
	Child.OnInstallEvent().BindLambda([&InstallEvents](const FUnrealCanvasInstallEvent&) { ++InstallEvents; });

	Child.AppendOutput(OldRunnerOutput);
	TestEqual(TEXT("progress as before"), Child.GetProgress(), 1.0f);
	TestEqual(TEXT("message as before"), Child.GetProgressMessage().ToString(), TEXT("Installed"));
	TestEqual(TEXT("every progress line still reported"), ProgressMessages.Num(), 3);
	TestEqual(TEXT("prose still reported"), OutputLines.Num(), 1);
	TestEqual(TEXT("prose still in the tail"), Child.GetOutputTail(), FString(TEXT("error: sam2.1-base-plus-decoder: download failed\n")));
	TestEqual(TEXT("no install events"), InstallEvents, 0);
	TestFalse(TEXT("no plan"), Child.GetChecklist().HasPlan());
	TestTrue(TEXT("the checklist view is collapsed"),
		SUnrealCanvasInstallChecklist::GetVisibilityFor(&Child.GetChecklist()) == EVisibility::Collapsed);

	// Item events with no plan before them change nothing either.
	Child.AppendOutput(Tag() + TEXT(" item sam2.1-base-plus-encoder done\n"));
	TestEqual(TEXT("still no rows"), Child.GetChecklist().GetItems().Num(), 0);
	TestTrue(TEXT("still collapsed"), SUnrealCanvasInstallChecklist::GetVisibilityFor(&Child.GetChecklist()) == EVisibility::Collapsed);
	TestTrue(TEXT("collapsed with no installer at all"), SUnrealCanvasInstallChecklist::GetVisibilityFor(nullptr) == EVisibility::Collapsed);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUnrealCanvasInstallChecklistChildDrain,
	"UnrealCanvas.Install.Checklist.ChildDrain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUnrealCanvasInstallChecklistChildDrain::RunTest(const FString& Parameters)
{
	using namespace UE::UnrealCanvasBridge::InstallChecklistTests;

	FUnrealCanvasChildProcess Child;
	TArray<EUnrealCanvasInstallEventType> Seen;
	Child.OnInstallEvent().BindLambda([&Seen](const FUnrealCanvasInstallEvent& Event) { Seen.Add(Event.Type); });

	// Pipe reads split anywhere, including inside the plan's JSON; CRLF endings are trimmed.
	const FString Plan = Tag() + TEXT(" plan ") + SamplePlanJson() + TEXT("\r\n");
	Child.AppendOutput(Plan.Left(40));
	TestFalse(TEXT("nothing from half a plan"), Child.GetChecklist().HasPlan());
	Child.AppendOutput(Plan.RightChop(40));
	TestTrue(TEXT("plan lands once whole"), Child.GetChecklist().HasPlan());
	TestTrue(TEXT("visible with a plan"), SUnrealCanvasInstallChecklist::GetVisibilityFor(&Child.GetChecklist()) == EVisibility::Visible);

	Child.AppendOutput(Tag() + TEXT(" progress 10 Starting SAM 2.1 base-plus encoder\n")
		+ Tag() + TEXT(" item sam2.1-base-plus-encoder start\n")
		+ Tag() + TEXT(" item sam2.1-base-plus-encoder bytes 277472674 277472674\n")
		+ Tag() + TEXT(" item sam2.1-base-plus-encoder done\n")
		+ Tag() + TEXT(" item da3-source failed disk full\n"));

	TestEqual(TEXT("progress lines still drive the overall bar"), Child.GetProgress(), 0.1f);
	TestEqual(TEXT("every event delivered"), Seen.Num(), 5);
	TestTrue(TEXT("encoder installed"), Child.GetChecklist().GetItems()[0].State == FUnrealCanvasInstallChecklistItem::EState::Installed);
	TestTrue(TEXT("source failed"), Child.GetChecklist().GetItems()[1].State == FUnrealCanvasInstallChecklistItem::EState::Failed);
	TestTrue(TEXT("events stay out of the failure card"), Child.GetOutputTail().IsEmpty());

	// A new run starts with no plan.
	Child.Reset();
	TestFalse(TEXT("reset clears the checklist"), Child.GetChecklist().HasPlan());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUnrealCanvasInstallChecklistLabels,
	"UnrealCanvas.Install.Checklist.Labels",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUnrealCanvasInstallChecklistLabels::RunTest(const FString& Parameters)
{
	RegisterInstallerStringTable();

	// The macro takes literals, so check it registered the id the lookups use.
	const FStringTableConstPtr Table = FStringTableRegistry::Get().FindStringTable(FName(UE::UnrealCanvas::ExternalNames::InstallerStringTableId));
	if (!TestTrue(TEXT("table registered under InstallerStringTableId"), Table.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("table namespace"), Table->GetNamespace(), FString(UE::UnrealCanvas::ExternalNames::InstallerStringTableId));

	// UnrealCanvasInstaller.csv, as the generator (installer-stringtable.py) writes it: sorted by key.
	const TPair<const TCHAR*, const TCHAR*> Expected[] = {
		{ TEXT("da3-base-config"), TEXT("Depth Anything 3 Base configuration") },
		{ TEXT("da3-base-weights"), TEXT("Depth Anything 3 Base weights") },
		{ TEXT("da3-source"), TEXT("Depth Anything 3 code") },
		{ TEXT("sam2.1-base-plus-decoder"), TEXT("SAM 2.1 base-plus decoder") },
		{ TEXT("sam2.1-base-plus-encoder"), TEXT("SAM 2.1 base-plus encoder") },
		{ TEXT("sam2.1-large-decoder"), TEXT("SAM 2.1 large decoder") },
		{ TEXT("sam2.1-large-encoder"), TEXT("SAM 2.1 large encoder") },
	};
	for (const TPair<const TCHAR*, const TCHAR*>& Entry : Expected)
	{
		FString SourceString;
		TestTrue(*FString::Printf(TEXT("%s is in the CSV"), Entry.Key), Table->GetSourceString(FTextKey(Entry.Key), SourceString));
		TestEqual(*FString::Printf(TEXT("%s source string"), Entry.Key), SourceString, FString(Entry.Value));
	}

	// The file is the generator's output byte for byte: header, rows sorted by key, no quoting, no BOM.
	// Line endings are left out of the comparison: the CSV is a p4 text file, so a client with
	// LineEnd local (every Windows workspace) syncs it with \r\n.
	{
		const FString CsvPath = FPaths::Combine(FPaths::EngineContentDir(),
			TEXT("../Plugins/Developer/UnrealCanvas/UnrealCanvasBridge/Content/Localization/UnrealCanvasInstaller.csv"));
		TArray<uint8> Bytes;
		if (TestTrue(TEXT("CSV is readable"), FFileHelper::LoadFileToArray(Bytes, *CsvPath)))
		{
			Bytes.RemoveAll([](const uint8 Byte) { return Byte == '\r'; });
			FString ExpectedCsv = TEXT("Key,SourceString\n");
			for (const TPair<const TCHAR*, const TCHAR*>& Entry : Expected)
			{
				ExpectedCsv += FString::Printf(TEXT("%s,%s\n"), Entry.Key, Entry.Value);
			}
			const FTCHARToUTF8 ExpectedUtf8(*ExpectedCsv);
			TestEqual(TEXT("CSV size"), Bytes.Num(), ExpectedUtf8.Length());
			TestTrue(TEXT("CSV bytes match the generator's output"), Bytes.Num() == ExpectedUtf8.Length()
				&& FMemory::Memcmp(Bytes.GetData(), ExpectedUtf8.Get(), Bytes.Num()) == 0);
		}
	}

	// A known key resolves through the table, not the plan's label.
	FUnrealCanvasInstallPlanItem Known;
	Known.Id = Known.Key = TEXT("da3-source");
	Known.Namespace = UE::UnrealCanvas::ExternalNames::InstallerStringTableId;
	Known.Label = TEXT("a label the plan sent");
	const FText KnownLabel = GetInstallItemDisplayLabel(Known);
	TestTrue(TEXT("known key comes from the String Table"), KnownLabel.IsFromStringTable());
	TestEqual(TEXT("known key text"), KnownLabel.ToString(), TEXT("Depth Anything 3 code"));

	// A key added since the last gather falls back to the plan's label.
	FUnrealCanvasInstallPlanItem NewItem = Known;
	NewItem.Id = NewItem.Key = TEXT("brand-new-model");
	NewItem.Label = TEXT("Brand new model");
	TestEqual(TEXT("missing key uses the label"), GetInstallItemDisplayLabel(NewItem).ToString(), TEXT("Brand new model"));

	// So does an item naming another table.
	FUnrealCanvasInstallPlanItem OtherTable = Known;
	OtherTable.Namespace = TEXT("SomeOtherTable");
	TestEqual(TEXT("other namespace uses the label"), GetInstallItemDisplayLabel(OtherTable).ToString(), TEXT("a label the plan sent"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FUnrealCanvasInstallServerLanguageEnvironment,
	"UnrealCanvas.Install.Checklist.ServerLanguageEnvironment",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FUnrealCanvasInstallServerLanguageEnvironment::RunTest(const FString& Parameters)
{
	const TArray<TPair<FString, FString>> Variables = MakeServerLanguageEnvironment();
	const TPair<FString, FString>* Language = Variables.FindByPredicate([](const TPair<FString, FString>& Variable)
		{ return Variable.Key == UE::UnrealCanvas::ExternalNames::LanguageEnvVar; });
	const TPair<FString, FString>* Locale = Variables.FindByPredicate([](const TPair<FString, FString>& Variable)
		{ return Variable.Key == UE::UnrealCanvas::ExternalNames::LocaleEnvVar; });
	if (TestNotNull(TEXT("language"), Language))
	{
		TestEqual(TEXT("language is the editor's"), Language->Value, FInternationalization::Get().GetCurrentLanguage()->GetName());
	}
	if (TestNotNull(TEXT("locale"), Locale))
	{
		TestEqual(TEXT("locale is the editor's"), Locale->Value, FInternationalization::Get().GetCurrentLocale()->GetName());
	}

	// Set for the scope, then put back: unset stays unset, and a set value is restored.
	const TCHAR* UnsetName = TEXT("UNREALCANVAS_TEST_UNSET_VAR");
	const TCHAR* SetName = TEXT("UNREALCANVAS_TEST_SET_VAR");
	FPlatformMisc::SetEnvironmentVar(UnsetName, TEXT(""));
	FPlatformMisc::SetEnvironmentVar(SetName, TEXT("before"));
	{
		const FUnrealCanvasScopedChildEnvironment Scoped({ { UnsetName, TEXT("zh-Hans") }, { SetName, TEXT("pt-BR") } });
		TestEqual(TEXT("set in scope"), FPlatformMisc::GetEnvironmentVariable(UnsetName), TEXT("zh-Hans"));
		TestEqual(TEXT("overridden in scope"), FPlatformMisc::GetEnvironmentVariable(SetName), TEXT("pt-BR"));
	}
	TestEqual(TEXT("unset again after"), FPlatformMisc::GetEnvironmentVariable(UnsetName), FString());
	TestEqual(TEXT("restored after"), FPlatformMisc::GetEnvironmentVariable(SetName), TEXT("before"));
	FPlatformMisc::SetEnvironmentVar(SetName, TEXT(""));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
