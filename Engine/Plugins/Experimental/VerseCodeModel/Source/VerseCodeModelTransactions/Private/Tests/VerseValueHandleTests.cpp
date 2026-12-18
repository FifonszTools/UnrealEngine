// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Internationalization/Text.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"
#include "VerseEditScope.h"
#include "VerseValueHandle.h"

namespace UE::VerseCodeModel::Transactions::ValueHandleTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/** The licensee convention the panel toolkit is built for: scalar fields, an array of archetypes, and a subclass. */
constexpr const TCHAR* QuestSnippet = TEXT(R"(
	handle_quest_step<public> := class:
	    Name<public>:string = ""
	    Count<public>:int = 1

	handle_quest<public> := class:
	    Title<public>:string = "Untitled"
	    Reward<public>:int = 10
	    Steps<public>:[]handle_quest_step = array{handle_quest_step{Name := "Find key", Count := 3}, handle_quest_step{Name := "Open door"}}

	handle_dragon_quest<public> := class(handle_quest):
	    Reward<override>:int = 500
)");

static void ResetUndoBuffer()
{
	GEditor->ResetTransaction(FText::FromString(TEXT("Verse value handle test")));
}

static TSharedRef<FVerseCodeModelTransactionContext> MakeTransactions(const FVerseCodeModelTestScope& Scope)
{
	return FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get());
}

static UE::Core::FVersePath QuestPath()
{
	return FVerseCodeModelTestScope::MakeTestVersePath(TEXT("handle_quest"));
}

static UE::Core::FVersePath DragonPath()
{
	return FVerseCodeModelTestScope::MakeTestVersePath(TEXT("handle_dragon_quest"));
}

static FString ReadString(const FVerseValueHandle& Handle)
{
	FString Value;
	return Handle.GetValue(Value) == EVerseHandleResult::Ok ? Value : FString(TEXT("<not a string>"));
}

static int64 ReadInt(const FVerseValueHandle& Handle)
{
	int64 Value = 0;
	return Handle.GetValue(Value) == EVerseHandleResult::Ok ? Value : int64(INDEX_NONE);
}

/** The steps' names in order, joined by commas. */
static FString StepNames(const FVerseValueHandle& Steps)
{
	TArray<FString> Names;
	for (int32 Index = 0; Index < Steps.GetNumElements(); ++Index)
	{
		Names.Add(ReadString(Steps.GetElement(Index).GetChild(TEXT("Name"))));
	}
	return FString::Join(Names, TEXT(","));
}

} // namespace UE::VerseCodeModel::Transactions::ValueHandleTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseValueHandleScalarTest, "System.VerseCodeModel.ValueHandle.Scalars", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseValueHandleScalarTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::ValueHandleTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(QuestSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	const FVerseValueHandle Title = FVerseValueHandle::MakeField(Transactions, QuestPath(), TEXT("Title"));
	const FVerseValueHandle Reward = FVerseValueHandle::MakeField(Transactions, QuestPath(), TEXT("Reward"));

	TestTrue(TEXT("Title resolves"), Title.IsValid());
	TestTrue(TEXT("Title is editable"), Title.IsEditable());
	TestEqual(TEXT("Title reads its initializer"), ReadString(Title), FString(TEXT("Untitled")));
	TestEqual(TEXT("Reward reads its initializer"), ReadInt(Reward), int64(10));

	int64 WrongRead = 0;
	TestEqual(TEXT("Reading Title as an int is the wrong kind"), Title.GetValue(WrongRead), EVerseHandleResult::WrongKind);
	FText Refusal;
	TestEqual(TEXT("Writing Title as an int is the wrong kind"), Title.SetValue(int64(3), &Refusal), EVerseHandleResult::WrongKind);
	TestFalse(TEXT("A wrong kind says why"), Refusal.IsEmpty());
	TestFalse(TEXT("A wrong kind records nothing"), GEditor->Trans->CanUndo());

	TestEqual(TEXT("Sets Title"), Title.SetValue(TEXT("Dragon hunt"), &Refusal), EVerseHandleResult::Ok);
	TestTrue(TEXT("Ok leaves no refusal"), Refusal.IsEmpty());
	TestEqual(TEXT("Sets Reward"), Reward.SetValue(int64(25)), EVerseHandleResult::Ok);
	TestEqual(TEXT("Title reads back"), ReadString(Title), FString(TEXT("Dragon hunt")));

	TestTrue(TEXT("Undoes Reward on its own"), GEditor->UndoTransaction());
	TestEqual(TEXT("Reward is back"), ReadInt(Reward), int64(10));
	TestEqual(TEXT("Title is still set"), ReadString(Title), FString(TEXT("Dragon hunt")));
	TestTrue(TEXT("Undoes Title"), GEditor->UndoTransaction());
	TestEqual(TEXT("Title is back"), ReadString(Title), FString(TEXT("Untitled")));

	// Inside an open scope the writes are one action.
	{
		FVerseEditScope Edit(Transactions, QuestPath(), FText::FromString(TEXT("Retitle and reprice")));
		Title.SetValue(TEXT("A"));
		Reward.SetValue(int64(1));
	}
	TestTrue(TEXT("One undo takes both back"), GEditor->UndoTransaction());
	TestEqual(TEXT("Title is back after the joined undo"), ReadString(Title), FString(TEXT("Untitled")));
	TestEqual(TEXT("Reward is back after the joined undo"), ReadInt(Reward), int64(10));

	// A handle holds a path, not a node: after a build replaces every node, it reads the new program's value.
	TestEqual(TEXT("Sets Title before the build"), Title.SetValue(TEXT("Unsaved")), EVerseHandleResult::Ok);
	ResetUndoBuffer();
	TestTrue(TEXT("Builds again"), Scope.Recompile());
	TestEqual(TEXT("Title reads the rebuilt program's value"), ReadString(Title), FString(TEXT("Untitled")));
	TestEqual(TEXT("And still writes"), Title.SetValue(TEXT("After the build")), EVerseHandleResult::Ok);
	TestEqual(TEXT("Title reads back after the build"), ReadString(Title), FString(TEXT("After the build")));

	const FVerseValueHandle Missing = FVerseValueHandle::MakeField(Transactions, QuestPath(), TEXT("Missing"));
	TestFalse(TEXT("A missing field does not resolve"), Missing.IsValid());
	TestEqual(TEXT("A missing field is stale"), Missing.SetValue(int64(1)), EVerseHandleResult::Stale);
	TestEqual(TEXT("A default handle is stale"), FVerseValueHandle().GetValue(WrongRead), EVerseHandleResult::Stale);

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseValueHandleArrayTest, "System.VerseCodeModel.ValueHandle.ArrayOfArchetypes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseValueHandleArrayTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::ValueHandleTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(QuestSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	const FVerseValueHandle Steps = FVerseValueHandle::MakeField(Transactions, QuestPath(), TEXT("Steps"));
	TestEqual(TEXT("Two steps"), Steps.GetNumElements(), 2);
	TestEqual(TEXT("Steps in source order"), StepNames(Steps), FString(TEXT("Find key,Open door")));
	TestEqual(TEXT("A nested member reads"), ReadInt(Steps.GetElement(0).GetChild(TEXT("Count"))), int64(3));
	TestEqual(TEXT("The handle's path is the toolset's dotted form"), Steps.GetElement(1).GetChild(TEXT("Name")).GetPath().ToString(), FString(TEXT("Steps.1.Name")));

	TestEqual(TEXT("Moves the second step first"), Steps.MoveElement(1, 0), EVerseHandleResult::Ok);
	TestEqual(TEXT("The order follows"), StepNames(Steps), FString(TEXT("Open door,Find key")));

	TestEqual(TEXT("Adds a step"), Steps.AddElement(), EVerseHandleResult::Ok);
	TestEqual(TEXT("Names the added step"), Steps.GetElement(2).GetChild(TEXT("Name")).SetValue(TEXT("Slay dragon")), EVerseHandleResult::Ok);
	TestEqual(TEXT("Inserts a step at the front"), Steps.InsertElement(0), EVerseHandleResult::Ok);
	TestEqual(TEXT("Four steps"), StepNames(Steps), FString(TEXT(",Open door,Find key,Slay dragon")));

	// Positional: the handle to element 1 now names what the insert pushed there.
	TestEqual(TEXT("Element 1 is the step the insert moved down"), ReadString(Steps.GetElement(1).GetChild(TEXT("Name"))), FString(TEXT("Open door")));

	TestEqual(TEXT("Removes the inserted step"), Steps.RemoveElement(0), EVerseHandleResult::Ok);
	FText Refusal;
	TestEqual(TEXT("A move out of range is refused"), Steps.MoveElement(0, 9, &Refusal), EVerseHandleResult::Refused);
	TestFalse(TEXT("With the model's reason"), Refusal.IsEmpty());
	AddInfo(FString::Printf(TEXT("Refusal: %s"), *Refusal.ToString()));
	TestEqual(TEXT("Moving a scalar is the wrong kind"), FVerseValueHandle::MakeField(Transactions, QuestPath(), TEXT("Reward")).MoveElement(0, 1), EVerseHandleResult::WrongKind);

	FString SourceText;
	TestTrue(TEXT("Regenerates"), Scope.GetCodeModel().Source().RegenerateClassSourceText(QuestPath(), SourceText));
	const FString Stripped = SourceText.Replace(TEXT(" "), TEXT(""));
	const int32 OpenDoor = Stripped.Find(TEXT("\"Opendoor\""));
	const int32 FindKey = Stripped.Find(TEXT("\"Findkey\""));
	const int32 Slay = Stripped.Find(TEXT("\"Slaydragon\""));
	TestTrue(TEXT("The source writes the steps in their new order"), OpenDoor != INDEX_NONE && OpenDoor < FindKey && FindKey < Slay);

	// Undo walks back one handle call at a time: remove, insert, name, add, move.
	for (int32 Step = 0; Step < 5; ++Step)
	{
		TestTrue(*FString::Printf(TEXT("Undo %d"), Step), GEditor->UndoTransaction());
	}
	TestEqual(TEXT("Back in source order"), StepNames(Steps), FString(TEXT("Find key,Open door")));
	TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseValueHandleDefaultTest, "System.VerseCodeModel.ValueHandle.Defaults", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseValueHandleDefaultTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::ValueHandleTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(QuestSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	const FVerseValueHandle QuestReward = FVerseValueHandle::MakeField(Transactions, QuestPath(), TEXT("Reward"));
	const FVerseValueHandle DragonReward = FVerseValueHandle::MakeField(Transactions, DragonPath(), TEXT("Reward"));
	const FVerseValueHandle DragonTitle = FVerseValueHandle::MakeField(Transactions, DragonPath(), TEXT("Title"));

	TestFalse(TEXT("A field the class declares has no other default"), QuestReward.DiffersFromDefault());
	FText Refusal;
	TestEqual(TEXT("So it cannot be reset"), QuestReward.ResetToDefault(&Refusal), EVerseHandleResult::Refused);
	TestFalse(TEXT("And says why"), Refusal.IsEmpty());

	TestTrue(TEXT("The override differs from the inherited value"), DragonReward.DiffersFromDefault());
	TestFalse(TEXT("An inherited field does not differ"), DragonTitle.DiffersFromDefault());
	TestEqual(TEXT("The inherited Title reads through the subclass"), ReadString(DragonTitle), FString(TEXT("Untitled")));

	// Writing an inherited field through the subclass overrides it there, leaving the supertype alone.
	TestEqual(TEXT("Sets the subclass's Title"), DragonTitle.SetValue(TEXT("Dragon"), &Refusal), EVerseHandleResult::Ok);
	AddInfo(Refusal.ToString());
	TestEqual(TEXT("The subclass reads the new Title"), ReadString(DragonTitle), FString(TEXT("Dragon")));
	TestEqual(TEXT("The supertype keeps its Title"), ReadString(FVerseValueHandle::MakeField(Transactions, QuestPath(), TEXT("Title"))), FString(TEXT("Untitled")));
	TestTrue(TEXT("The new override differs"), DragonTitle.DiffersFromDefault());

	TestEqual(TEXT("Resets the subclass's Title"), DragonTitle.ResetToDefault(&Refusal), EVerseHandleResult::Ok);
	TestEqual(TEXT("The inherited Title is back"), ReadString(DragonTitle), FString(TEXT("Untitled")));
	TestFalse(TEXT("And no longer differs"), DragonTitle.DiffersFromDefault());

	TestTrue(TEXT("Undoes the reset"), GEditor->UndoTransaction());
	TestEqual(TEXT("The override is back"), ReadString(DragonTitle), FString(TEXT("Dragon")));
	TestTrue(TEXT("Undoes the override"), GEditor->UndoTransaction());
	TestFalse(TEXT("The subclass inherits Title again"), DragonTitle.DiffersFromDefault());

	ResetUndoBuffer();
	return true;
}

#endif // WITH_AUTOMATION_TESTS
