// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Shapes/VerseCodeModelShapes.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"
#include "VerseEditScope.h"
#include "Shapes/VerseShapeEdits.h"

namespace UE::VerseCodeModel::Transactions::ShapeEditsTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

constexpr const TCHAR* Snippet = TEXT(R"VCM(
	shp_event<public> := class:

	shp_kill<public> := class(shp_event):
	    Count<public>:int = 0

	shp_talk<public> := class(shp_event):
	    Npc<public>:string = ""

	shp_base<public> := class<abstract>:
	    var Seen<public>:int = 0
	    Make_shp_a<public>()<transacts>:shp_a = shp_a{}
	    Make_shp_b<public>()<transacts>:shp_b = shp_b{}
	    OnEvent<public>(Event:shp_event)<transacts>:shp_base = Make_shp_a()

	shp_a<public> := class(shp_base):
	    OnEvent<override>(Event:shp_event)<transacts>:shp_base =
	        if (E := shp_kill[Event], E.Count > 3):
	            return Make_shp_b()
	        set Seen += 1
	        if (T := shp_talk[Event]):
	            return Make_shp_a()
	        (super:)OnEvent(Event)

	shp_b<public> := class(shp_base):
)VCM");

static FString TestPath(const TCHAR* Relative)
{
	return FVerseCodeModelTestScope::MakeTestVersePath(Relative).ToString();
}

static UE::Core::FVersePath ClassA()
{
	return FVerseCodeModelTestScope::MakeTestVersePath(TEXT("shp_a"));
}

static UE::Core::FVersePath ClassB()
{
	return FVerseCodeModelTestScope::MakeTestVersePath(TEXT("shp_b"));
}

static bool MakeShape(FAutomationTestBase& Test, FVerseShape& OutShape)
{
	const FString Json = FString::Printf(TEXT(R"VCM({
		"shape": "test_handler", "within": "OnEvent", "insert": "before-last",
		"pattern": "if ($E := $EventType[Event], $$$Guards):\n    return $Factory()",
		"holes": {
			"EventType": { "kind": "Identifier", "constraint": { "subtype_of": "%s" } },
			"Factory": { "kind": "Identifier", "constraint": { "subtype_of": "%s" } } },
		"defaults": { "E": "E" },
		"key": ["EventType", "Factory"],
		"hooks": ["OverrideOnCreate", "ClearBareOverride"] })VCM"), *TestPath(TEXT("shp_event")), *TestPath(TEXT("shp_base")));
	FText Error;
	return Test.TestTrue(FString::Printf(TEXT("The shape reads (%s)"), *Error.ToString()), FVerseShapes::FromJson(Json, OutShape, Error));
}

static void ResetUndoBuffer()
{
	GEditor->ResetTransaction(FText::FromString(TEXT("Verse shape edits test")));
}

static TSharedRef<FVerseCodeModelTransactionContext> MakeTransactions(const FVerseCodeModelTestScope& Scope)
{
	return FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get());
}

/** Counts OnModelEdited per class for as long as it lives. */
struct FEditedCounter
{
	explicit FEditedCounter(FVerseCodeModel& InCodeModel)
		: CodeModel(InCodeModel)
	{
		Handle = CodeModel.Event().OnModelEdited().AddLambda([this](const UE::Core::FVersePath& VersePath) { ++Counts.FindOrAdd(VersePath.ToString()); });
	}

	~FEditedCounter()
	{
		CodeModel.Event().OnModelEdited().Remove(Handle);
	}

	int32 Get(const UE::Core::FVersePath& VersePath) const
	{
		return Counts.FindRef(VersePath.ToString());
	}

	int32 Total() const
	{
		int32 Sum = 0;
		for (const TPair<FString, int32>& Pair : Counts)
		{
			Sum += Pair.Value;
		}
		return Sum;
	}

	FVerseCodeModel& CodeModel;

	FDelegateHandle Handle;

	TMap<FString, int32> Counts;
};

static UE::Core::FVersePath ClassBase()
{
	return FVerseCodeModelTestScope::MakeTestVersePath(TEXT("shp_base"));
}

/** A member shape over shp_base's factories: `$Name<public>()<transacts>:$Type = $Type{}`, keyed by name. */
static bool MakeFactoryShape(FAutomationTestBase& Test, FVerseShape& OutShape)
{
	const FString Json = FString::Printf(TEXT(R"VCM({
		"shape": "test_factory", "within": "@Members",
		"pattern": "$Name<public>()<transacts>:$Type = $Type{}",
		"holes": { "Type": { "constraint": { "subtype_of": "%s" } } },
		"key": ["Name"] })VCM"), *TestPath(TEXT("shp_base")));
	FText Error;
	return Test.TestTrue(FString::Printf(TEXT("The factory shape reads (%s)"), *Error.ToString()), FVerseShapes::FromJson(Json, OutShape, Error));
}

/** Every own function's declaration, one per line: what a member edit changes and undo puts back. */
static FString DeclarationsOf(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath)
{
	const TSharedPtr<const FVerseCodeModelClass> Class = CodeModel.FindClass(ClassVersePath).Pin();
	TArray<FString> Texts;
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class.IsValid() ? Class->GetFunctions(EVerseCodeModelFieldFilter::Own) : TArray<TSharedRef<const FVerseCodeModelFunction>>())
	{
		if (!Function->IsDeclarationRemoved())
		{
			Texts.Add(Function->GetDeclarationText());
		}
	}
	return FString::Join(Texts, TEXT("\n"));
}

static FString BodyOf(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath)
{
	const TSharedPtr<const FVerseCodeModelClass> Class = CodeModel.FindClass(ClassVersePath).Pin();
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Class.IsValid() ? Class->GetFunctions(EVerseCodeModelFieldFilter::Own) : TArray<TSharedRef<const FVerseCodeModelFunction>>())
	{
		if (Function->GetName() == TEXT("OnEvent"))
		{
			return Function->GetBodyText();
		}
	}
	return FString();
}

static FVerseShapeRead ReadA(const FVerseCodeModel& CodeModel, const FVerseShape& Shape)
{
	const TSharedPtr<const FVerseCodeModelClass> Class = CodeModel.FindClass(ClassA()).Pin();
	return Class.IsValid() ? FVerseShapes::Read(*Class, Shape) : FVerseShapeRead();
}

/** The edit stood, was announced once for the class, is one undo entry, and undo gives the body back as it was. */
static void TestOneActionAndUndo(FAutomationTestBase& Test, const TCHAR* What, const FVerseShapeEditResult& Result, const FEditedCounter& Counter, const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath, const FString& BodyBefore)
{
	Test.TestTrue(FString::Printf(TEXT("%s stands (%s)"), What, *Result.Refusal.ToString()), Result.bOk);
	Test.TestEqual(FString::Printf(TEXT("%s is announced once for the class"), What), Counter.Get(ClassVersePath), 1);
	Test.TestEqual(FString::Printf(TEXT("%s announces nothing else"), What), Counter.Total(), 1);
	Test.TestTrue(FString::Printf(TEXT("%s is one undo entry"), What), GEditor->UndoTransaction());
	Test.TestFalse(FString::Printf(TEXT("%s: nothing else to undo"), What), GEditor->Trans->CanUndo());
	Test.TestEqual(FString::Printf(TEXT("%s: undo puts the body back"), What), BodyOf(CodeModel, ClassVersePath), BodyBefore);
}

} // namespace UE::VerseCodeModel::Transactions::ShapeEditsTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseShapeEditsSetHoleTest, "System.VerseCodeModel.ShapeEdits.SetHole", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseShapeEditsSetHoleTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::ShapeEditsTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	FVerseShape Shape;
	if (!Scope.ReportCompiled(*this) || !MakeShape(*this, Shape))
	{
		return false;
	}
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	const FString Before = BodyOf(CodeModel, ClassA());

	struct FCase
	{
		const TCHAR* Hole;
		const TCHAR* Text;
		const TCHAR* Expected;
	};
	const FCase Cases[] = {
		{TEXT("Factory"), TEXT("Make_shp_a"), TEXT("if (E := shp_kill[Event], E.Count > 3):\n    return Make_shp_a()")},
		{TEXT("Guards"), TEXT("E.Count > 5\nE.Count < 9"), TEXT("if (E := shp_kill[Event], E.Count > 5, E.Count < 9):\n    return Make_shp_b()")},
		{TEXT("Guards"), TEXT(""), TEXT("if (E := shp_kill[Event]):\n    return Make_shp_b()")},
		// The definition-name hole binds an attribute; the guard's use of the old name stays as written.
		{TEXT("E"), TEXT("Kill"), TEXT("if (Kill := shp_kill[Event], E.Count > 3):\n    return Make_shp_b()")},
		{TEXT("EventType"), TEXT("shp_talk"), TEXT("if (E := shp_talk[Event], E.Count > 3):\n    return Make_shp_b()")},
	};
	for (const FCase& Case : Cases)
	{
		FEditedCounter Counter(CodeModel);
		const FVerseShapeEditResult Result = FVerseShapeEdits::SetHole(Transactions, ClassA(), Shape, 0, FName(Case.Hole), Case.Text);
		const FVerseShapeRead After = ReadA(CodeModel, Shape);
		TestEqual(FString::Printf(TEXT("Set $%s writes the handler"), Case.Hole), After.Rows.IsValidIndex(0) ? After.Rows[0].Text : FString(), FString(Case.Expected));
		TestTrue(FString::Printf(TEXT("Set $%s leaves the other statements as written"), Case.Hole), After.Rows.Num() == 4 && After.Rows[1].Text == TEXT("set Seen += 1"));
		TestOneActionAndUndo(*this, *FString::Printf(TEXT("Set $%s"), Case.Hole), Result, Counter, CodeModel, ClassA(), Before);
	}

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseShapeEditsCreateRemoveMoveTest, "System.VerseCodeModel.ShapeEdits.CreateRemoveMove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseShapeEditsCreateRemoveMoveTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::ShapeEditsTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	FVerseShape Shape;
	if (!Scope.ReportCompiled(*this) || !MakeShape(*this, Shape))
	{
		return false;
	}
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	const FString Before = BodyOf(CodeModel, ClassA());

	TMap<FName, FString> Values;
	Values.Add(TEXT("EventType"), TEXT("shp_talk"));
	Values.Add(TEXT("Factory"), TEXT("Make_shp_b"));
	Values.Add(TEXT("Guards"), TEXT("E.Npc = \"elder\""));
	{
		FEditedCounter Counter(CodeModel);
		const FVerseShapeEditResult Result = FVerseShapeEdits::Create(Transactions, ClassA(), Shape, 1, Values);
		const FVerseShapeRead After = ReadA(CodeModel, Shape);
		TestEqual(TEXT("Create puts the row at the index"), Result.RowIndex, 1);
		TestEqual(TEXT("Create's row reads with what was given"), After.Rows.IsValidIndex(1) ? After.Rows[1].Text : FString(), FString(TEXT("if (E := shp_talk[Event], E.Npc = \"elder\"):\n    return Make_shp_b()")));
		TestEqual(TEXT("Create's row key"), Result.RowKey, FString(TEXT("shp_talk|Make_shp_b")));
		TestEqual(TEXT("The opaque statement is kept and moves down one"), After.Rows.IsValidIndex(2) && After.Rows[2].IsOpaque() ? After.Rows[2].Text : FString(), FString(TEXT("set Seen += 1")));
		TestEqual(TEXT("Index remap"), Result.IndexRemap, TArray<int32>({0, 2, 3, 4}));
		TestOneActionAndUndo(*this, TEXT("Create"), Result, Counter, CodeModel, ClassA(), Before);
	}
	{
		Values.Remove(TEXT("Guards"));
		FEditedCounter Counter(CodeModel);
		const FVerseShapeEditResult Result = FVerseShapeEdits::Create(Transactions, ClassA(), Shape, INDEX_NONE, Values);
		TestEqual(TEXT("With no index, before-last puts the row before the deferral"), Result.RowIndex, 3);
		TestOneActionAndUndo(*this, TEXT("Create before last"), Result, Counter, CodeModel, ClassA(), Before);
	}
	{
		FEditedCounter Counter(CodeModel);
		const FVerseShapeEditResult Result = FVerseShapeEdits::Remove(Transactions, ClassA(), Shape, 2);
		const FVerseShapeRead After = ReadA(CodeModel, Shape);
		TestTrue(TEXT("Remove leaves the opaque row and the deferral"), After.Rows.Num() == 3 && After.Rows[1].IsOpaque() && After.Rows[2].IsOpaque());
		TestEqual(TEXT("Remove remap"), Result.IndexRemap, TArray<int32>({0, 1, INDEX_NONE, 2}));
		TestOneActionAndUndo(*this, TEXT("Remove"), Result, Counter, CodeModel, ClassA(), Before);
	}
	{
		FEditedCounter Counter(CodeModel);
		const FVerseShapeEditResult Result = FVerseShapeEdits::Move(Transactions, ClassA(), Shape, 2, 0);
		const FVerseShapeRead After = ReadA(CodeModel, Shape);
		TestEqual(TEXT("Move takes the row to the index"), After.Rows.IsValidIndex(0) ? After.Rows[0].Key : FString(), FString(TEXT("shp_talk|Make_shp_a")));
		TestTrue(TEXT("Move keeps the opaque row, one further down"), After.Rows.IsValidIndex(2) && After.Rows[2].IsOpaque() && After.Rows[2].Text == TEXT("set Seen += 1"));
		TestEqual(TEXT("Move remap"), Result.IndexRemap, TArray<int32>({1, 2, 0, 3}));
		TestOneActionAndUndo(*this, TEXT("Move"), Result, Counter, CodeModel, ClassA(), Before);
	}

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseShapeEditsRefusalTest, "System.VerseCodeModel.ShapeEdits.Refusal", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseShapeEditsRefusalTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::ShapeEditsTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	FVerseShape Shape;
	if (!Scope.ReportCompiled(*this) || !MakeShape(*this, Shape))
	{
		return false;
	}
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	const FString Before = BodyOf(CodeModel, ClassA());

	auto ExpectRefused = [&](const TCHAR* What, const FVerseShapeEditResult& Result, const FEditedCounter& Counter, const TCHAR* ReasonPart)
	{
		TestFalse(FString::Printf(TEXT("%s is refused"), What), Result.bOk);
		TestTrue(FString::Printf(TEXT("%s says why (%s)"), What, *Result.Refusal.ToString()), Result.Refusal.ToString().Contains(ReasonPart));
		TestEqual(FString::Printf(TEXT("%s: the body is put back"), What), BodyOf(CodeModel, ClassA()), Before);
		TestEqual(FString::Printf(TEXT("%s announces nothing"), What), Counter.Total(), 0);
		TestFalse(FString::Printf(TEXT("%s records nothing"), What), GEditor->Trans->CanUndo());
		TestTrue(FString::Printf(TEXT("%s: the remap is empty"), What), Result.IndexRemap.IsEmpty());
	};

	{
		FEditedCounter Counter(CodeModel);
		ExpectRefused(TEXT("A guard that does not parse"), FVerseShapeEdits::SetHole(Transactions, ClassA(), Shape, 0, TEXT("Guards"), TEXT("E.Count >")), Counter, TEXT(""));
	}
	{
		// Parses and is written, but names no factory of shp_base: the row no longer matches, so the write is put back.
		FEditedCounter Counter(CodeModel);
		ExpectRefused(TEXT("A factory the constraint refuses"), FVerseShapeEdits::SetHole(Transactions, ClassA(), Shape, 0, TEXT("Factory"), TEXT("Make_nothing")), Counter, TEXT("no longer reads"));
	}
	{
		FEditedCounter Counter(CodeModel);
		ExpectRefused(TEXT("Removing an opaque row"), FVerseShapeEdits::Remove(Transactions, ClassA(), Shape, 1), Counter, TEXT("not a test_handler"));
	}
	{
		FEditedCounter Counter(CodeModel);
		ExpectRefused(TEXT("Moving out of range"), FVerseShapeEdits::Move(Transactions, ClassA(), Shape, 0, 9), Counter, TEXT("not 9"));
	}
	{
		FEditedCounter Counter(CodeModel);
		TMap<FName, FString> Values;
		Values.Add(TEXT("EventType"), TEXT("shp_kill"));
		ExpectRefused(TEXT("Create with a hole left empty"), FVerseShapeEdits::Create(Transactions, ClassA(), Shape, 0, Values), Counter, TEXT("$Factory"));
	}
	{
		// A refusal inside an enclosing scope fails the whole action: the earlier edit is put back too.
		FEditedCounter Counter(CodeModel);
		{
			FVerseEditScope Outer(Transactions, ClassA(), FText::FromString(TEXT("Two edits")));
			TestTrue(TEXT("The first edit stands on its own"), FVerseShapeEdits::SetHole(Outer, ClassA(), Shape, 0, TEXT("Factory"), TEXT("Make_shp_a")).bOk);
			TestFalse(TEXT("The second is refused"), FVerseShapeEdits::Move(Outer, ClassA(), Shape, 1, 0).bOk);
		}
		ExpectRefused(TEXT("A composed action"), FVerseShapeEditResult(), Counter, TEXT(""));
	}

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseShapeEditsKeyIdentityTest, "System.VerseCodeModel.ShapeEdits.KeyIdentity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseShapeEditsKeyIdentityTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::ShapeEditsTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	FVerseShape Shape;
	if (!Scope.ReportCompiled(*this) || !MakeShape(*this, Shape))
	{
		return false;
	}
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);

	const FString Key = TEXT("shp_talk|Make_shp_a");
	const FVerseShapeRead Before = ReadA(CodeModel, Shape);
	const FVerseShapeRow* Talk = Before.FindRow(Key);
	const int32 IndexBefore = Talk != nullptr ? Talk->Index : INDEX_NONE;
	TestEqual(TEXT("The talk handler is at 2"), IndexBefore, 2);

	TMap<FName, FString> Values;
	Values.Add(TEXT("EventType"), TEXT("shp_kill"));
	Values.Add(TEXT("Factory"), TEXT("Make_shp_b"));
	const FVerseShapeEditResult Result = FVerseShapeEdits::Create(Transactions, ClassA(), Shape, 0, Values);
	const FVerseShapeRead After = ReadA(CodeModel, Shape);
	const FVerseShapeRow* TalkAfter = After.FindRow(Key);
	TestEqual(TEXT("The key finds the row after an insert above it"), TalkAfter != nullptr ? TalkAfter->Index : INDEX_NONE, 3);
	TestEqual(TEXT("and the remap agrees"), Result.IndexRemap.IsValidIndex(IndexBefore) ? Result.IndexRemap[IndexBefore] : INDEX_NONE, 3);
	TestEqual(TEXT("A second row of an equal key is told apart"), After.Rows.IsValidIndex(1) ? After.Rows[1].Key : FString(), FString(TEXT("shp_kill|Make_shp_b#2")));
	TestEqual(TEXT("The created row has the first of the equal keys"), Result.RowKey, FString(TEXT("shp_kill|Make_shp_b")));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseShapeEditsKeylessAndRepeatsTest, "System.VerseCodeModel.ShapeEdits.KeylessAndRepeatedHoles", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseShapeEditsKeylessAndRepeatsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::ShapeEditsTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	FVerseShape Keyless;
	FText Error;
	if (!Scope.ReportCompiled(*this) || !TestTrue(TEXT("A keyless shape"), FVerseShapes::FromPattern(TEXT("any_if"), TEXT("OnEvent"), TEXT("if ($E := $T[Event], $$$G):\n    $$$Body"), Keyless, Error)))
	{
		return false;
	}
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	const FVerseShapeEditResult Moved = FVerseShapeEdits::Move(Transactions, ClassA(), Keyless, 2, 0);
	TestTrue(FString::Printf(TEXT("A keyless shape's row moves (%s)"), *Moved.Refusal.ToString()), Moved.bOk);
	TestEqual(TEXT("to the top"), ReadA(CodeModel, Keyless).Rows[0].Text, FString(TEXT("if (T := shp_talk[Event]):\n    return Make_shp_a()")));

	// `$E` twice, as the binding's name and in the guard: both uses bind one text, and a Set writes both.
	FVerseShape Twice;
	TestTrue(TEXT("compiles"), FVerseShapes::FromPattern(TEXT("twice"), TEXT("OnEvent"), TEXT("if ($E := $T[Event], $E.Count > $N):\n    return Make_shp_b()"), Twice, Error));
	const FVerseShapeRead Before = ReadA(CodeModel, Twice);
	TestTrue(TEXT("The kill handler (now second) binds E at both uses"), Before.Rows.IsValidIndex(1) && !Before.Rows[1].IsOpaque() && Before.Rows[1].FindBinding(TEXT("E"))->NodePaths.Num() == 2);
	const FVerseShapeEditResult Renamed = FVerseShapeEdits::SetHole(Transactions, ClassA(), Twice, 1, TEXT("E"), TEXT("Kill"));
	TestTrue(FString::Printf(TEXT("Setting a hole used twice stands (%s)"), *Renamed.Refusal.ToString()), Renamed.bOk);
	TestEqual(TEXT("and writes both uses"), ReadA(CodeModel, Twice).Rows[1].Text, FString(TEXT("if (Kill := shp_kill[Event], Kill.Count > 3):\n    return Make_shp_b()")));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseShapeEditsHooksTest, "System.VerseCodeModel.ShapeEdits.Hooks", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseShapeEditsHooksTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::ShapeEditsTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	FVerseShape Shape;
	if (!Scope.ReportCompiled(*this) || !MakeShape(*this, Shape))
	{
		return false;
	}
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	const TSharedPtr<FVerseCodeModelClass> ClassBNode = CodeModel.FindClass(ClassB()).Pin();
	TestFalse(TEXT("shp_b only inherits OnEvent"), ClassBNode.IsValid() && FVerseShapes::Read(*ClassBNode, Shape).bHasContainer);

	TMap<FName, FString> Values;
	Values.Add(TEXT("EventType"), TEXT("shp_kill"));
	Values.Add(TEXT("Factory"), TEXT("Make_shp_a"));
	const FVerseShapeEditResult Created = FVerseShapeEdits::Create(Transactions, ClassB(), Shape, INDEX_NONE, Values);
	TestTrue(FString::Printf(TEXT("OverrideOnCreate gives shp_b an OnEvent to hold the row (%s)"), *Created.Refusal.ToString()), Created.bOk);
	const FVerseShapeRead Read = ClassBNode.IsValid() ? FVerseShapes::Read(*ClassBNode, Shape) : FVerseShapeRead();
	TestTrue(TEXT("The override holds the row before its deferral"), Read.Rows.Num() == 2 && !Read.Rows[0].IsOpaque() && Read.Rows[1].IsOpaque());

	const FVerseShapeEditResult Removed = FVerseShapeEdits::Remove(Transactions, ClassB(), Shape, 0);
	TestTrue(TEXT("Remove stands"), Removed.bOk);
	TestFalse(TEXT("ClearBareOverride clears the override left with its deferral alone"), ClassBNode.IsValid() && FVerseShapes::Read(*ClassBNode, Shape).bHasContainer);

	FVerseShapeEditHook Refuser;
	Refuser.AfterWrite = [](FVerseEditScope& Edit, const FVerseShapeEditContext& Context) { Edit.Fail(FText::FromString(TEXT("The test hook refuses."))); };
	FVerseShapeEditHooks::Register(TEXT("Test.Refuse"), Refuser);
	Shape.Hooks.Add(TEXT("Test.Refuse"));
	const FString Before = BodyOf(CodeModel, ClassA());
	const FVerseShapeEditResult Refused = FVerseShapeEdits::SetHole(Transactions, ClassA(), Shape, 0, TEXT("Factory"), TEXT("Make_shp_a"));
	TestEqual(TEXT("A hook's refusal refuses the edit"), Refused.Refusal.ToString(), FString(TEXT("The test hook refuses.")));
	TestEqual(TEXT("and puts the write back"), BodyOf(CodeModel, ClassA()), Before);
	FVerseShapeEditHooks::Unregister(TEXT("Test.Refuse"));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseShapeEditsMemberRowsTest, "System.VerseCodeModel.ShapeEdits.MemberRows", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseShapeEditsMemberRowsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::ShapeEditsTests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(Snippet);
	FVerseShape Shape;
	if (!Scope.ReportCompiled(*this) || !MakeFactoryShape(*this, Shape))
	{
		return false;
	}
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTransactions(Scope);
	const TSharedPtr<const FVerseCodeModelClass> Class = CodeModel.FindClass(ClassBase()).Pin();
	if (!TestTrue(TEXT("shp_base is held"), Class.IsValid()))
	{
		return false;
	}
	const FString Before = DeclarationsOf(CodeModel, ClassBase());

	/** The edit stood, was announced once, is one undo entry, and undo gives the declarations back. */
	auto TestMemberActionAndUndo = [&](const TCHAR* What, const FVerseShapeEditResult& Result, const FEditedCounter& Counter, int32 RespelledClassNum = 0)
	{
		TestTrue(FString::Printf(TEXT("%s stands (%s)"), What, *Result.Refusal.ToString()), Result.bOk);
		TestEqual(FString::Printf(TEXT("%s is announced once for the class"), What), Counter.Get(ClassBase()), 1);
		TestEqual(FString::Printf(TEXT("%s announces nothing but the classes whose bodies it respelled"), What), Counter.Total(), 1 + RespelledClassNum);
		TestTrue(FString::Printf(TEXT("%s is one undo entry"), What), GEditor->UndoTransaction());
		TestFalse(FString::Printf(TEXT("%s: nothing else to undo"), What), GEditor->Trans->CanUndo());
		TestEqual(FString::Printf(TEXT("%s: undo puts the declarations back"), What), DeclarationsOf(CodeModel, ClassBase()), Before);
	};

	// Rows: Seen (opaque), Make_shp_a, Make_shp_b, OnEvent (opaque).
	{
		FEditedCounter Counter(CodeModel);
		TMap<FName, FString> Values;
		Values.Add(TEXT("Name"), TEXT("Make_other"));
		Values.Add(TEXT("Type"), TEXT("shp_b"));
		const FVerseShapeEditResult Result = FVerseShapeEdits::Create(Transactions, ClassBase(), Shape, INDEX_NONE, Values);
		const FVerseShapeRead After = FVerseShapes::Read(*Class, Shape);
		TestEqual(TEXT("Create declares the function after the members"), Result.RowIndex, 4);
		TestEqual(TEXT("Create's row key"), Result.RowKey, FString(TEXT("Make_other")));
		TestEqual(TEXT("Create's row reads as the declaration"), FVerseShapes::NormalizeText(After.Rows.IsValidIndex(4) ? After.Rows[4].Text : FString()), FString(TEXT("Make_other<public>()<transacts>:shp_b=shp_b{}")));
		TestEqual(TEXT("Index remap"), Result.IndexRemap, TArray<int32>({0, 1, 2, 3}));
		TestMemberActionAndUndo(TEXT("Create"), Result, Counter);
	}
	{
		FEditedCounter Counter(CodeModel);
		const FVerseShapeEditResult Result = FVerseShapeEdits::SetHole(Transactions, ClassBase(), Shape, 1, TEXT("Name"), TEXT("Make_first"));
		const FVerseShapeRead After = FVerseShapes::Read(*Class, Shape);
		TestEqual(TEXT("Set $Name renames the function"), After.Rows.IsValidIndex(1) ? After.Rows[1].Key : FString(), FString(TEXT("Make_first")));
		// The declaration text keeps the source spelling until a save respells it; the row's name is the model's.
		TestEqual(TEXT("and the row's name is the new one"), After.Rows.IsValidIndex(1) && After.Rows[1].FindBinding(TEXT("Name")) != nullptr ? After.Rows[1].FindBinding(TEXT("Name"))->Text : FString(), FString(TEXT("Make_first")));
		// The rename respells the call in shp_a's OnEvent, so that class is edited too.
		TestEqual(TEXT("Set $Name is announced once for the class that calls the renamed function"), Counter.Get(ClassA()), 1);
		TestMemberActionAndUndo(TEXT("Set $Name"), Result, Counter, 1);
	}
	{
		// One hole in two places: the return type on the declaration, the archetype in the body.
		FEditedCounter Counter(CodeModel);
		const FVerseShapeEditResult Result = FVerseShapeEdits::SetHole(Transactions, ClassBase(), Shape, 1, TEXT("Type"), TEXT("shp_b"));
		const FVerseShapeRead After = FVerseShapes::Read(*Class, Shape);
		TestEqual(TEXT("Set $Type writes the declaration and the body"), FVerseShapes::NormalizeText(After.Rows.IsValidIndex(1) ? After.Rows[1].Text : FString()), FString(TEXT("Make_shp_a<public>()<transacts>:shp_b=shp_b{}")));
		TestMemberActionAndUndo(TEXT("Set $Type"), Result, Counter);
	}
	{
		FEditedCounter Counter(CodeModel);
		const FVerseShapeEditResult Result = FVerseShapeEdits::Remove(Transactions, ClassBase(), Shape, 2);
		const FVerseShapeRead After = FVerseShapes::Read(*Class, Shape);
		TestTrue(TEXT("Remove takes the function out"), After.Rows.Num() == 3 && After.FindRow(TEXT("Make_shp_b")) == nullptr);
		TestEqual(TEXT("Remove remap"), Result.IndexRemap, TArray<int32>({0, 1, INDEX_NONE, 2}));
		TestMemberActionAndUndo(TEXT("Remove"), Result, Counter);
	}
	{
		FEditedCounter Counter(CodeModel);
		const FVerseShapeEditResult Moved = FVerseShapeEdits::Move(Transactions, ClassBase(), Shape, 1, 2);
		TestTrue(TEXT("Members are not moved"), !Moved.bOk && Moved.Refusal.ToString().Contains(TEXT("not moved")));
		TMap<FName, FString> Values;
		Values.Add(TEXT("Name"), TEXT("Make_other"));
		Values.Add(TEXT("Type"), TEXT("shp_b"));
		const FVerseShapeEditResult Placed = FVerseShapeEdits::Create(Transactions, ClassBase(), Shape, 0, Values);
		TestTrue(TEXT("A member is not created at an index"), !Placed.bOk && Placed.Refusal.ToString().Contains(TEXT("after the class's members")));
		Values.Add(TEXT("Type"), TEXT("shp_event"));
		const FVerseShapeEditResult Constrained = FVerseShapeEdits::Create(Transactions, ClassBase(), Shape, INDEX_NONE, Values);
		TestTrue(TEXT("A type the constraint refuses is put back"), !Constrained.bOk && Constrained.Refusal.ToString().Contains(TEXT("no longer reads")));
		TestEqual(TEXT("Refusals change nothing"), DeclarationsOf(CodeModel, ClassBase()), Before);
		TestEqual(TEXT("and announce nothing"), Counter.Total(), 0);
		TestFalse(TEXT("and record nothing"), GEditor->Trans->CanUndo());
	}

	ResetUndoBuffer();
	return true;
}

#endif // WITH_AUTOMATION_TESTS
