// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Editor.h"
#include "Internationalization/Text.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSerialization.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"
#include "VerseEditScope.h"

// Series of edits, one undo step each, undone and redone as a whole and from the middle: what the model reads as
// after each edit is what undo has to bring back, step by step, and redo to bring forward again. The other transaction
// tests undo one or two edits of one kind; these undo a dozen of several kinds that build on each other.

namespace UE::VerseCodeModel::Transactions::SequenceTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/**
 * A series of user actions on a scope's model, with the model's state kept after each one. The scope's classes share
 * one file, so one text is what a save would write at each point.
 */
class FUndoSequence
{
public:
	FUndoSequence(FAutomationTestBase& InTest, const FVerseCodeModelTestScope& InScope)
		: Test(InTest)
		, Scope(InScope)
		, Transactions(FVerseCodeModelTransactionContext::Create(InScope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get()))
		, RootVersePath(GetVersePathParent(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("any_class"))))
	{
		// So that the series only ever undoes its own transactions.
		GEditor->ResetTransaction(FText::FromString(TEXT("Verse code model undo sequence test")));
		States.Add(CaptureState());
		Actions.Add(TEXT("the start"));
	}

	~FUndoSequence()
	{
		GEditor->ResetTransaction(FText::FromString(TEXT("Verse code model undo sequence test")));
	}

	UE_NONCOPYABLE(FUndoSequence)

	FVerseCodeModel& Model() const { return Scope.GetMutableCodeModel(); }

	static UE::Core::FVersePath Path(const TCHAR* RelativePath) { return FVerseCodeModelTestScope::MakeTestVersePath(RelativePath); }

	TSharedPtr<FVerseCodeModelClass> Class(const TCHAR* ClassName) const { return Model().FindClass(Path(ClassName)).Pin(); }

	/** How many actions the model is past the start: the position UndoTo and RedoTo move. */
	int32 GetPosition() const { return Position; }

	/**
	 * One user action: an editor transaction opened on the class, the edit, and the state it leaves. An action made after
	 * an undo drops what could have been redone.
	 */
	void Step(const TCHAR* What, const TCHAR* ClassName, TFunctionRef<bool()> Edit)
	{
		if (bFailed)
		{
			return;
		}

		bool bEdited = false;
		{
			FVerseEditScope Transaction(Transactions, Path(ClassName), FText::FromString(What));
			bEdited = Edit();
		}

		if (!bEdited)
		{
			Test.AddError(FString::Printf(TEXT("[action %d: %s] The edit was refused, or did not do what the action says."), Position + 1, What));
			bFailed = true;
			return;
		}

		States.SetNum(Position + 1);
		Actions.SetNum(Position + 1);
		States.Add(CaptureState());
		Actions.Add(What);
		++Position;
	}

	void UndoTo(int32 TargetPosition)
	{
		while (!bFailed && Position > TargetPosition)
		{
			const FString Undone = Actions[Position];
			if (!GEditor->UndoTransaction())
			{
				Test.AddError(FString::Printf(TEXT("'%s' is not undone."), *Undone));
				bFailed = true;
				return;
			}

			--Position;
			CheckState(FString::Printf(TEXT("After undoing '%s', the model reads as after '%s'"), *Undone, *Actions[Position]));
		}
	}

	void RedoTo(int32 TargetPosition)
	{
		while (!bFailed && Position < TargetPosition && Position + 1 < States.Num())
		{
			if (!GEditor->RedoTransaction())
			{
				Test.AddError(FString::Printf(TEXT("'%s' is not redone."), *Actions[Position + 1]));
				bFailed = true;
				return;
			}

			++Position;
			CheckState(FString::Printf(TEXT("After redoing '%s', the model reads as it did after it"), *Actions[Position]));
		}
	}

	/** Builds the model on what a save writes now: it compiles, and no class is left modified. */
	void SaveAndBuild()
	{
		if (bFailed)
		{
			return;
		}

		const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
		const TArray<UE::Core::FVersePath> ClassPaths = GatherClassPaths();
		// A class added to a file of its own is built from that file; the others share the snippet's.
		TArray<UE::Core::FVersePath> OwnFileClassPaths;
		const UE::Core::FVersePath* SnippetClassPath = nullptr;
		for (const UE::Core::FVersePath& ClassPath : ClassPaths)
		{
			const FString FilePath = CodeModel.FindClass(ClassPath).IsValid() ? CodeModel.Source().GetClassSourceFilePath(ClassPath) : FString();
			if (FilePath.EndsWith(TEXT("/vcm_test_snippet.verse")))
			{
				SnippetClassPath = SnippetClassPath != nullptr ? SnippetClassPath : &ClassPath;
			}
			else if (!FilePath.IsEmpty())
			{
				OwnFileClassPaths.Add(ClassPath);
			}
		}

		FString SourceText;
		if (SnippetClassPath == nullptr || !CodeModel.Source().RegenerateClassSourceText(*SnippetClassPath, SourceText))
		{
			Test.AddError(TEXT("The file is not regenerated."));
			return;
		}

		if (!Test.TestTrue(*FString::Printf(TEXT("What a save writes after '%s' compiles:\n%s"), *Actions[Position], *SourceText), Scope.RecompileWithClassFiles(SourceText, OwnFileClassPaths)))
		{
			return;
		}

		Test.TestEqual(TEXT("The build declares the classes the model listed"), JoinVersePaths(GatherClassPaths()), JoinVersePaths(ClassPaths));
		for (const UE::Core::FVersePath& ClassPath : ClassPaths)
		{
			const TSharedPtr<FVerseCodeModelClass> Built = CodeModel.FindClass(ClassPath).Pin();
			Test.TestTrue(*FString::Printf(TEXT("'%s' is there after the build, with nothing left to write"), *ClassPath.ToString()), Built.IsValid() && !Built->IsModified());
		}
	}

private:
	/** What the model reads as at one point of the series. */
	struct FState
	{
		FString Description;

		TMap<UE::Core::FVersePath, FVerseCodeModelSavedClass> SavedClasses;
	};

	static FString JoinVersePaths(const TArray<UE::Core::FVersePath>& VersePaths)
	{
		TArray<FString> Texts;
		for (const UE::Core::FVersePath& VersePath : VersePaths)
		{
			Texts.Add(VersePath.ToString());
		}

		return FString::Join(Texts, TEXT(", "));
	}

	TArray<UE::Core::FVersePath> GatherClassPaths() const
	{
		TArray<UE::Core::FVersePath> ClassPaths;
		Scope.GetCodeModel().Query().GatherClassVersePaths(RootVersePath, ClassPaths);
		ClassPaths.Sort(FVersePathLess());
		return ClassPaths;
	}

	/** The classes the model lists, whether each has something to write, and the file a save would write. */
	FString DescribeState() const
	{
		const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
		TArray<FString> Lines;
		FString SourceText;
		bool bRegenerated = false;
		for (const UE::Core::FVersePath& ClassPath : GatherClassPaths())
		{
			const TSharedPtr<FVerseCodeModelClass> Opened = CodeModel.FindClass(ClassPath).Pin();
			Lines.Add(FString::Printf(TEXT("%s %s"), *ClassPath.ToString(), !Opened.IsValid() ? TEXT("not found") : Opened->IsModified() ? TEXT("modified") : TEXT("as built")));
			bRegenerated = bRegenerated || (Opened.IsValid() && CodeModel.Source().RegenerateClassSourceText(ClassPath, SourceText));
		}

		Lines.Add(bRegenerated ? SourceText : FString(TEXT("<the file is not regenerated>")));
		return FString::Join(Lines, TEXT("\n"));
	}

	FState CaptureState() const
	{
		FState State;
		State.Description = DescribeState();
		for (const UE::Core::FVersePath& ClassPath : GatherClassPaths())
		{
			if (const TSharedPtr<FVerseCodeModelClass> Opened = Scope.GetCodeModel().FindClass(ClassPath).Pin())
			{
				State.SavedClasses.Add(ClassPath, UE::VerseCodeModel::Serialization::Save(*Opened));
			}
		}

		return State;
	}

	void CheckState(const FString& What)
	{
		const FState Now = CaptureState();
		const FState& Expected = States[Position];
		if (!Test.TestEqual(*What, Now.Description, Expected.Description))
		{
			bFailed = true;
			return;
		}

		// What an undo record is matched against: a class that reads as it did and is not saved as it was has lost
		// every record that expects it as it was.
		for (const TPair<UE::Core::FVersePath, FVerseCodeModelSavedClass>& SavedClass : Now.SavedClasses)
		{
			const FVerseCodeModelSavedClass* ExpectedClass = Expected.SavedClasses.Find(SavedClass.Key);
			if (ExpectedClass == nullptr || !(*ExpectedClass == SavedClass.Value))
			{
				Test.AddError(FString::Printf(TEXT("%s: '%s' reads as it did then and is not saved as it was."), *What, *SavedClass.Key.ToString()));
				bFailed = true;
			}
		}
	}

	FAutomationTestBase& Test;

	const FVerseCodeModelTestScope& Scope;

	TSharedRef<FVerseCodeModelTransactionContext> Transactions;

	UE::Core::FVersePath RootVersePath;

	/** The state at the start, then after each action still done or redoable. */
	TArray<FState> States;

	TArray<FString> Actions;

	int32 Position = 0;

	bool bFailed = false;
};

static TSharedRef<FVerseCodeModelValue> MakeInt(int64 Value)
{
	return FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(Value);
}

/**
 * Renames us_lost_base to us_lost_root, adds us_lost_new under it, makes LaterActions, undoes as many actions as that
 * answers, then undoes the add. The undo buffer holds a record only while the class reads as the record expects, so
 * this is whether the later actions and their undo left the added class exactly as the add made it.
 *
 * @return Whether the added class is gone
 */
static bool IsAddUndoneAfter(FAutomationTestBase& Test, TFunctionRef<int32(FVerseCodeModel&, const TSharedRef<FVerseCodeModelTransactionContext>&)> LaterActions)
{
	const FVerseCodeModelTestScope Scope(TEXT(R"(
		us_lost_base<public> := class {}

		us_lost_host<public> := class {}
	)"));
	if (!Scope.ReportCompiled(Test))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath BasePath = FUndoSequence::Path(TEXT("us_lost_base"));
	const UE::Core::FVersePath RootPath = FUndoSequence::Path(TEXT("us_lost_root"));
	const UE::Core::FVersePath HostPath = FUndoSequence::Path(TEXT("us_lost_host"));
	const UE::Core::FVersePath AddedPath = FUndoSequence::Path(TEXT("us_lost_new"));

	// Opened first: the source is built for open classes only.
	if (!Test.TestTrue(TEXT("The classes resolve"), CodeModel.FindClass(BasePath).IsValid() && CodeModel.FindClass(HostPath).IsValid()))
	{
		return false;
	}

	GEditor->ResetTransaction(FText::FromString(TEXT("Verse code model undo sequence test")));
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = FVerseCodeModelTransactionContext::Create(CodeModel, *UVerseCodeModelTransactionSubsystem::Get());
	{
		FVerseEditScope Transaction(Transactions, BasePath, FText::FromString(TEXT("Rename class")));
		Test.TestTrue(TEXT("A class is renamed"), CodeModel.RenameClass(BasePath, TEXT("us_lost_root")) == RootPath);
	}
	{
		FVerseEditScope Transaction(Transactions, HostPath, FText::FromString(TEXT("Add class")));
		const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.AddClass(AddedPath).Pin();
		Test.TestTrue(TEXT("A class is added under the renamed class"), Added.IsValid() && Added->AddSupertype(RootPath).bOk);
	}

	const int32 LaterActionNum = LaterActions(CodeModel, Transactions);
	for (int32 Index = 0; Index < LaterActionNum; ++Index)
	{
		Test.TestTrue(TEXT("A later action is undone"), GEditor->UndoTransaction());
	}
	Test.TestTrue(TEXT("The added class is still there once the later actions are undone"), CodeModel.Query().HasVersePath(AddedPath));

	GEditor->UndoTransaction();
	const bool bUndone = !CodeModel.Query().HasVersePath(AddedPath);
	GEditor->ResetTransaction(FText::FromString(TEXT("Verse code model undo sequence test")));
	return bUndone;
}

} // namespace UE::VerseCodeModel::Transactions::SequenceTests

// -----------------------------------------------------------------------------------------------------
// Edits of members that build on each other, each one undo step: a value, two renames with an override
// between them, storage and level, a retype, a removal and a field added under the removed name.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelUndoSequenceMembersTest, "System.VerseCodeModel.Transaction.Sequence.Members", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelUndoSequenceMembersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::SequenceTests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		us_member_base<public> := class:
		    Count<public>:int = 1
		    Label<public>:string = "base"

		us_member_child<public> := class(us_member_base):
		    Extra<public>:int = 2

		us_member_user<public> := class:
		    Held<public>:us_member_base = us_member_base{Count := 3}
		    Read<public>():int =
		        Held.Count
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FUndoSequence Sequence(*this, Scope);
	const TSharedPtr<FVerseCodeModelClass> Base = Sequence.Class(TEXT("us_member_base"));
	const TSharedPtr<FVerseCodeModelClass> Child = Sequence.Class(TEXT("us_member_child"));
	const TSharedPtr<FVerseCodeModelClass> User = Sequence.Class(TEXT("us_member_user"));
	if (!TestTrue(TEXT("The classes resolve"), Base.IsValid() && Child.IsValid() && User.IsValid()))
	{
		return false;
	}

	// Trap: the field is looked up on every use, under the name it has then, as an undo or a redo makes the class's
	// fields anew.
	const auto FindBaseIntValue = [&Base](const TCHAR* FieldName)
	{
		return ResolveMutableValueAs<FVerseCodeModelIntValue>(Base->GetMutableField(FieldName));
	};
	if (!TestTrue(TEXT("The field resolves"), FindBaseIntValue(TEXT("Count")).IsValid()))
	{
		return false;
	}

	Sequence.Step(TEXT("Set Count"), TEXT("us_member_base"), [&] { return FindBaseIntValue(TEXT("Count"))->SetValue(5).bOk; });
	Sequence.Step(TEXT("Rename Count to Total"), TEXT("us_member_base"), [&] { return Base->RenameField(TEXT("Count"), TEXT("Total")).bOk; });
	Sequence.Step(TEXT("Override Total"), TEXT("us_member_child"), [&] { return Child->RequestFieldOverride(TEXT("Total"), MakeInt(7)).IsValid(); });
	Sequence.Step(TEXT("Rename Total to Amount"), TEXT("us_member_base"), [&] { return Base->RenameField(TEXT("Total"), TEXT("Amount")).bOk; });
	const int32 AfterSecondRename = Sequence.GetPosition();

	Sequence.Step(TEXT("Narrow Amount"), TEXT("us_member_base"), [&]
	{
		const TSharedPtr<FVerseCodeModelField> Amount = Base->GetMutableField(TEXT("Amount")).Pin();
		return Amount.IsValid() && Amount->SetAccess(EVerseCodeModelAccess::Internal);
	});
	Sequence.Step(TEXT("Retype and rename Label"), TEXT("us_member_base"), [&]
	{
		const TSharedPtr<FVerseCodeModelField> Label = Base->GetMutableField(TEXT("Label")).Pin();
		return Label.IsValid() && Label->ChangeType(MakeInt(4)) && Base->RenameField(TEXT("Label"), TEXT("Level")).bOk;
	});
	Sequence.Step(TEXT("Remove Level"), TEXT("us_member_base"), [&] { return Base->RemoveField(TEXT("Level")).bOk; });
	Sequence.Step(TEXT("Add Level again"), TEXT("us_member_base"), [&]
	{
		return Base->AddField(TEXT("Level"), FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString(TEXT("again")))).IsValid();
	});
	Sequence.Step(TEXT("Rename Held"), TEXT("us_member_user"), [&] { return User->RenameField(TEXT("Held"), TEXT("Kept")).bOk; });
	const int32 End = Sequence.GetPosition();

	Sequence.UndoTo(0);
	const TSharedPtr<FVerseCodeModelIntValue> UndoneCount = FindBaseIntValue(TEXT("Count"));
	TestTrue(TEXT("The field is back under its first name and value"), UndoneCount.IsValid() && UndoneCount->GetValue() == 1);
	Sequence.RedoTo(End);

	// Back to the middle, and on from there another way: what was undone can no longer be redone.
	Sequence.UndoTo(AfterSecondRename);
	Sequence.Step(TEXT("Rename Amount to Sum"), TEXT("us_member_base"), [&] { return Base->RenameField(TEXT("Amount"), TEXT("Sum")).bOk; });
	Sequence.Step(TEXT("Drop the override"), TEXT("us_member_child"), [&] { return Child->ClearFieldOverride(TEXT("Sum")).IsValid(); });
	Sequence.Step(TEXT("Make Sum a var"), TEXT("us_member_base"), [&]
	{
		const TSharedPtr<FVerseCodeModelField> Sum = Base->GetMutableField(TEXT("Sum")).Pin();
		return Sum.IsValid() && Sum->SetStorage(EVerseCodeModelFieldStorage::Var);
	});
	const int32 NewEnd = Sequence.GetPosition();

	Sequence.UndoTo(0);
	Sequence.RedoTo(NewEnd);
	Sequence.UndoTo(NewEnd - 1);
	Sequence.SaveAndBuild();

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Edits of classes that build on each other, each one undo step: renames of a class others use, a class
// added under it, a class removed and restored, two classes swapping names.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelUndoSequenceClassesTest, "System.VerseCodeModel.Transaction.Sequence.Classes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelUndoSequenceClassesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::SequenceTests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		us_class_base<public> := class:
		    var Count<public>:int = 0
		    Bump<public>():void=
		        set Count = Count + 1

		us_class_child<public> := class(us_class_base):
		    Report<public>():int=
		        Bump()
		        Count

		us_class_other<public> := class:
		    Holder<public>:us_class_base = us_class_base{}
		    Read<public>():int=
		        Holder.Count

		us_class_gone<public> := class {}

		us_class_host<public> := class {}
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FUndoSequence Sequence(*this, Scope);
	FVerseCodeModel& CodeModel = Sequence.Model();
	const TSharedPtr<FVerseCodeModelClass> Base = Sequence.Class(TEXT("us_class_base"));
	const TSharedPtr<FVerseCodeModelClass> Child = Sequence.Class(TEXT("us_class_child"));
	const TSharedPtr<FVerseCodeModelClass> Other = Sequence.Class(TEXT("us_class_other"));
	if (!TestTrue(TEXT("The classes resolve"), Base.IsValid() && Child.IsValid() && Other.IsValid()))
	{
		return false;
	}

	const auto RenameClass = [&CodeModel](const TCHAR* Name, const TCHAR* NewName)
	{
		return CodeModel.RenameClass(FUndoSequence::Path(Name), NewName) == FUndoSequence::Path(NewName);
	};

	Sequence.Step(TEXT("Rename base to root"), TEXT("us_class_base"), [&] { return RenameClass(TEXT("us_class_base"), TEXT("us_class_root")); });
	Sequence.Step(TEXT("Rename Count to Total"), TEXT("us_class_root"), [&] { return Base->RenameField(TEXT("Count"), TEXT("Total")).bOk; });
	Sequence.Step(TEXT("Rename root to trunk"), TEXT("us_class_root"), [&] { return RenameClass(TEXT("us_class_root"), TEXT("us_class_trunk")); });
	Sequence.Step(TEXT("Add a class under trunk"), TEXT("us_class_host"), [&]
	{
		const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.AddClass(FUndoSequence::Path(TEXT("us_class_new"))).Pin();
		return Added.IsValid() && Added->AddSupertype(FUndoSequence::Path(TEXT("us_class_trunk"))).bOk && Added->AddField(TEXT("Extra"), MakeInt(1)).IsValid();
	});
	const int32 AfterAdd = Sequence.GetPosition();

	Sequence.Step(TEXT("Remove a class"), TEXT("us_class_gone"), [&] { return CodeModel.RemoveClass(FUndoSequence::Path(TEXT("us_class_gone"))).bOk; });
	Sequence.Step(TEXT("Rename the added class"), TEXT("us_class_new"), [&] { return RenameClass(TEXT("us_class_new"), TEXT("us_class_newer")); });
	Sequence.Step(TEXT("Rename Bump"), TEXT("us_class_trunk"), [&] { return Base->RenameFunction(TEXT("Bump"), TEXT("Increment")).bOk; });

	// Two classes swap names, through a third name, one undo step each.
	Sequence.Step(TEXT("Rename child to temp"), TEXT("us_class_child"), [&] { return RenameClass(TEXT("us_class_child"), TEXT("us_class_temp")); });
	Sequence.Step(TEXT("Rename other to child"), TEXT("us_class_other"), [&] { return RenameClass(TEXT("us_class_other"), TEXT("us_class_child")); });
	Sequence.Step(TEXT("Rename temp to other"), TEXT("us_class_temp"), [&] { return RenameClass(TEXT("us_class_temp"), TEXT("us_class_other")); });
	const int32 End = Sequence.GetPosition();

	Sequence.UndoTo(0);
	TestTrue(TEXT("Each class is the node it was, at its first path"),
		Sequence.Class(TEXT("us_class_base")) == Base && Sequence.Class(TEXT("us_class_child")) == Child && Sequence.Class(TEXT("us_class_other")) == Other);
	Sequence.RedoTo(End);

	// Back to the middle, and on from there another way.
	Sequence.UndoTo(AfterAdd);
	Sequence.Step(TEXT("Rename trunk back to base"), TEXT("us_class_trunk"), [&] { return RenameClass(TEXT("us_class_trunk"), TEXT("us_class_base")); });
	Sequence.Step(TEXT("Give the added class a field"), TEXT("us_class_new"), [&]
	{
		const TSharedPtr<FVerseCodeModelClass> Added = Sequence.Class(TEXT("us_class_new"));
		return Added.IsValid() && Added->AddField(TEXT("More"), MakeInt(2)).IsValid();
	});
	Sequence.Step(TEXT("Rename Total to Sum"), TEXT("us_class_base"), [&] { return Base->RenameField(TEXT("Total"), TEXT("Sum")).bOk; });
	const int32 NewEnd = Sequence.GetPosition();

	Sequence.UndoTo(0);
	Sequence.RedoTo(NewEnd);
	Sequence.UndoTo(NewEnd - 1);
	Sequence.SaveAndBuild();

	return true;
}

// -----------------------------------------------------------------------------------------------------
// Two classes swapping names within one user action, as a script that makes the three renames in one
// edit scope does. Undoing the action puts each class back under a name the other still has: whichever
// is put back first, the other waits aside until its turn.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelUndoSequenceSwapInOneActionTest, "System.VerseCodeModel.Transaction.Sequence.SwapInOneAction", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelUndoSequenceSwapInOneActionTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::SequenceTests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		us_swap_a<public> := class:
		    Count<public>:int = 1

		us_swap_b<public> := class:
		    Value<public>:int = 2
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath APath = FUndoSequence::Path(TEXT("us_swap_a"));
	const UE::Core::FVersePath BPath = FUndoSequence::Path(TEXT("us_swap_b"));
	const TSharedPtr<FVerseCodeModelClass> A = CodeModel.FindClass(APath).Pin();
	const TSharedPtr<FVerseCodeModelClass> B = CodeModel.FindClass(BPath).Pin();
	if (!TestTrue(TEXT("The classes resolve"), A.IsValid() && B.IsValid()))
	{
		return false;
	}

	GEditor->ResetTransaction(FText::FromString(TEXT("Verse code model undo sequence test")));
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = FVerseCodeModelTransactionContext::Create(CodeModel, *UVerseCodeModelTransactionSubsystem::Get());
	{
		FVerseEditScope Transaction(Transactions, APath, FText::FromString(TEXT("Swap two class names")));
		const bool bSwapped = CodeModel.RenameClass(APath, TEXT("us_swap_temp")).IsValid() && CodeModel.RenameClass(BPath, TEXT("us_swap_a")).IsValid()
			&& CodeModel.RenameClass(FUndoSequence::Path(TEXT("us_swap_temp")), TEXT("us_swap_b")).IsValid();
		TestTrue(TEXT("The two classes swap names"), bSwapped && CodeModel.FindClass(APath).Pin() == B && CodeModel.FindClass(BPath).Pin() == A);
	}

	TestTrue(TEXT("Undoes the swap"), GEditor->UndoTransaction());
	TestTrue(TEXT("Each class is back under its own name, the same node"), CodeModel.FindClass(APath).Pin() == A && CodeModel.FindClass(BPath).Pin() == B);
	TestFalse(TEXT("Nothing is modified"), A->IsModified() || B->IsModified());
	TestFalse(TEXT("The name a class waited under is gone"), CodeModel.Query().HasVersePath(FUndoSequence::Path(TEXT("vcm_moved_aside_0"))));

	TestTrue(TEXT("Redoes the swap"), GEditor->RedoTransaction());
	TestTrue(TEXT("The classes have swapped names again"), CodeModel.FindClass(APath).Pin() == B && CodeModel.FindClass(BPath).Pin() == A);

	GEditor->ResetTransaction(FText::FromString(TEXT("Verse code model undo sequence test")));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class added, then actions that reach it and are undone again: a field added to it, the class renamed,
// its superclass renamed twice. Each undo has to leave the class exactly as the add made it, or the
// record of the add expires and the add can no longer be undone.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelUndoSequenceAddAfterLaterActionsTest, "System.VerseCodeModel.Transaction.Sequence.AddUndoneAfterLaterActions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelUndoSequenceAddAfterLaterActionsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::SequenceTests;

	const UE::Core::FVersePath AddedPath = FUndoSequence::Path(TEXT("us_lost_new"));

	TestTrue(TEXT("The add is undone after a field was added to the class and that was undone"),
		IsAddUndoneAfter(*this, [this, &AddedPath](FVerseCodeModel& CodeModel, const TSharedRef<FVerseCodeModelTransactionContext>& Transactions)
		{
			FVerseEditScope Transaction(Transactions, AddedPath, FText::FromString(TEXT("Add field")));
			const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.FindClass(AddedPath).Pin();
			TestTrue(TEXT("The added class is given a field"), Added.IsValid() && Added->AddField(TEXT("Count"), MakeInt(1)).IsValid());
			return 1;
		}));

	TestTrue(TEXT("The add is undone after the class was renamed and that was undone"),
		IsAddUndoneAfter(*this, [this, &AddedPath](FVerseCodeModel& CodeModel, const TSharedRef<FVerseCodeModelTransactionContext>& Transactions)
		{
			FVerseEditScope Transaction(Transactions, AddedPath, FText::FromString(TEXT("Rename added class")));
			TestTrue(TEXT("The added class is renamed"), CodeModel.RenameClass(AddedPath, TEXT("us_lost_newer")).IsValid());
			return 1;
		}));

	TestTrue(TEXT("The add is undone after its superclass was renamed again, took back its first name, and both were undone"),
		IsAddUndoneAfter(*this, [this](FVerseCodeModel& CodeModel, const TSharedRef<FVerseCodeModelTransactionContext>& Transactions)
		{
			const UE::Core::FVersePath BasePath = FUndoSequence::Path(TEXT("us_lost_base"));
			const UE::Core::FVersePath RootPath = FUndoSequence::Path(TEXT("us_lost_root"));
			const UE::Core::FVersePath TrunkPath = FUndoSequence::Path(TEXT("us_lost_trunk"));
			{
				FVerseEditScope Transaction(Transactions, RootPath, FText::FromString(TEXT("Rename superclass again")));
				TestTrue(TEXT("The superclass is renamed again"), CodeModel.RenameClass(RootPath, TEXT("us_lost_trunk")) == TrunkPath);
			}
			{
				FVerseEditScope Transaction(Transactions, TrunkPath, FText::FromString(TEXT("Rename superclass back")));
				TestTrue(TEXT("Then takes back the name the source gives it"), CodeModel.RenameClass(TrunkPath, TEXT("us_lost_base")) == BasePath);
			}
			return 2;
		}));

	TestTrue(TEXT("The add is undone a second time, after it was undone and redone"),
		IsAddUndoneAfter(*this, [this](FVerseCodeModel& CodeModel, const TSharedRef<FVerseCodeModelTransactionContext>& Transactions)
		{
			TestTrue(TEXT("The add is undone and redone"), GEditor->UndoTransaction() && GEditor->RedoTransaction());
			return 0;
		}));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class renamed, a class added under it, the first renamed again; all three undone, all three redone.
// The editor then applies the records of the second rename in the other order: the rename respells the
// added class before that class's own record is applied, which still has to leave it as the add made it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelUndoSequenceAddAfterRedoneRenameTest, "System.VerseCodeModel.Transaction.Sequence.AddUndoneAfterRenameRedone", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelUndoSequenceAddAfterRedoneRenameTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::SequenceTests;

	const bool bUndone = IsAddUndoneAfter(*this, [this](FVerseCodeModel& CodeModel, const TSharedRef<FVerseCodeModelTransactionContext>& Transactions)
	{
		const UE::Core::FVersePath RootPath = FUndoSequence::Path(TEXT("us_lost_root"));
		{
			FVerseEditScope Transaction(Transactions, RootPath, FText::FromString(TEXT("Rename superclass again")));
			TestTrue(TEXT("The superclass is renamed again"), CodeModel.RenameClass(RootPath, TEXT("us_lost_trunk")).IsValid());
		}

		// The second rename, the add and the first rename, undone and redone.
		for (int32 Index = 0; Index < 3; ++Index)
		{
			TestTrue(TEXT("An action is undone"), GEditor->UndoTransaction());
		}
		for (int32 Index = 0; Index < 3; ++Index)
		{
			TestTrue(TEXT("An action is redone"), GEditor->RedoTransaction());
		}
		return 1;
	});
	TestTrue(TEXT("The add is undone after its superclass was renamed again and the three actions were undone and redone"), bUndone);

	return true;
}

#endif // WITH_AUTOMATION_TESTS
