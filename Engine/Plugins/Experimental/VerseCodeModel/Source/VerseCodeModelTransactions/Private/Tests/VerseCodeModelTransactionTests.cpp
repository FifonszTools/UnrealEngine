// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Editor.h"
#include "Editor/Transactor.h"
#include "HAL/IConsoleManager.h"
#include "Interfaces/IPluginManager.h"
#include "Internationalization/Text.h"
#include "Misc/Guid.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeExit.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "PluginDescriptor.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"
#include "VerseEditScope.h"

#include <atomic>

namespace UE::VerseCodeModel::Transactions::Tests
{

/**
 * A writable module of the project's Verse content, the kind of module AddClass adds model-only classes into: the root
 * module of the first project plugin, by name, that can contain Verse. Empty when there is none.
 */
static FString ContentModulePath()
{
	FString HostName;
	FString VersePath;
	for (const TSharedRef<IPlugin>& Plugin : IPluginManager::Get().GetEnabledPluginsWithContent())
	{
		const FPluginDescriptor& Descriptor = Plugin->GetDescriptor();
		if (Plugin->GetLoadedFrom() == EPluginLoadedFrom::Project && Descriptor.bCanContainVerse && !Descriptor.VersePath.IsEmpty()
			&& (HostName.IsEmpty() || Plugin->GetName() < HostName))
		{
			HostName = Plugin->GetName();
			VersePath = Descriptor.VersePath;
		}
	}
	VersePath.RemoveFromEnd(TEXT("/"));
	return VersePath;
}

/**
 * Empties the editor's undo buffer, so that a test only ever undoes its own transactions and leaves none behind.
 */
static void ResetUndoBuffer()
{
	GEditor->ResetTransaction(FText::FromString(TEXT("Verse code model transaction test")));
}

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/** What every test but the editor-model one builds its own code model from: a class, so that its module is there to add to. */
constexpr const TCHAR* TestSnippet = TEXT("txn_test_host<public> := class {}\n");

/** Adds a model-only class holding Count and Word at ClassPath. Any failure is already reported. */
static TSharedPtr<FVerseCodeModelClass> AddClassWithFields(FAutomationTestBase& Test, FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassPath)
{
	if (!Test.TestTrue(TEXT("Adds the class"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return nullptr;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
	if (!Test.TestNotNull(TEXT("The added class resolves"), Class.Get())
		|| !Test.TestTrue(TEXT("Adds Count"), Class->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(1))).IsValid())
		|| !Test.TestTrue(TEXT("Adds Word"), Class->AddField(TEXT("Word"), FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(FString(TEXT("a")))).IsValid()))
	{
		return nullptr;
	}
	return Class;
}

static FString MakeUnusedClassName()
{
	return FString::Printf(TEXT("vcm_txn_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower());
}

/** A class holding Count and Word in the scope's own code model, under a fresh name so that a test can add several. */
static TSharedPtr<FVerseCodeModelClass> AddTestClass(FAutomationTestBase& Test, const FVerseCodeModelTestScope& Scope)
{
	return AddClassWithFields(Test, Scope.GetMutableCodeModel(), FVerseCodeModelTestScope::MakeTestVersePath(MakeUnusedClassName()));
}

/**
 * A class holding Count and Word in the editor's code model, at a path no earlier run has used: added classes stay in
 * the editor's code model for the whole session.
 */
static TSharedPtr<FVerseCodeModelClass> AddEditorTestClass(FAutomationTestBase& Test)
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (!Test.TestNotNull(TEXT("Code model"), CodeModelSubsystem))
	{
		return nullptr;
	}

	return AddClassWithFields(Test, CodeModelSubsystem->GetMutableCodeModel(), MakeChildVersePath(MakeVersePath(ContentModulePath()), MakeUnusedClassName()));
}

/** Transactions over a test's own code model, filed under the editor's transaction subsystem as the editor's own are. */
static TSharedRef<FVerseCodeModelTransactionContext> MakeTestTransactions(FVerseCodeModel& CodeModel)
{
	return FVerseCodeModelTransactionContext::Create(CodeModel, *UVerseCodeModelTransactionSubsystem::Get());
}

static TSharedPtr<FVerseCodeModelIntValue> FindCount(FVerseCodeModelClass& Class)
{
	return ResolveMutableValueAs<FVerseCodeModelIntValue>(Class.GetMutableField(TEXT("Count")));
}

/**
 * Count's value as the class holds it now; INDEX_NONE when it has no such int.
 * Trap: an undo or a redo makes the class's members anew, so a value read before one is no longer the class's.
 */
static int64 ReadCount(FVerseCodeModelClass& Class)
{
	const TSharedPtr<FVerseCodeModelIntValue> Count = FindCount(Class);
	return Count.IsValid() ? Count->GetValue() : int64(INDEX_NONE);
}

static FString RegenerateClassSourceText(const FVerseCodeModel& CodeModel, const FVerseCodeModelClass& Class)
{
	FString SourceText;
	CodeModel.Source().RegenerateClassSourceText(Class.GetVersePath(), SourceText);
	return SourceText;
}

/** Sets vce.CodeModel.RegenerateBySplicing to its default, 2, for a scope: saves then write their edits into the file's own text. */
struct FScopedRegenerateBySplicing
{
	FScopedRegenerateBySplicing()
		: Variable(IConsoleManager::Get().FindConsoleVariable(TEXT("vce.CodeModel.RegenerateBySplicing")))
		, PreviousValue(Variable != nullptr ? Variable->GetInt() : 0)
	{
		Set(2);
	}

	~FScopedRegenerateBySplicing()
	{
		Set(PreviousValue);
	}

	UE_NONCOPYABLE(FScopedRegenerateBySplicing)

	bool IsValid() const
	{
		return Variable != nullptr;
	}

private:
	void Set(int32 Value) const
	{
		if (Variable != nullptr)
		{
			// At the priority the variable was last set with: a lower one is ignored.
			Variable->Set(Value, EConsoleVariableFlags(Variable->GetFlags() & ECVF_SetByMask));
		}
	}

	IConsoleVariable* Variable;

	int32 PreviousValue;
};

/**
 * Reads, off the line a regeneration by splicing logs, how many times since the editor started a function was printed
 * whole where it differs from its source: the count is the writer's own, which no other module can ask for.
 */
struct FPrintedFunctionCounter : FOutputDevice
{
	FPrintedFunctionCounter()
	{
		GLog->AddOutputDevice(this);
	}

	virtual ~FPrintedFunctionCounter() override
	{
		GLog->RemoveOutputDevice(this);
	}

	// Trap: a device that does not say this gets its lines from the log thread, after the test has read PrintedNum.
	virtual bool CanBeUsedOnMultipleThreads() const override
	{
		return true;
	}

	virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category) override
	{
		static const FString Suffix(TEXT(" functions printed whole."));
		const FString Line(Message);
		if (Line.EndsWith(Suffix, ESearchCase::CaseSensitive))
		{
			int32 NumberBegin = Line.Len() - Suffix.Len();
			while (NumberBegin > 0 && FChar::IsDigit(Line[NumberBegin - 1]))
			{
				--NumberBegin;
			}
			PrintedNum = FCString::Atoi(*Line + NumberBegin);
		}
	}

	/** INDEX_NONE until a regeneration by splicing was logged. */
	std::atomic<int32> PrintedNum = INDEX_NONE;
};

/** A function whose body gives a call an archetype laid out over lines of its own, with a space left after a comma. */
static const FString ShapeSnippet =
	TEXT("txn_shape_vec<public> := class<concrete>:\n")
	TEXT("    Forward<public>:float = 0.0\n")
	TEXT("    Up<public>:float = 0.0\n")
	TEXT("\n")
	TEXT("txn_shape_host<public> := class<concrete>:\n")
	TEXT("    Take<public>(Vec:txn_shape_vec):void = {}\n")
	TEXT("\n")
	TEXT("    Build<public>():void =\n")
	TEXT("        Take(\n")
	TEXT("            txn_shape_vec {\n")
	TEXT("                Forward := -384.0, \n")
	TEXT("                Up := 190.0\n")
	TEXT("            })\n");

/** ShapeSnippet built, with saves splicing, and the edits of Build's body a test makes, each in a transaction of its own. */
struct FShapeFixture
{
	FShapeFixture()
		: Scope(ShapeSnippet)
	{
	}

	/** False, with the reason reported, when the snippet did not build or Build was not read. */
	bool Open(FAutomationTestBase& Test)
	{
		if (!Test.TestTrue(TEXT("Saves can be told to splice"), Splicing.IsValid()) || !Scope.ReportCompiled(Test))
		{
			return false;
		}

		Transactions = MakeTestTransactions(Scope.GetMutableCodeModel());
		Class = Scope.GetMutableCodeModel().FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_shape_host"))).Pin();
		return Test.TestNotNull(TEXT("Build is read"), FindBuild().Get())
			&& Test.TestEqual(TEXT("The source reads as the file at the start"), Regenerate(), ShapeSnippet);
	}

	FString Regenerate() const
	{
		return RegenerateClassSourceText(Scope.GetCodeModel(), *Class);
	}

	/** Trap: looked up on every call, as an undo or a redo makes the class's functions anew. */
	TSharedPtr<FVerseCodeModelFunction> FindBuild() const
	{
		return Class.IsValid() ? Class->GetMutableFunction(TEXT("Build")).Pin() : nullptr;
	}

	TSharedPtr<FVerseCodeModelInvocationExpr> FindCall() const
	{
		const TSharedPtr<FVerseCodeModelFunction> Build = FindBuild();
		const TSharedPtr<FVerseCodeModelBlockExpr> Body = Build.IsValid() ? Build->GetMutableBody().Pin() : nullptr;
		return Body.IsValid() ? CastNode<FVerseCodeModelInvocationExpr>(Body->GetMutableStatement(0).Pin()) : nullptr;
	}

	/** Puts the archetype Text spells in the place of the call's argument, as a panel does: the value's whole text parsed. */
	bool SetVec(const TCHAR* Text) const
	{
		FVerseEditScope Transaction(Transactions.ToSharedRef(), Class->GetVersePath(), FText::FromString(TEXT("Set value")));
		const TSharedPtr<FVerseCodeModelFunction> Build = FindBuild();
		const TSharedPtr<FVerseCodeModelInvocationExpr> Call = FindCall();
		const TSharedPtr<FVerseCodeModelExpr> Value = Call.IsValid() ? Build->ParseExpr(Text) : nullptr;
		return Value.IsValid() && Call->SetArgument(0, Value.ToSharedRef());
	}

	/** Changes the number Up is given where it is, the archetype around it left in place. */
	bool SetUpLiteral(double Value) const
	{
		FVerseEditScope Transaction(Transactions.ToSharedRef(), Class->GetVersePath(), FText::FromString(TEXT("Set number")));
		const TSharedPtr<FVerseCodeModelInvocationExpr> Call = FindCall();
		const TSharedPtr<FVerseCodeModelArchetypeExpr> Vec = Call.IsValid() ? CastNode<FVerseCodeModelArchetypeExpr>(Call->GetMutableArgument(0).Pin()) : nullptr;
		const TSharedPtr<FVerseCodeModelLiteralExpr> Up = Vec.IsValid() ? CastNode<FVerseCodeModelLiteralExpr>(Vec->FindMutableArgument(TEXT("Up")).Pin()) : nullptr;
		return Up.IsValid() && Up->SetValue(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(Value));
	}

	bool InsertStatement(int32 Index, const TCHAR* Text) const
	{
		FVerseEditScope Transaction(Transactions.ToSharedRef(), Class->GetVersePath(), FText::FromString(TEXT("Insert statement")));
		const TSharedPtr<FVerseCodeModelFunction> Build = FindBuild();
		const TSharedPtr<FVerseCodeModelBlockExpr> Body = Build.IsValid() ? Build->GetMutableBody().Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelExpr> Statement = Body.IsValid() ? Build->ParseExpr(Text) : nullptr;
		return Statement.IsValid() && Body->InsertStatement(Index, Statement.ToSharedRef());
	}

	FScopedRegenerateBySplicing Splicing;

	FVerseCodeModelTestScope Scope;

	TSharedPtr<FVerseCodeModelTransactionContext> Transactions;

	TSharedPtr<FVerseCodeModelClass> Class;
};

} // namespace UE::VerseCodeModel::Transactions::Tests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionUndoTargetTest, "System.VerseCodeModel.Transaction.UndoTarget", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionUndoTargetTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	const FVerseCodeModelTestScope Scope(TestSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(Scope.GetMutableCodeModel());
	TestTrue(TEXT("The undo target is the object the context was made with"), Transactions->GetUndoTarget() == UVerseCodeModelTransactionSubsystem::Get());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionUndoRedoTest, "System.VerseCodeModel.Transaction.UndoRedo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionUndoRedoTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TestSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(Scope.GetMutableCodeModel());
	const TSharedPtr<FVerseCodeModelClass> Class = AddTestClass(*this, Scope);
	const TSharedPtr<FVerseCodeModelIntValue> Count = Class.IsValid() ? FindCount(*Class) : nullptr;
	if (!TestNotNull(TEXT("Count is an int"), Count.Get()))
	{
		return false;
	}

	const FString SourceAtStart = RegenerateClassSourceText(Scope.GetCodeModel(), *Class);
	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Set Count")));
		Count->SetValue(5);
	}
	const FString SourceAfterSet = RegenerateClassSourceText(Scope.GetCodeModel(), *Class);

	bool bAddedExtra = false;
	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Add Extra")));
		bAddedExtra = Class->AddField(TEXT("Extra"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(3))).IsValid();
	}
	const FString SourceAfterAdd = RegenerateClassSourceText(Scope.GetCodeModel(), *Class);
	TestTrue(TEXT("Extra was added"), bAddedExtra);

	TestTrue(TEXT("Undoes the added field"), GEditor->UndoTransaction());
	TestEqual(TEXT("The source reads as before the field was added"), RegenerateClassSourceText(Scope.GetCodeModel(), *Class), SourceAfterSet);
	TestTrue(TEXT("Undoes the value"), GEditor->UndoTransaction());
	TestEqual(TEXT("The source reads as at the start"), RegenerateClassSourceText(Scope.GetCodeModel(), *Class), SourceAtStart);
	TestEqual(TEXT("Count is back"), ReadCount(*Class), int64(1));
	TestFalse(TEXT("The added field is gone"), Class->GetField(TEXT("Extra")).IsValid());

	TestTrue(TEXT("Redoes the value"), GEditor->RedoTransaction());
	TestEqual(TEXT("The source reads as after the value was set"), RegenerateClassSourceText(Scope.GetCodeModel(), *Class), SourceAfterSet);
	TestTrue(TEXT("Redoes the added field"), GEditor->RedoTransaction());
	TestEqual(TEXT("The source reads as after the field was added"), RegenerateClassSourceText(Scope.GetCodeModel(), *Class), SourceAfterAdd);
	TestEqual(TEXT("Count is set again"), ReadCount(*Class), int64(5));
	TestTrue(TEXT("The added field is back"), Class->GetField(TEXT("Extra")).IsValid());

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionAddClassTest, "System.VerseCodeModel.Transaction.AddClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionAddClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;
	using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

	// A class the edit adds did not exist when the scope opened, so undoing has to take it out, not restore it.
	const FVerseCodeModelTestScope Scope(TEXT("txn_host<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	ResetUndoBuffer();
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(CodeModel);
	const UE::Core::FVersePath HostPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_host"));
	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_added"));

	// Opened first: the source is built for open classes only.
	if (!TestTrue(TEXT("The host resolves"), CodeModel.FindClass(HostPath).IsValid()))
	{
		return false;
	}

	FString HostSource;
	TestTrue(TEXT("The host regenerates"), CodeModel.Source().RegenerateClassSourceText(HostPath, HostSource));
	{
		FVerseEditScope Transaction(Transactions, HostPath, FText::FromString(TEXT("Add class")));
		if (!TestTrue(TEXT("Added"), CodeModel.AddClass(AddedPath).IsValid()))
		{
			return false;
		}
		const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.FindClass(AddedPath).Pin();
		TestTrue(TEXT("Adds a field"), Added.IsValid() && Added->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(1))).IsValid());
	}
	FString SourceAfterAdd;
	TestTrue(TEXT("The added class's file regenerates"), CodeModel.Source().RegenerateClassSourceText(AddedPath, SourceAfterAdd));
	TestTrue(TEXT("The added class is in its file, with its field"), SourceAfterAdd.Contains(TEXT("txn_added")) && SourceAfterAdd.Contains(TEXT("Count")));

	TestTrue(TEXT("Undoes the add"), GEditor->UndoTransaction());
	const TSharedPtr<FVerseCodeModelClass> Undone = CodeModel.FindClass(AddedPath).Pin();
	TestTrue(TEXT("The added class is out"), !Undone.IsValid() || Undone->IsDeclarationRemoved());
	FString SourceAfterUndo;
	CodeModel.Source().RegenerateClassSourceText(HostPath, SourceAfterUndo);
	TestEqual(TEXT("The host's file reads as before the add"), SourceAfterUndo, HostSource);

	TestTrue(TEXT("Redoes the add"), GEditor->RedoTransaction());
	const TSharedPtr<FVerseCodeModelClass> Redone = CodeModel.FindClass(AddedPath).Pin();
	if (TestTrue(TEXT("The added class is back"), Redone.IsValid() && !Redone->IsDeclarationRemoved()))
	{
		TestTrue(TEXT("With its field"), Redone->GetField(TEXT("Count")).IsValid());
	}
	FString SourceAfterRedo;
	CodeModel.Source().RegenerateClassSourceText(AddedPath, SourceAfterRedo);
	TestEqual(TEXT("The added class's file reads as after the add"), SourceAfterRedo, SourceAfterAdd);

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionRenamePropagationTest, "System.VerseCodeModel.Transaction.RenamePropagation", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionRenamePropagationTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const UE::VerseCodeModel::Tests::FVerseCodeModelTestScope Scope(TEXT(R"(
		txn_rename_base<public> := class:
		    Foo<public>():int = 1

		txn_rename_child<public> := class(txn_rename_base):
		    Foo<override>():int = 2
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(Scope.GetMutableCodeModel());

	// The child is not loaded here: the rename loads it, and the open scope has to pick it up all the same.
	const TSharedPtr<FVerseCodeModelClass> Base = Scope.GetCodeModel().FindClass(UE::VerseCodeModel::Tests::FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_rename_base"))).Pin();
	const TSharedPtr<FVerseCodeModelFunction> Foo = Base.IsValid() ? Base->GetMutableFunction(TEXT("Foo")).Pin() : nullptr;
	if (!TestNotNull(TEXT("Foo"), Foo.Get()))
	{
		return false;
	}

	{
		FVerseEditScope Transaction(Transactions, Base->GetVersePath(), FText::FromString(TEXT("Rename Foo")));
		TestTrue(TEXT("Foo renames"), Base->RenameFunction(*Foo, TEXT("Bar")).bOk);
	}

	const TSharedPtr<FVerseCodeModelClass> Child = Scope.GetCodeModel().FindClass(UE::VerseCodeModel::Tests::FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_rename_child"))).Pin();
	if (!Child.IsValid())
	{
		return false;
	}
	TestTrue(TEXT("The child's override followed"), Child->IsNameDeclared(TEXT("Bar"), EVerseCodeModelFieldFilter::Own));

	TestTrue(TEXT("Undoes the rename"), GEditor->UndoTransaction());
	TestTrue(TEXT("The base is back"), Base->GetFunction(TEXT("Foo")).IsValid() && !Base->GetFunction(TEXT("Bar")).IsValid() && !Base->IsModified());
	TestTrue(TEXT("And so is the child's override"), Child->IsNameDeclared(TEXT("Foo"), EVerseCodeModelFieldFilter::Own) && !Child->IsModified());

	TestTrue(TEXT("Redoes the rename"), GEditor->RedoTransaction());
	TestTrue(TEXT("In both classes"), Base->GetFunction(TEXT("Bar")).IsValid() && Child->IsNameDeclared(TEXT("Bar"), EVerseCodeModelFieldFilter::Own));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionRenameClassTest, "System.VerseCodeModel.Transaction.RenameClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionRenameClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;
	using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TEXT(R"(
		txn_rename_cls_old<public> := class:
		    Count<public>:int = 1

		txn_rename_cls_holder<public> := class:
		    Single<public>:txn_rename_cls_old = txn_rename_cls_old{}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(CodeModel);
	const UE::Core::FVersePath OldPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_rename_cls_old"));
	const UE::Core::FVersePath NewPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_rename_cls_new"));

	// The holder is not loaded here: the rename loads it, and the open scope has to pick it up all the same.
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(OldPath).Pin();
	const TSharedPtr<FVerseCodeModelField> Count = Class.IsValid() ? Class->GetMutableField(TEXT("Count")).Pin() : nullptr;
	if (!TestNotNull(TEXT("Count"), Count.Get()))
	{
		return false;
	}

	{
		FVerseEditScope Transaction(Transactions, OldPath, FText::FromString(TEXT("Rename class")));
		TestEqual(TEXT("The class renames"), CodeModel.RenameClass(OldPath, TEXT("txn_rename_cls_new")), NewPath);
	}

	const TSharedPtr<FVerseCodeModelClass> Holder = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_rename_cls_holder"))).Pin();
	if (!TestNotNull(TEXT("The holder"), Holder.Get()))
	{
		return false;
	}
	TestTrue(TEXT("The holder followed"), Holder->IsModified() && Holder->GetField(TEXT("Single")).Pin()->GetType().GetVersePath() == NewPath);

	TestTrue(TEXT("Undoes the rename"), GEditor->UndoTransaction());
	TestTrue(TEXT("The class is back at its path, in the model and in itself"), CodeModel.FindClass(OldPath).Pin() == Class && Class->GetVersePath() == OldPath && !CodeModel.FindClass(NewPath).IsValid());
	TestEqual(TEXT("Its member followed back"), Count->GetVersePath(), MakeChildVersePath(OldPath, TEXT("Count")));
	TestFalse(TEXT("Nothing is modified"), Class->IsModified() || Holder->IsModified());
	TestEqual(TEXT("The holder spells the compiled name"), Holder->GetField(TEXT("Single")).Pin()->GetType().GetVersePath(), OldPath);

	TestTrue(TEXT("Redoes the rename"), GEditor->RedoTransaction());
	TestTrue(TEXT("The class is at its new path again"), CodeModel.FindClass(NewPath).Pin() == Class && Class->GetVersePath() == NewPath);
	TestTrue(TEXT("And the holder followed again"), Holder->IsModified() && Holder->GetField(TEXT("Single")).Pin()->GetType().GetVersePath() == NewPath);

	// The model's keys have to agree with the class after an undo and a redo.
	TestTrue(TEXT("Undoes the rename again"), GEditor->UndoTransaction());
	TestTrue(TEXT("A new rename goes through"), CodeModel.RenameClass(OldPath, TEXT("txn_rename_cls_other")).IsValid());

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionRenameClassSwapTest, "System.VerseCodeModel.Transaction.RenameClassSwap", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionRenameClassSwapTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;
	using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TEXT(R"(
		txn_swap_a<public> := class:
		    Count<public>:int = 1

		txn_swap_b<public> := class:
		    Value<public>:int = 2

		txn_swap_holder<public> := class:
		    A<public>:txn_swap_a = txn_swap_a{}
		    B<public>:txn_swap_b = txn_swap_b{}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(CodeModel);
	const UE::Core::FVersePath APath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_swap_a"));
	const UE::Core::FVersePath BPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_swap_b"));
	const UE::Core::FVersePath TempPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_swap_temp"));

	const TSharedPtr<FVerseCodeModelClass> A = CodeModel.FindClass(APath).Pin();
	const TSharedPtr<FVerseCodeModelClass> B = CodeModel.FindClass(BPath).Pin();
	const TSharedPtr<FVerseCodeModelClass> Holder = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_swap_holder"))).Pin();
	if (!A.IsValid() || !B.IsValid() || !Holder.IsValid())
	{
		return false;
	}

	FString SourceBefore;
	CodeModel.Source().RegenerateClassSourceText(APath, SourceBefore);

	// A swap as the panel makes it: three renames through a temporary name, one undo step each.
	{
		FVerseEditScope Transaction(Transactions, APath, FText::FromString(TEXT("Rename a")));
		TestEqual(TEXT("a to temp"), CodeModel.RenameClass(APath, TEXT("txn_swap_temp")), TempPath);
	}
	{
		FVerseEditScope Transaction(Transactions, BPath, FText::FromString(TEXT("Rename b")));
		TestEqual(TEXT("b to a"), CodeModel.RenameClass(BPath, TEXT("txn_swap_a")), APath);
	}
	{
		FVerseEditScope Transaction(Transactions, TempPath, FText::FromString(TEXT("Rename temp")));
		TestEqual(TEXT("temp to b"), CodeModel.RenameClass(TempPath, TEXT("txn_swap_b")), BPath);
	}
	TestTrue(TEXT("Swapped"), CodeModel.FindClass(APath).Pin() == B && CodeModel.FindClass(BPath).Pin() == A);

	TestTrue(TEXT("Undoes temp to b"), GEditor->UndoTransaction());
	TestTrue(TEXT("Undoes b to a"), GEditor->UndoTransaction());
	TestTrue(TEXT("Undoes a to temp"), GEditor->UndoTransaction());

	TestTrue(TEXT("Each class is back at its path"), CodeModel.FindClass(APath).Pin() == A && CodeModel.FindClass(BPath).Pin() == B);
	TestFalse(TEXT("The temporary name is gone"), CodeModel.FindClass(TempPath).IsValid());
	TestTrue(TEXT("In themselves too"), A->GetVersePath() == APath && B->GetVersePath() == BPath);
	TestFalse(TEXT("Nothing is modified"), A->IsModified() || B->IsModified() || Holder->IsModified());
	TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());

	FString SourceAfter;
	CodeModel.Source().RegenerateClassSourceText(APath, SourceAfter);
	TestEqual(TEXT("The file reads as it did"), SourceAfter, SourceBefore);

	TArray<UE::Core::FVersePath> AllClasses;
	CodeModel.Query().GatherAllClassVersePaths(AllClasses);
	TestTrue(TEXT("The query lists the two classes once each, nothing more"),
		AllClasses.Contains(APath) && AllClasses.Contains(BPath) && !AllClasses.Contains(TempPath)
		&& AllClasses.Num() == TSet<UE::Core::FVersePath>(AllClasses).Num());

	TestTrue(TEXT("Redoes a to temp"), GEditor->RedoTransaction());
	TestTrue(TEXT("Redoes b to a"), GEditor->RedoTransaction());
	TestTrue(TEXT("Redoes temp to b"), GEditor->RedoTransaction());
	TestTrue(TEXT("Swapped again"), CodeModel.FindClass(APath).Pin() == B && CodeModel.FindClass(BPath).Pin() == A);

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionNestedTest, "System.VerseCodeModel.Transaction.NestedScopes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionNestedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TestSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(Scope.GetMutableCodeModel());
	const TSharedPtr<FVerseCodeModelClass> Class = AddTestClass(*this, Scope);
	const TSharedPtr<FVerseCodeModelIntValue> Count = Class.IsValid() ? FindCount(*Class) : nullptr;
	if (!TestNotNull(TEXT("Count is an int"), Count.Get()))
	{
		return false;
	}

	const FString SourceAtStart = RegenerateClassSourceText(Scope.GetCodeModel(), *Class);
	{
		FVerseEditScope Outer(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Outer")));
		{
			FVerseEditScope Inner(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Inner")));
			Count->SetValue(5);
		}
		TestTrue(TEXT("Renames Word"), Class->RenameField(TEXT("Word"), TEXT("Text")).bOk);
	}

	TestTrue(TEXT("Undoes both edits at once"), GEditor->UndoTransaction());
	TestEqual(TEXT("The source reads as at the start"), RegenerateClassSourceText(Scope.GetCodeModel(), *Class), SourceAtStart);
	TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionNestedClassesTest, "System.VerseCodeModel.Transaction.NestedScopesOfDifferentClasses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionNestedClassesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TestSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(Scope.GetMutableCodeModel());
	const TSharedPtr<FVerseCodeModelClass> OuterClass = AddTestClass(*this, Scope);
	const TSharedPtr<FVerseCodeModelClass> InnerClass = AddTestClass(*this, Scope);
	const TSharedPtr<FVerseCodeModelIntValue> OuterCount = OuterClass.IsValid() ? FindCount(*OuterClass) : nullptr;
	const TSharedPtr<FVerseCodeModelIntValue> InnerCount = InnerClass.IsValid() ? FindCount(*InnerClass) : nullptr;
	if (!TestNotNull(TEXT("The outer class's Count is an int"), OuterCount.Get())
		|| !TestNotNull(TEXT("The inner class's Count is an int"), InnerCount.Get()))
	{
		return false;
	}

	{
		FVerseEditScope Outer(Transactions, OuterClass->GetVersePath(), FText::FromString(TEXT("Outer")));
		{
			FVerseEditScope Inner(Transactions, InnerClass->GetVersePath(), FText::FromString(TEXT("Inner")));
			InnerCount->SetValue(5);
		}
		OuterCount->SetValue(6);
	}

	TestTrue(TEXT("Undoes both classes at once"), GEditor->UndoTransaction());
	TestEqual(TEXT("The inner class is back"), ReadCount(*InnerClass), int64(1));
	TestEqual(TEXT("The outer class is back"), ReadCount(*OuterClass), int64(1));
	TestFalse(TEXT("Nothing else to undo"), GEditor->Trans->CanUndo());

	const TSharedPtr<FVerseCodeModelIntValue> UndoneInnerCount = FindCount(*InnerClass);
	if (!TestNotNull(TEXT("The inner class's Count is an int after the undo"), UndoneInnerCount.Get()))
	{
		return false;
	}

	{
		FVerseEditScope Outer(Transactions, OuterClass->GetVersePath(), FText::FromString(TEXT("Outer")));
		{
			FVerseEditScope Inner(Transactions, InnerClass->GetVersePath(), FText::FromString(TEXT("Inner")));
			UndoneInnerCount->SetValue(7);
		}
		Outer.Fail(FText::FromString(TEXT("Refused")));
	}

	TestFalse(TEXT("Failing the outer scope records nothing, the inner scope's edit included"), GEditor->Trans->CanUndo());
	TestEqual(TEXT("Failing the outer scope puts the inner class back"), ReadCount(*InnerClass), int64(1));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionUnchangedTest,"System.VerseCodeModel.Transaction.UnchangedEditRecordsNothing", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionUnchangedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TestSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(Scope.GetMutableCodeModel());
	const TSharedPtr<FVerseCodeModelClass> Class = AddTestClass(*this, Scope);
	if (!Class.IsValid())
	{
		return false;
	}

	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Add Count again")));
		TestFalse(TEXT("A second Count is refused"), Class->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(2))).IsValid());
	}

	TestFalse(TEXT("A refused edit leaves nothing to undo"), GEditor->Trans->CanUndo());

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionFailTest, "System.VerseCodeModel.Transaction.FailRecordsNothing", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionFailTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TestSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(Scope.GetMutableCodeModel());
	const TSharedPtr<FVerseCodeModelClass> Class = AddTestClass(*this, Scope);
	const TSharedPtr<FVerseCodeModelIntValue> Count = Class.IsValid() ? FindCount(*Class) : nullptr;
	if (!TestNotNull(TEXT("Count is an int"), Count.Get()))
	{
		return false;
	}

	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Set Count")));
		Count->SetValue(5);
		Transaction.Fail(FText::FromString(TEXT("Refused")));
	}

	TestFalse(TEXT("A failed edit leaves nothing to undo"), GEditor->Trans->CanUndo());
	TestEqual(TEXT("Failing puts the value back"), ReadCount(*Class), int64(1));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionModelChangedTest, "System.VerseCodeModel.Transaction.ExpiresOnModelChanged", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionModelChangedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const UE::VerseCodeModel::Tests::FVerseCodeModelTestScope Scope(TEXT(R"(
		txn_expire_subject<public> := class:
		    Count<public>:int = 3
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(Scope.GetMutableCodeModel());
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("txn_expire_subject"));
	const TSharedPtr<FVerseCodeModelIntValue> Count = Class.IsValid() ? FindCount(*Class) : nullptr;
	if (!TestNotNull(TEXT("Count is an int"), Count.Get()))
	{
		return false;
	}

	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Set Count")));
		Count->SetValue(5);
	}

	if (!TestTrue(TEXT("Rebuilt"), Scope.Recompile()))
	{
		return false;
	}

	// Set back to what the record expects, so that only the build stands between the record and an undo.
	const TSharedPtr<FVerseCodeModelIntValue> RefreshedCount = FindCount(*Class);
	if (!TestNotNull(TEXT("Count survives the refresh"), RefreshedCount.Get()))
	{
		return false;
	}
	RefreshedCount->SetValue(5);

	GEditor->UndoTransaction();
	TestEqual(TEXT("An edit from before the refresh is not undone"), RefreshedCount->GetValue(), int64(5));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionOutsideScopeTest, "System.VerseCodeModel.Transaction.EditOutsideScopeExpires", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionOutsideScopeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TestSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(Scope.GetMutableCodeModel());
	const TSharedPtr<FVerseCodeModelClass> Class = AddTestClass(*this, Scope);
	const TSharedPtr<FVerseCodeModelIntValue> Count = Class.IsValid() ? FindCount(*Class) : nullptr;
	if (!TestNotNull(TEXT("Count is an int"), Count.Get()))
	{
		return false;
	}

	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Set Count")));
		Count->SetValue(5);
	}
	Count->SetValue(7);

	GEditor->UndoTransaction();
	TestEqual(TEXT("The edit made outside a transaction survives"), Count->GetValue(), int64(7));

	ResetUndoBuffer();
	return true;
}

// The one test on the editor's code model, through the editor's transactions: what the editor itself runs. A scope
// opened without a context records through UVerseCodeModelTransactionSubsystem, which files the records and is told
// once undo or redo applies them. Every other test here edits a code model of its own.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionEditorModelTest, "System.VerseCodeModel.Transaction.EditorModel", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionEditorModelTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	UVerseCodeModelTransactionSubsystem* Transactions = UVerseCodeModelTransactionSubsystem::Get();
	const TSharedPtr<FVerseCodeModelClass> Class = AddEditorTestClass(*this);
	const TSharedPtr<FVerseCodeModelIntValue> Count = Class.IsValid() ? FindCount(*Class) : nullptr;
	if (!TestNotNull(TEXT("Transactions"), Transactions) || !TestNotNull(TEXT("Count is an int"), Count.Get()))
	{
		return false;
	}

	int32 Broadcasts = 0;
	const FDelegateHandle Handle = Transactions->OnHistoryApplied().AddLambda([&Broadcasts]()
	{
		++Broadcasts;
	});

	{
		FVerseEditScope Transaction(Class->GetVersePath(), FText::FromString(TEXT("Set Count")));
		Count->SetValue(5);
	}
	TestTrue(TEXT("Undoes the edit"), GEditor->UndoTransaction());
	TestEqual(TEXT("Count is back"), ReadCount(*Class), int64(1));
	TestEqual(TEXT("An undo broadcasts once"), Broadcasts, 1);
	TestTrue(TEXT("Redoes the edit"), GEditor->RedoTransaction());
	TestEqual(TEXT("Count is set again"), ReadCount(*Class), int64(5));
	TestEqual(TEXT("A redo broadcasts once"), Broadcasts, 2);

	Transactions->OnHistoryApplied().Remove(Handle);
	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionFunctionTest, "System.VerseCodeModel.Transaction.Function", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionFunctionTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TestSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(Scope.GetMutableCodeModel());
	const TSharedPtr<FVerseCodeModelClass> Class = AddTestClass(*this, Scope);
	if (!Class.IsValid())
	{
		return false;
	}

	const FString SourceAtStart = RegenerateClassSourceText(Scope.GetCodeModel(), *Class);
	bool bAddedHelper = false;
	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Add Helper")));
		bAddedHelper = Class->ImportFunctionVerseText(TEXT("Helper<public>():int = 1")).IsValid();
	}
	if (!TestTrue(TEXT("Helper was added"), bAddedHelper))
	{
		return false;
	}
	const FString SourceAfterAdd = RegenerateClassSourceText(Scope.GetCodeModel(), *Class);
	TestTrue(TEXT("The source declares Helper"), SourceAfterAdd.Contains(TEXT("Helper")));

	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Rename Helper")));
		TestTrue(TEXT("Renames Helper"), Class->RenameFunction(TEXT("Helper"), TEXT("Assist")).bOk);
	}
	const FString SourceAfterRename = RegenerateClassSourceText(Scope.GetCodeModel(), *Class);
	TestTrue(TEXT("The source declares Assist"), SourceAfterRename.Contains(TEXT("Assist")));

	TestTrue(TEXT("Undoes the rename"), GEditor->UndoTransaction());
	TestEqual(TEXT("The source reads as after the add"), RegenerateClassSourceText(Scope.GetCodeModel(), *Class), SourceAfterAdd);
	TestTrue(TEXT("Helper is back under its name"), Class->GetFunction(TEXT("Helper")).IsValid() && !Class->GetFunction(TEXT("Assist")).IsValid());
	TestTrue(TEXT("Undoes the add"), GEditor->UndoTransaction());
	TestEqual(TEXT("The source reads as at the start"), RegenerateClassSourceText(Scope.GetCodeModel(), *Class), SourceAtStart);
	TestEqual(TEXT("No function"), Class->GetFunctions().Num(), 0);

	TestTrue(TEXT("Redoes the add"), GEditor->RedoTransaction());
	TestEqual(TEXT("The source reads as after the add"), RegenerateClassSourceText(Scope.GetCodeModel(), *Class), SourceAfterAdd);
	TestTrue(TEXT("The added function is back"), Class->GetFunction(TEXT("Helper")).IsValid());
	TestTrue(TEXT("Redoes the rename"), GEditor->RedoTransaction());
	TestEqual(TEXT("The source reads as after the rename"), RegenerateClassSourceText(Scope.GetCodeModel(), *Class), SourceAfterRename);

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionReAddClassTest, "System.VerseCodeModel.Transaction.ReAddClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionReAddClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;
	using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

	// Add, undo, add the same class again: the undone add leaves an instance flagged removed, which the second add
	// has to take the place of, and the history has to read the second add as one more step on top of the first.
	const FVerseCodeModelTestScope Scope(TEXT("txn_readd_host<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	ResetUndoBuffer();
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(CodeModel);
	const UE::Core::FVersePath HostPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_readd_host"));
	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_readd_added"));

	if (!TestTrue(TEXT("The host resolves"), CodeModel.FindClass(HostPath).IsValid()))
	{
		return false;
	}

	FString HostSource;
	TestTrue(TEXT("The host regenerates"), CodeModel.Source().RegenerateClassSourceText(HostPath, HostSource));
	{
		FVerseEditScope Transaction(Transactions, HostPath, FText::FromString(TEXT("Add class")));
		if (!TestTrue(TEXT("Added"), CodeModel.AddClass(AddedPath).IsValid()))
		{
			return false;
		}
	}

	TestTrue(TEXT("Undoes the add"), GEditor->UndoTransaction());
	const TSharedPtr<FVerseCodeModelClass> Undone = CodeModel.FindClass(AddedPath).Pin();
	TestFalse(TEXT("The undone add leaves no class to find"), Undone.IsValid());

	{
		FVerseEditScope Transaction(Transactions, HostPath, FText::FromString(TEXT("Add class again")));
		if (!TestTrue(TEXT("Added again over the undone one"), CodeModel.AddClass(AddedPath).IsValid()))
		{
			return false;
		}
		const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.FindClass(AddedPath).Pin();
		TestTrue(TEXT("Adds a field"), Added.IsValid() && Added->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(1))).IsValid());
	}
	FString SourceAfterSecondAdd;
	CodeModel.Source().RegenerateClassSourceText(AddedPath, SourceAfterSecondAdd);
	TestTrue(TEXT("The second add is in its file"), SourceAfterSecondAdd.Contains(TEXT("txn_readd_added")) && SourceAfterSecondAdd.Contains(TEXT("Count")));

	TestTrue(TEXT("Undoes the second add"), GEditor->UndoTransaction());
	FString SourceAfterUndo;
	CodeModel.Source().RegenerateClassSourceText(HostPath, SourceAfterUndo);
	TestFalse(TEXT("The undone second add leaves no class to find"), CodeModel.FindClass(AddedPath).IsValid());
	TestEqual(TEXT("The host's file reads as before either add"), SourceAfterUndo, HostSource);

	TestTrue(TEXT("Redoes the second add"), GEditor->RedoTransaction());
	const TSharedPtr<FVerseCodeModelClass> Redone = CodeModel.FindClass(AddedPath).Pin();
	if (TestTrue(TEXT("The second add is back"), Redone.IsValid() && !Redone->IsDeclarationRemoved()))
	{
		TestTrue(TEXT("With its field"), Redone->GetField(TEXT("Count")).IsValid());
	}
	FString SourceAfterRedo;
	CodeModel.Source().RegenerateClassSourceText(AddedPath, SourceAfterRedo);
	TestEqual(TEXT("The added class's file reads as after the second add"), SourceAfterRedo, SourceAfterSecondAdd);

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionRemoveClassTest, "System.VerseCodeModel.Transaction.RemoveClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionRemoveClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;
	using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

	// Removing a built class in a transaction, then undoing it: the class is gone to FindClass once removed, so the
	// undo has to bring it back through RestoreRemovedClass before loading what it was.
	const FVerseCodeModelTestScope Scope(TEXT(
		"txn_remove_kept<public> := class {}\n"
		"txn_remove_subject<public> := class:\n"
		"    Count<public>:int = 1\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	ResetUndoBuffer();
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(CodeModel);
	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_remove_subject"));

	// Opened first: the source is built for open classes only.
	if (!TestTrue(TEXT("The subject resolves"), CodeModel.FindClass(SubjectPath).IsValid()))
	{
		return false;
	}

	FString SourceBefore;
	if (!TestTrue(TEXT("The subject regenerates"), CodeModel.Source().RegenerateClassSourceText(SubjectPath, SourceBefore)))
	{
		return false;
	}

	{
		FVerseEditScope Transaction(Transactions, SubjectPath, FText::FromString(TEXT("Remove class")));
		if (!TestTrue(TEXT("Removed"), CodeModel.RemoveClass(SubjectPath).bOk))
		{
			return false;
		}
	}
	TestFalse(TEXT("Gone to FindClass"), CodeModel.FindClass(SubjectPath).IsValid());

	TestTrue(TEXT("Undoes the removal"), GEditor->UndoTransaction());
	const TSharedPtr<FVerseCodeModelClass> Undone = CodeModel.FindClass(SubjectPath).Pin();
	if (TestTrue(TEXT("The class is back"), Undone.IsValid() && !Undone->IsDeclarationRemoved()))
	{
		TestTrue(TEXT("With its field"), Undone->GetField(TEXT("Count")).IsValid());
	}
	FString SourceAfterUndo;
	CodeModel.Source().RegenerateClassSourceText(SubjectPath, SourceAfterUndo);
	TestEqual(TEXT("The file reads as before the removal"), SourceAfterUndo, SourceBefore);

	TestTrue(TEXT("Redoes the removal"), GEditor->RedoTransaction());
	TestFalse(TEXT("Gone to FindClass again"), CodeModel.FindClass(SubjectPath).IsValid());
	TestFalse(TEXT("And to the queries"), CodeModel.Query().HasVersePath(SubjectPath));

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionAddedAloneClassTest, "System.VerseCodeModel.Transaction.AddedAloneClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionAddedAloneClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;
	using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

	// A class added to a file of its own is forgotten outright by RemoveClass, which an undo of its add does too: the
	// history has to bring it back from its saved form, with its field, on a redo of the add and an undo of the removal.
	const FVerseCodeModelTestScope Scope(TEXT("txn_alone_existing<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	ResetUndoBuffer();
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(CodeModel);
	const UE::Core::FVersePath AlonePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_alone_added"));

	{
		FVerseEditScope Transaction(Transactions, AlonePath, FText::FromString(TEXT("Add class")));
		const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.AddClass(AlonePath).Pin();
		if (!TestNotNull(TEXT("Added alone"), Added.Get()))
		{
			return false;
		}
		TestTrue(TEXT("Adds a field"), Added->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(1))).IsValid());
	}

	TestTrue(TEXT("Undoes the add"), GEditor->UndoTransaction());
	TestFalse(TEXT("The added class is gone"), CodeModel.FindClass(AlonePath).IsValid());

	TestTrue(TEXT("Redoes the add"), GEditor->RedoTransaction());
	const TSharedPtr<FVerseCodeModelClass> Redone = CodeModel.FindClass(AlonePath).Pin();
	if (TestTrue(TEXT("The added class is back"), Redone.IsValid()))
	{
		TestTrue(TEXT("Still to be inserted"), Redone->IsDeclarationAdded());
		TestTrue(TEXT("With its field"), Redone->GetField(TEXT("Count")).IsValid());
	}

	{
		FVerseEditScope Transaction(Transactions, AlonePath, FText::FromString(TEXT("Remove class")));
		TestTrue(TEXT("Removed"), CodeModel.RemoveClass(AlonePath).bOk);
	}
	TestFalse(TEXT("Forgotten by the removal"), CodeModel.FindClass(AlonePath).IsValid());

	TestTrue(TEXT("Undoes the removal"), GEditor->UndoTransaction());
	const TSharedPtr<FVerseCodeModelClass> Restored = CodeModel.FindClass(AlonePath).Pin();
	if (TestTrue(TEXT("The class is back"), Restored.IsValid()))
	{
		TestTrue(TEXT("Still to be inserted"), Restored->IsDeclarationAdded());
		TestTrue(TEXT("With its field"), Restored->GetField(TEXT("Count")).IsValid());
	}
	TestTrue(TEXT("The queries have it again"), CodeModel.Query().HasVersePath(AlonePath));

	TestTrue(TEXT("Redoes the removal"), GEditor->RedoTransaction());
	TestFalse(TEXT("Gone again"), CodeModel.FindClass(AlonePath).IsValid());

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionAnnouncesEditTest, "System.VerseCodeModel.Transaction.AnnouncesEdit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionAnnouncesEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	// A value set inside a scope reaches OnModelEdited once when the scope closes; a refused edit reaches nobody.
	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TestSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(Scope.GetMutableCodeModel());
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = AddTestClass(*this, Scope);
	if (!Class.IsValid())
	{
		return false;
	}

	int32 Announced = 0;
	const FDelegateHandle Handle = CodeModel.Event().OnModelEdited().AddLambda([&Announced, ClassVersePath = Class->GetVersePath()](const UE::Core::FVersePath& EditedVersePath)
	{
		Announced += EditedVersePath == ClassVersePath ? 1 : 0;
	});

	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Set Count")));
		const TSharedPtr<FVerseCodeModelIntValue> Count = StaticCastSharedPtr<FVerseCodeModelIntValue>(Class->GetMutableField(TEXT("Count")).Pin()->GetMutableValue().Pin());
		if (TestNotNull(TEXT("Count holds an int"), Count.Get()))
		{
			Count->SetValue(int64(5));
		}
		TestEqual(TEXT("Nothing is announced while the scope is open"), Announced, 0);
	}
	TestEqual(TEXT("The closed scope announces the class once"), Announced, 1);

	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Add Count again")));
		TestFalse(TEXT("A second Count is refused"), Class->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(2))).IsValid());
	}
	TestEqual(TEXT("A scope that changed nothing announces nothing"), Announced, 1);

	CodeModel.Event().OnModelEdited().Remove(Handle);
	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionBodyEditTest, "System.VerseCodeModel.Transaction.BodyEdit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionBodyEditTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TEXT(R"(
	txn_body_host<public> := class:
	    Count<public>:int = 0
	    Bump<public>(N:int):int =
	        M := N + 1
	        M
)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(CodeModel);
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_body_host"))).Pin();
	const TSharedPtr<FVerseCodeModelFunction> Bump = Class.IsValid() ? Class->GetMutableFunction(TEXT("Bump")).Pin() : nullptr;
	TSharedPtr<FVerseCodeModelBlockExpr> Body = Bump.IsValid() ? Bump->GetMutableBody().Pin() : nullptr;
	if (!TestNotNull(TEXT("Bump has a body tree"), Body.Get()))
	{
		return false;
	}

	const FString SourceAtStart = RegenerateClassSourceText(CodeModel, *Class);
	const TSharedPtr<FVerseCodeModelExpr> Statement = Bump->ParseExpr(TEXT("K := M * 2"));
	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Insert statement")));
		TestTrue(TEXT("Inserts the statement"), Statement.IsValid() && Body->InsertStatement(1, Statement.ToSharedRef()));
	}
	const FString SourceAfterInsert = RegenerateClassSourceText(CodeModel, *Class);
	TestTrue(TEXT("The source carries the statement"), SourceAfterInsert.Contains(TEXT("K := M * 2")));
	TestNotEqual(TEXT("The source changed"), SourceAfterInsert, SourceAtStart);

	const auto FindBumpBody = [&Class]()
	{
		const TSharedPtr<const FVerseCodeModelFunction> Found = Class->GetFunction(TEXT("Bump")).Pin();
		return Found.IsValid() ? Found->GetBody().Pin() : nullptr;
	};

	// As in the editor: a client holds a node of the tree. The undo makes the function anew, so the node is of a tree
	// the class no longer holds: it has no path, and asking for one must not read the tree again under the walk.
	Body.Reset();
	TestTrue(TEXT("Undoes the insertion"), GEditor->UndoTransaction());
	TestEqual(TEXT("The source reads as at the start"), RegenerateClassSourceText(CodeModel, *Class), SourceAtStart);
	TestFalse(TEXT("A node of the stale tree has no path"), Statement.IsValid() && Statement->GetNodePath().IsSet());
	const TSharedPtr<const FVerseCodeModelBlockExpr> Undone = FindBumpBody();
	TestTrue(TEXT("The tree reads the restored text"), Undone.IsValid() && Undone->GetStatements().Num() == 2);

	TestTrue(TEXT("Redoes the insertion"), GEditor->RedoTransaction());
	TestEqual(TEXT("The source reads as after the insertion"), RegenerateClassSourceText(CodeModel, *Class), SourceAfterInsert);
	const TSharedPtr<const FVerseCodeModelBlockExpr> Redone = FindBumpBody();
	TestTrue(TEXT("The tree reads the redone text"), Redone.IsValid() && Redone->GetStatements().Num() == 3);

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionSameShapeReplacementTest, "System.VerseCodeModel.Transaction.SameShapeReplacement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionSameShapeReplacementTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	FShapeFixture Fixture;
	if (!Fixture.Open(*this))
	{
		return false;
	}

	FPrintedFunctionCounter Counter;
	TestTrue(TEXT("Replaces the argument by one of the same shape"), Fixture.SetVec(TEXT("txn_shape_vec{Forward := -384.0, Up := 200.0}")));
	const FString SourceAfterEdit = Fixture.Regenerate();
	const int32 PrintedNumAfterEdit = Counter.PrintedNum.load();
	TestEqual(TEXT("Only the number changed"), SourceAfterEdit, ShapeSnippet.Replace(TEXT("190.0"), TEXT("200.0"), ESearchCase::CaseSensitive));
	TestNotEqual(TEXT("The edit was written by splicing"), PrintedNumAfterEdit, int32(INDEX_NONE));

	TestTrue(TEXT("Undoes the replacement"), GEditor->UndoTransaction());
	TestEqual(TEXT("The source reads as at the start"), Fixture.Regenerate(), ShapeSnippet);
	// As a panel showing the function does after an undo: the tree the edit was made on is let go for one read from the text put back.
	TestTrue(TEXT("The body reads as put back"), Fixture.FindCall().IsValid());

	TestTrue(TEXT("Redoes the replacement"), GEditor->RedoTransaction());
	TestTrue(TEXT("The body reads as redone"), Fixture.FindCall().IsValid());
	const FString SourceAfterRedo = Fixture.Regenerate();
	TestEqual(TEXT("The redo writes what the edit wrote"), SourceAfterRedo, SourceAfterEdit);
	TestEqual(TEXT("No function was printed whole, from the edit to the redo"), Counter.PrintedNum.load(), PrintedNumAfterEdit);
	ResetUndoBuffer();
	TestTrue(TEXT("The source compiles as redone"), Fixture.Scope.RecompileWithTexts(SourceAfterRedo));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionSameShapeSequenceTest, "System.VerseCodeModel.Transaction.SameShapeReplacementSequence", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionSameShapeSequenceTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	FShapeFixture Fixture;
	if (!Fixture.Open(*this))
	{
		return false;
	}

	TestTrue(TEXT("Changes Up"), Fixture.SetVec(TEXT("txn_shape_vec{Forward := -384.0, Up := 200.0}")));
	const FString SourceAfterFirst = Fixture.Regenerate();
	TestEqual(TEXT("Only Up's number changed"), SourceAfterFirst, ShapeSnippet.Replace(TEXT("190.0"), TEXT("200.0"), ESearchCase::CaseSensitive));

	TestTrue(TEXT("Changes Forward"), Fixture.SetVec(TEXT("txn_shape_vec{Forward := -390.0, Up := 200.0}")));
	const FString SourceAfterSecond = Fixture.Regenerate();
	TestEqual(TEXT("Only the two numbers changed"), SourceAfterSecond,
		ShapeSnippet.Replace(TEXT("190.0"), TEXT("200.0"), ESearchCase::CaseSensitive).Replace(TEXT("-384.0"), TEXT("-390.0"), ESearchCase::CaseSensitive));

	TestTrue(TEXT("Undoes the second change"), GEditor->UndoTransaction());
	TestEqual(TEXT("The source reads as after the first change"), Fixture.Regenerate(), SourceAfterFirst);
	TestTrue(TEXT("Undoes the first change"), GEditor->UndoTransaction());
	TestEqual(TEXT("The source reads as at the start"), Fixture.Regenerate(), ShapeSnippet);
	TestTrue(TEXT("Redoes the first change"), GEditor->RedoTransaction());
	TestEqual(TEXT("The first redo writes what the first change wrote"), Fixture.Regenerate(), SourceAfterFirst);
	TestTrue(TEXT("Redoes the second change"), GEditor->RedoTransaction());
	const FString SourceAfterRedo = Fixture.Regenerate();
	TestEqual(TEXT("The second redo writes what the second change wrote"), SourceAfterRedo, SourceAfterSecond);

	TestTrue(TEXT("Changes Up again, with no build since the redo"), Fixture.SetVec(TEXT("txn_shape_vec{Forward := -390.0, Up := 220.0}")));
	const FString SourceAfterThird = Fixture.Regenerate();
	TestEqual(TEXT("Only the two numbers changed, after the redo"), SourceAfterThird,
		ShapeSnippet.Replace(TEXT("190.0"), TEXT("220.0"), ESearchCase::CaseSensitive).Replace(TEXT("-384.0"), TEXT("-390.0"), ESearchCase::CaseSensitive));
	ResetUndoBuffer();
	TestTrue(TEXT("The source compiles as edited"), Fixture.Scope.RecompileWithTexts(SourceAfterThird));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionEditAfterUndoTest, "System.VerseCodeModel.Transaction.SameShapeReplacementAfterUndo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionEditAfterUndoTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	FShapeFixture Fixture;
	if (!Fixture.Open(*this))
	{
		return false;
	}

	TestTrue(TEXT("Changes Up"), Fixture.SetVec(TEXT("txn_shape_vec{Forward := -384.0, Up := 200.0}")));
	TestEqual(TEXT("Only the number changed"), Fixture.Regenerate(), ShapeSnippet.Replace(TEXT("190.0"), TEXT("200.0"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("Undoes the change"), GEditor->UndoTransaction());
	TestEqual(TEXT("The source reads as at the start"), Fixture.Regenerate(), ShapeSnippet);

	TestTrue(TEXT("Changes Up to another number, with no build since the undo"), Fixture.SetVec(TEXT("txn_shape_vec{Forward := -384.0, Up := 210.0}")));
	const FString SourceAfterEdit = Fixture.Regenerate();
	TestEqual(TEXT("Only the number changed, after the undo"), SourceAfterEdit, ShapeSnippet.Replace(TEXT("190.0"), TEXT("210.0"), ESearchCase::CaseSensitive));
	ResetUndoBuffer();
	TestTrue(TEXT("The source compiles as edited"), Fixture.Scope.RecompileWithTexts(SourceAfterEdit));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionLiteralRedoTest, "System.VerseCodeModel.Transaction.LiteralEditRedo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionLiteralRedoTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	FShapeFixture Fixture;
	if (!Fixture.Open(*this))
	{
		return false;
	}

	TestTrue(TEXT("Changes the number where it is"), Fixture.SetUpLiteral(200.0));
	const FString SourceAfterEdit = Fixture.Regenerate();
	TestEqual(TEXT("Only the number changed"), SourceAfterEdit, ShapeSnippet.Replace(TEXT("190.0"), TEXT("200.0"), ESearchCase::CaseSensitive));

	TestTrue(TEXT("Undoes the change"), GEditor->UndoTransaction());
	TestEqual(TEXT("The source reads as at the start"), Fixture.Regenerate(), ShapeSnippet);
	TestTrue(TEXT("Redoes the change"), GEditor->RedoTransaction());
	const FString SourceAfterRedo = Fixture.Regenerate();
	TestEqual(TEXT("The redo writes what the edit wrote"), SourceAfterRedo, SourceAfterEdit);
	ResetUndoBuffer();
	TestTrue(TEXT("The source compiles as redone"), Fixture.Scope.RecompileWithTexts(SourceAfterRedo));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionOtherShapeRedoTest, "System.VerseCodeModel.Transaction.OtherShapeEditRedo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionOtherShapeRedoTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	FShapeFixture Fixture;
	if (!Fixture.Open(*this))
	{
		return false;
	}

	TestTrue(TEXT("Inserts a statement"), Fixture.InsertStatement(1, TEXT("Take(txn_shape_vec{})")));
	const FString SourceAfterEdit = Fixture.Regenerate();
	TestTrue(TEXT("The source carries the statement"), SourceAfterEdit.Replace(TEXT(" "), TEXT("")).Contains(TEXT("Take(txn_shape_vec{})\n")));

	TestTrue(TEXT("Undoes the insertion"), GEditor->UndoTransaction());
	TestEqual(TEXT("The source reads as at the start"), Fixture.Regenerate(), ShapeSnippet);
	TestTrue(TEXT("Redoes the insertion"), GEditor->RedoTransaction());
	const FString SourceAfterRedo = Fixture.Regenerate();
	TestEqual(TEXT("The redo writes what the edit wrote"), SourceAfterRedo, SourceAfterEdit);
	ResetUndoBuffer();
	TestTrue(TEXT("The source compiles as redone"), Fixture.Scope.RecompileWithTexts(SourceAfterRedo));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionParametricArchetypeUndoTest, "System.VerseCodeModel.Transaction.ParametricArchetypeUndo", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionParametricArchetypeUndoTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TEXT(R"(
txn_param_host<public> := class:
    Tree<public>():txn_param_node =
        Blend := txn_param_blend:
            Alpha := txn_param_constant(float){Value := 0.5}
        Blend
)"), { FString(TEXT(R"(
txn_param_node<public> := class<abstract><computes>{}

txn_param_bindable<public>(t:type) := class<abstract><computes>{}

txn_param_constant<public>(t:type) := class<computes>(txn_param_bindable(t)):
    Value<public>:t

txn_param_blend<public> := class<computes>(txn_param_node):
    Alpha<public>:txn_param_bindable(float) = txn_param_constant(float){Value := 0.0}
)")) });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(CodeModel);
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("txn_param_host"));
	if (!TestTrue(TEXT("txn_param_host.Tree is there"), Class.IsValid() && Class->GetFunction(TEXT("Tree")).IsValid()))
	{
		return false;
	}

	// Trap: Tree is looked up on every call, as an undo or a redo makes the class's functions anew.
	const auto CheckAlpha = [this, &Class](const TCHAR* When, double ExpectedValue)
	{
		const TSharedPtr<FVerseCodeModelFunction> CurrentTree = Class->GetMutableFunction(TEXT("Tree")).Pin();
		const TSharedPtr<FVerseCodeModelBlockExpr> Body = CurrentTree.IsValid() ? CurrentTree->GetMutableBody().Pin() : nullptr;
		FVerseCodeModelDefinitionExpr* Blend = Body.IsValid() ? CastNode<FVerseCodeModelDefinitionExpr>(Body->GetMutableStatement(0).Pin().Get()) : nullptr;
		FVerseCodeModelArchetypeExpr* BlendArchetype = Blend != nullptr ? CastNode<FVerseCodeModelArchetypeExpr>(Blend->GetMutableValue().Pin().Get()) : nullptr;
		FVerseCodeModelArchetypeExpr* Alpha = BlendArchetype != nullptr ? CastNode<FVerseCodeModelArchetypeExpr>(BlendArchetype->FindMutableArgument(TEXT("Alpha")).Pin().Get()) : nullptr;
		if (!TestNotNull(*FString::Printf(TEXT("%s, Alpha is an archetype"), When), Alpha))
		{
			return static_cast<FVerseCodeModelFloatValue*>(nullptr);
		}
		TestEqual(*FString::Printf(TEXT("%s, Alpha keeps its type argument"), When), Alpha->GetTypeText(), FString(TEXT("txn_param_constant(float)")));
		FVerseCodeModelLiteralExpr* Literal = CastNode<FVerseCodeModelLiteralExpr>(Alpha->FindMutableArgument(TEXT("Value")).Pin().Get());
		FVerseCodeModelFloatValue* Value = Literal != nullptr ? CastNode<FVerseCodeModelFloatValue>(Literal->GetMutableValue().Pin().Get()) : nullptr;
		if (TestNotNull(*FString::Printf(TEXT("%s, Alpha's value is a float"), When), Value))
		{
			TestEqual(*FString::Printf(TEXT("%s, Alpha's value"), When), Value->GetValue(), ExpectedValue);
		}
		return Value;
	};

	FVerseCodeModelFloatValue* Value = CheckAlpha(TEXT("At the start"), 0.5);
	if (Value == nullptr)
	{
		return false;
	}
	const FString SourceAtStart = RegenerateClassSourceText(CodeModel, *Class);
	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Set Alpha")));
		TestTrue(TEXT("Alpha is set"), Value->SetValue(0.75).bOk);
	}
	const FString SourceAfterSet = RegenerateClassSourceText(CodeModel, *Class);
	TestNotEqual(TEXT("The source changed"), SourceAfterSet, SourceAtStart);

	TestTrue(TEXT("Undoes the set"), GEditor->UndoTransaction());
	TestEqual(TEXT("The source reads as at the start"), RegenerateClassSourceText(CodeModel, *Class), SourceAtStart);
	CheckAlpha(TEXT("After the undo"), 0.5);

	TestTrue(TEXT("Redoes the set"), GEditor->RedoTransaction());
	TestEqual(TEXT("The source reads as after the set"), RegenerateClassSourceText(CodeModel, *Class), SourceAfterSet);
	CheckAlpha(TEXT("After the redo"), 0.75);

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionBlockClausesTest, "System.VerseCodeModel.Transaction.BlockClauses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionBlockClausesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TEXT(
		"txn_blocks_host<public> := class:\n"
		"    var A<public>:int = 0\n"
		"    block:\n"
		"        set A = 1\n"
		"    var B<public>:int = 0\n"
		"    block:\n"
		"        set B = A + 2\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(CodeModel);
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_blocks_host"))).Pin();
	if (!TestNotNull(TEXT("The class resolves"), Class.Get()) || !TestEqual(TEXT("It has two block clauses"), Class->GetBlockClauses().Num(), 2))
	{
		return false;
	}

	const auto Bodies = [&Class]()
	{
		TArray<FString> Result;
		for (const TSharedRef<const FVerseCodeModelBlockClause>& BlockClause : Class->GetBlockClauses())
		{
			Result.Add(BlockClause->GetBodyText().Replace(TEXT(" "), TEXT("")).Replace(TEXT("\n"), TEXT(";")));
		}
		return Result;
	};

	// Trap: looked up on every use, as an undo or a redo makes the class's block clauses anew.
	const auto FindSecond = [&Class]()
	{
		return Class->GetMutableBlockClauses()[1];
	};

	const TArray<FString> BodiesAtStart = Bodies();
	const FString SourceAtStart = RegenerateClassSourceText(CodeModel, *Class);

	TSharedPtr<FVerseCodeModelBlockClause> Added;
	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Edit block clauses")));
		Added = Class->AddBlockClause(TEXT("set A = 30"), 1).Pin();
		TestTrue(TEXT("Adds a block clause, moves one and removes one"), Added.IsValid() && Class->MoveBlockClause(2, 0).bOk && Class->RemoveBlockClause(2).bOk);
	}
	const TArray<FString> BodiesAfterEdit = Bodies();
	const FString SourceAfterEdit = RegenerateClassSourceText(CodeModel, *Class);
	TestTrue(TEXT("The edit shows in the class"), BodiesAfterEdit == TArray<FString>({ TEXT("setB=A+2"), TEXT("setA=1") }) && Class->IsModified());

	TestTrue(TEXT("Undoes the block clause edits"), GEditor->UndoTransaction());
	TestTrue(TEXT("The block clauses are back with their bodies, in the source's order"), Bodies() == BodiesAtStart);
	TestTrue(TEXT("Each held by the class again"), Class->GetBlockClauses()[0]->GetParentNode() == Class.Get() && Class->GetBlockClauses()[1]->GetParentNode() == Class.Get());
	TestTrue(TEXT("The clause the edit added is no longer held"), Added.IsValid() && Added->GetParentNode() == nullptr);
	TestFalse(TEXT("The class is not modified after the undo"), Class->IsModified());
	TestEqual(TEXT("The source reads as at the start"), RegenerateClassSourceText(CodeModel, *Class), SourceAtStart);

	TestTrue(TEXT("Redoes the block clause edits"), GEditor->RedoTransaction());
	TestTrue(TEXT("The edited list is back"), Bodies() == BodiesAfterEdit);
	TestEqual(TEXT("The source reads as after the edit"), RegenerateClassSourceText(CodeModel, *Class), SourceAfterEdit);
	TestTrue(TEXT("Undoes them again"), GEditor->UndoTransaction());
	TestTrue(TEXT("The source's list once more"), Bodies() == BodiesAtStart && !Class->IsModified());

	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Set block clause body")));
		TestTrue(TEXT("Sets a body"), FindSecond()->SetBodyText(TEXT("set B = 9")));
	}
	TestTrue(TEXT("The body is set"), Bodies()[1] == TEXT("setB=9") && FindSecond()->GetWriteIntent() == EVerseCodeModelWriteIntent::Rewrite);
	TestTrue(TEXT("Undoes the body"), GEditor->UndoTransaction());
	TestTrue(TEXT("The body and the intent are the source's again"), Bodies() == BodiesAtStart && FindSecond()->GetWriteIntent() == EVerseCodeModelWriteIntent::Keep);
	TestTrue(TEXT("Redoes the body"), GEditor->RedoTransaction());
	TestTrue(TEXT("The body is set again"), Bodies()[1] == TEXT("setB=9"));
	TestTrue(TEXT("Undoes the body again"), GEditor->UndoTransaction());

	TSharedPtr<FVerseCodeModelBlockExpr> Body = FindSecond()->GetMutableBody().Pin();
	const TSharedPtr<FVerseCodeModelExpr> Statement = FindSecond()->ParseExpr(TEXT("set A = B"));
	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Insert statement")));
		TestTrue(TEXT("Inserts a statement into the block clause"), Body.IsValid() && Statement.IsValid() && Body->InsertStatement(1, Statement.ToSharedRef()));
	}
	TestTrue(TEXT("The body text carries the statement"), Bodies()[1] == TEXT("setB=A+2;setA=B"));
	Body.Reset();
	TestTrue(TEXT("Undoes the insertion"), GEditor->UndoTransaction());
	TestTrue(TEXT("The body reads as at the start"), Bodies() == BodiesAtStart);
	TestFalse(TEXT("A node of the stale tree has no path"), Statement.IsValid() && Statement->GetNodePath().IsSet());
	const TSharedPtr<const FVerseCodeModelBlockExpr> Undone = FindSecond()->GetBody().Pin();
	TestTrue(TEXT("The tree reads the restored text"), Undone.IsValid() && Undone->GetStatements().Num() == 1);
	TestTrue(TEXT("Redoes the insertion"), GEditor->RedoTransaction());
	const TSharedPtr<const FVerseCodeModelBlockExpr> Redone = FindSecond()->GetBody().Pin();
	TestTrue(TEXT("The tree reads the redone text"), Redone.IsValid() && Redone->GetStatements().Num() == 2);

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionClassEffectsTest, "System.VerseCodeModel.Transaction.ClassEffects", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionClassEffectsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TEXT(
		"txn_effects_host<public> := class<transacts>:\n"
		"    Value<public>:int = 1\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(CodeModel);
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_effects_host"))).Pin();
	if (!TestNotNull(TEXT("The class resolves"), Class.Get()))
	{
		return false;
	}

	const FVerseCodeModelEffectSet AtStart({ EVerseCodeModelEffect::Transacts });
	const FVerseCodeModelEffectSet Edited({ EVerseCodeModelEffect::Reads, EVerseCodeModelEffect::Writes });
	const FString SourceAtStart = RegenerateClassSourceText(CodeModel, *Class);
	{
		FVerseEditScope Transaction(Transactions, Class->GetVersePath(), FText::FromString(TEXT("Set class effects")));
		TestTrue(TEXT("Sets the effects"), Class->SetEffects(Edited).bOk);
	}
	const FString SourceAfterEdit = RegenerateClassSourceText(CodeModel, *Class);
	TestTrue(TEXT("The source states the effects set"), SourceAfterEdit.Contains(TEXT("class<reads><writes>")) && Class->IsModified());

	TestTrue(TEXT("Undoes the effects"), GEditor->UndoTransaction());
	TestTrue(TEXT("The class states what the source does again, unmodified"), Class->GetEffects() == AtStart && !Class->IsModified());
	TestEqual(TEXT("The source reads as at the start"), RegenerateClassSourceText(CodeModel, *Class), SourceAtStart);

	TestTrue(TEXT("Redoes the effects"), GEditor->RedoTransaction());
	TestTrue(TEXT("The class states the effects set again"), Class->GetEffects() == Edited && Class->IsModified());
	TestEqual(TEXT("The source reads as after the edit"), RegenerateClassSourceText(CodeModel, *Class), SourceAfterEdit);

	ResetUndoBuffer();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelTransactionRenameUsesTest, "System.VerseCodeModel.Transaction.RenameUses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelTransactionRenameUsesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Transactions::Tests;

	ResetUndoBuffer();
	const FVerseCodeModelTestScope Scope(TEXT(
		"txn_uses_base<public> := class:\n"
		"    var Count<public>:int = 0\n"
		"    block:\n"
		"        set Count = 1\n"
		"\n"
		"txn_uses_child<public> := class(txn_uses_base):\n"
		"    Report<public>():int=\n"
		"        Count + 1\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions = MakeTestTransactions(CodeModel);
	const TSharedPtr<FVerseCodeModelClass> Base = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_uses_base"))).Pin();
	if (!TestNotNull(TEXT("The class resolves"), Base.Get()))
	{
		return false;
	}

	// The subclass is not held yet: the rename opens it, and the undo has to put it back as well.
	const FString SourceAtStart = RegenerateClassSourceText(CodeModel, *Base);
	{
		FVerseEditScope Transaction(Transactions, Base->GetVersePath(), FText::FromString(TEXT("Rename field")));
		TestTrue(TEXT("Renames the field"), Base->RenameField(TEXT("Count"), TEXT("Total")).bOk);
	}

	const TSharedPtr<FVerseCodeModelClass> Child = CodeModel.Held().FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("txn_uses_child"))).Pin();
	if (!TestTrue(TEXT("The rename opened the subclass that uses the field"), Child.IsValid() && Child->GetFunction(TEXT("Report")).IsValid()))
	{
		return false;
	}

	// Trap: Report is looked up on every call, as an undo or a redo makes the class's functions anew.
	const auto ReadReportBody = [&Child]()
	{
		const TSharedPtr<const FVerseCodeModelFunction> Report = Child->GetFunction(TEXT("Report")).Pin();
		return Report.IsValid() ? Report->GetBodyText() : FString();
	};

	const FString SourceAfterRename = RegenerateClassSourceText(CodeModel, *Base);
	TestTrue(TEXT("The subclass's body and the block clause spell the new name"), ReadReportBody().Contains(TEXT("Total + 1")) && Base->GetBlockClauses()[0]->GetBodyText().Contains(TEXT("set Total = 1")));
	TestTrue(TEXT("The subclass is modified"), Child->IsModified());

	TestTrue(TEXT("Undoes the rename"), GEditor->UndoTransaction());
	TestTrue(TEXT("The subclass's body and the block clause spell the old name again"),
		ReadReportBody().Contains(TEXT("Count + 1")) && Base->GetBlockClauses()[0]->GetBodyText().Contains(TEXT("set Count = 1")));
	TestFalse(TEXT("Neither class is modified after the undo"), Base->IsModified() || Child->IsModified());
	TestEqual(TEXT("The source reads as at the start"), RegenerateClassSourceText(CodeModel, *Base), SourceAtStart);

	TestTrue(TEXT("Redoes the rename"), GEditor->RedoTransaction());
	TestTrue(TEXT("The new name is back in both"), ReadReportBody().Contains(TEXT("Total + 1")) && Base->GetBlockClauses()[0]->GetBodyText().Contains(TEXT("set Total = 1")) && Child->IsModified());
	TestEqual(TEXT("The source reads as after the rename"), RegenerateClassSourceText(CodeModel, *Base), SourceAfterRename);

	ResetUndoBuffer();
	return true;
}

#endif // WITH_AUTOMATION_TESTS
