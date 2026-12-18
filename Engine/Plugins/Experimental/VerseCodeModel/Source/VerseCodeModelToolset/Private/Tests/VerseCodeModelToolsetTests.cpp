// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Blueprint/ScriptExceptionCapture.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/IDelegateInstance.h"
#include "HAL/FileManager.h"
#include "Interfaces/IPluginManager.h"
#include "Misc/Char.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelClass.h"
#include "PluginDescriptor.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Types/VerseCodeModelPath.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetTypes.h"
#include "VerseCodeModelToolsTarget.h"
#include "VerseCodeModelToolsetEditorTestFile.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseCodeModelTransactionSubsystem.h"

namespace UE::VerseCodeModel::Toolset::Tests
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

/** A class path no earlier run has used: added classes stay in the editor's code model for the whole session. */
static FString MakeUniqueClassPath()
{
	return FString::Printf(TEXT("%s/vcm_toolset_%s"), *ContentModulePath(), *FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower());
}

/**
 * The errors the tools raise during Call, one per line; empty when none.
 *
 * RaiseScriptError reports nothing outside a script frame. A call through Python or the agent always runs
 * in one, a direct C++ call does not, so the call is made inside one.
 */
static FString CaptureRaisedErrors(TFunction<void()>&& Call)
{
	FScopedScriptExceptionCapture Capture;
	FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(Call));
	return Capture.GetCapturedMessage();
}

/**
 * A tool's refusal inside CaptureRaisedErrors is also logged, as a LogScript warning whose stack names the capture
 * scope. The captured text is what the tests check, so that line is not a warning about the test itself.
 */
static void IgnoreCapturedScriptErrors(FAutomationTestBase& Test)
{
	Test.AddExpectedMessagePlain(TEXT("ScriptExceptionCaptureScope"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, -1);
}

static FString StripWhitespace(const FString& Text)
{
	FString Result;
	Result.Reserve(Text.Len());
	for (const TCHAR Char : Text)
	{
		if (!FChar::IsWhitespace(Char))
		{
			Result.AppendChar(Char);
		}
	}

	return Result;
}

static const FVerseCodeModelFieldInfo* FindFieldInfo(const TArray<FVerseCodeModelFieldInfo>& Fields, const TCHAR* Name)
{
	return Fields.FindByPredicate([Name](const FVerseCodeModelFieldInfo& Field)
		{
			return Field.Name == Name;
		});
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetLifecycleTest, "System.VerseCodeModelToolset.Lifecycle", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetLifecycleTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	if (!TestTrue(TEXT("A program is available"), UVerseCodeModelTools::IsProgramAvailable()))
	{
		return false;
	}

	const FString ClassPath = MakeUniqueClassPath();
	const FString Errors = CaptureRaisedErrors([this, &ClassPath]()
	{
		UVerseCodeModelTools::AddClass(ClassPath);

		const FVerseCodeModelClassInfo Info = UVerseCodeModelTools::GetClassInfo(ClassPath);
		TestEqual(TEXT("Verse path"), Info.VersePath, ClassPath);
		TestTrue(TEXT("Kind is class"), Info.Kind == EVerseCodeModelClassKind::Class);
		TestTrue(TEXT("An unsaved class is modified"), Info.bIsModified);
		TestTrue(TEXT("No supertypes"), Info.Supertypes.IsEmpty());
		TestFalse(TEXT("The module's built classes are listed"), UVerseCodeModelTools::ListClasses(ContentModulePath()).IsEmpty());

		TestEqual(TEXT("Count added"), FString::Join(UVerseCodeModelTools::AddFields(ClassPath, TEXT("Count<public>:int = 3")), TEXT(",")), FString(TEXT("Count")));
		TestEqual(TEXT("Label added"), FString::Join(UVerseCodeModelTools::AddFields(ClassPath, TEXT("Label<public>:string = \"hi\"")), TEXT(",")), FString(TEXT("Label")));

		TArray<FVerseCodeModelFieldInfo> Fields = UVerseCodeModelTools::GetFields(ClassPath);
		const FVerseCodeModelFieldInfo* Count = FindFieldInfo(Fields, TEXT("Count"));
		const FVerseCodeModelFieldInfo* Label = FindFieldInfo(Fields, TEXT("Label"));
		if (!TestNotNull(TEXT("Count is reported"), Count) || !TestNotNull(TEXT("Label is reported"), Label))
		{
			return;
		}

		TestEqual(TEXT("Count type"), Count->DeclaredTypeText, FString(TEXT("int")));
		TestEqual(TEXT("Count value"), Count->ValueText, FString(TEXT("3")));
		TestTrue(TEXT("Count is public"), Count->Access == EVerseCodeModelAccess::Public);
		TestTrue(TEXT("Count is a value"), Count->Storage == EVerseCodeModelFieldStorage::Value);
		TestFalse(TEXT("Count is not inherited"), Count->bIsInherited);
		TestEqual(TEXT("Label type"), Label->DeclaredTypeText, FString(TEXT("string")));
		TestEqual(TEXT("Label value"), Label->ValueText, FString(TEXT("\"hi\"")));

		UVerseCodeModelTools::SetValue(ClassPath, TEXT("Count"), TEXT("7"));
		UVerseCodeModelTools::SetValue(ClassPath, TEXT("Label"), TEXT("\"yo\""));
		TestEqual(TEXT("Count reads back"), UVerseCodeModelTools::GetValueText(ClassPath, TEXT("Count")), FString(TEXT("7")));
		TestEqual(TEXT("Label reads back"), UVerseCodeModelTools::GetValueText(ClassPath, TEXT("Label")), FString(TEXT("\"yo\"")));
		TestTrue(TEXT("The declaration carries the new value"),
			StripWhitespace(UVerseCodeModelTools::GetFieldText(ClassPath, TEXT("Count"))).Contains(TEXT("Count<public>:int=7")));

		const FVerseCodeModelValueInfo CountValue = UVerseCodeModelTools::GetValueInfo(ClassPath, TEXT("Count"));
		TestTrue(TEXT("Count is an int"), CountValue.Kind == EVerseCodeModelNodeKind::Int);
		TestEqual(TEXT("Count value info type"), CountValue.DeclaredTypeText, FString(TEXT("int")));
		TestEqual(TEXT("Count value info text"), CountValue.ValueText, FString(TEXT("7")));
		TestTrue(TEXT("A literal has no elements"), CountValue.ElementNames.IsEmpty());
		TestTrue(TEXT("A written value is modified"), CountValue.bIsModified);

		UVerseCodeModelTools::RenameField(ClassPath, TEXT("Count"), TEXT("Total"));
		UVerseCodeModelTools::SetFieldAccess(ClassPath, TEXT("Total"), EVerseCodeModelAccess::Private);
		UVerseCodeModelTools::SetFieldStorage(ClassPath, TEXT("Total"), EVerseCodeModelFieldStorage::Var);
		UVerseCodeModelTools::RemoveField(ClassPath, TEXT("Label"));

		Fields = UVerseCodeModelTools::GetFields(ClassPath);
		const FVerseCodeModelFieldInfo* Total = FindFieldInfo(Fields, TEXT("Total"));
		if (!TestNotNull(TEXT("Total is reported"), Total))
		{
			return;
		}

		TestEqual(TEXT("One member left"), Fields.Num(), 1);
		TestTrue(TEXT("Total is private"), Total->Access == EVerseCodeModelAccess::Private);
		TestTrue(TEXT("Total is a var"), Total->Storage == EVerseCodeModelFieldStorage::Var);
		TestTrue(TEXT("The preview declares Total"),
			StripWhitespace(UVerseCodeModelTools::PreviewClassSource(ClassPath)).Contains(TEXT("varTotal<private>:int=7")));
	});

	TestEqual(TEXT("Nothing was raised"), Errors, FString());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetClassRoundTripTest, "System.VerseCodeModelToolset.ClassRoundTrip", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetClassRoundTripTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	const FString Errors = CaptureRaisedErrors([this]()
	{
		const FString SourcePath = MakeUniqueClassPath();
		UVerseCodeModelTools::AddClass(SourcePath);
		UVerseCodeModelTools::AddFields(SourcePath, TEXT("Count<public>:int = 3\n"));

		const FString ClassText = UVerseCodeModelTools::GetClassText(SourcePath);
		if (!TestFalse(TEXT("The class exports"), ClassText.IsEmpty()))
		{
			return;
		}

		const FString CopyPath = MakeUniqueClassPath();
		UVerseCodeModelTools::ImportClass(ClassText, CopyPath);

		const TArray<FVerseCodeModelFieldInfo> Fields = UVerseCodeModelTools::GetFields(CopyPath);
		const FVerseCodeModelFieldInfo* Count = FindFieldInfo(Fields, TEXT("Count"));
		if (!TestNotNull(TEXT("The copy has Count"), Count))
		{
			return;
		}

		TestEqual(TEXT("One member"), Fields.Num(), 1);
		TestEqual(TEXT("Count value"), Count->ValueText, FString(TEXT("3")));
	});

	TestEqual(TEXT("Nothing was raised"), Errors, FString());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetBlockClausesTest, "System.VerseCodeModelToolset.BlockClauses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetBlockClausesTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	const FString Errors = CaptureRaisedErrors([this]()
	{
		const FString ClassPath = MakeUniqueClassPath();
		UVerseCodeModelTools::ImportClass(TEXT(
			"src<public> := class:\n"
			"    var Step1<public>:int = 0\n"
			"    block:\n"
			"        set Step1 = 10\n"
			"    var Step2<public>:int = 0\n"
			"    block:\n"
			"        set Step2 = Step1 + 5\n"
			"        set Step1 = Step2 * 2\n"), ClassPath);

		const TArray<FVerseCodeModelBlockClauseInfo> BlockClauses = UVerseCodeModelTools::GetBlockClauses(ClassPath);
		if (!TestEqual(TEXT("Both block clauses are listed"), BlockClauses.Num(), 2))
		{
			return;
		}

		TestEqual(TEXT("The first is at position 0"), BlockClauses[0].Index, 0);
		TestEqual(TEXT("The first's path"), BlockClauses[0].Path, FString(TEXT("block[0]")));
		TestEqual(TEXT("The first's body"), StripWhitespace(BlockClauses[0].BodyText), FString(TEXT("setStep1=10")));
		TestEqual(TEXT("The second is at position 1"), BlockClauses[1].Index, 1);
		TestEqual(TEXT("The second's path"), BlockClauses[1].Path, FString(TEXT("block[1]")));
		TestEqual(TEXT("The second's body, both statements"), StripWhitespace(BlockClauses[1].BodyText), FString(TEXT("setStep2=Step1+5setStep1=Step2*2")));

		const FString Declaration = StripWhitespace(UVerseCodeModelTools::GetClassDeclarationText(ClassPath));
		TestTrue(TEXT("The declaration text spells both block clauses"), Declaration.Contains(TEXT("block:setStep1=10")) && Declaration.Contains(TEXT("block:setStep2=Step1+5setStep1=Step2*2")));
		TestTrue(TEXT("The preview spells both block clauses"), StripWhitespace(UVerseCodeModelTools::PreviewClassSource(ClassPath)).Contains(TEXT("block:setStep1=10block:setStep2=Step1+5")));

		const FString EmptyPath = MakeUniqueClassPath();
		UVerseCodeModelTools::AddClass(EmptyPath);
		TestTrue(TEXT("A class with no block clause lists none"), UVerseCodeModelTools::GetBlockClauses(EmptyPath).IsEmpty());
	});

	TestEqual(TEXT("Nothing was raised"), Errors, FString());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetBlockClauseEditsTest, "System.VerseCodeModelToolset.BlockClauseEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetBlockClauseEditsTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	const FString ClassPath = MakeUniqueClassPath();
	const auto Bodies = [&ClassPath]()
	{
		TArray<FString> Result;
		for (const FVerseCodeModelBlockClauseInfo& Info : UVerseCodeModelTools::GetBlockClauses(ClassPath))
		{
			Result.Add(StripWhitespace(Info.BodyText));
		}
		return FString::Join(Result, TEXT("|"));
	};

	const FString Errors = CaptureRaisedErrors([this, &ClassPath, &Bodies]()
	{
		UVerseCodeModelTools::AddClass(ClassPath);
		UVerseCodeModelTools::AddFields(ClassPath, TEXT("var A<public>:int = 0"));

		TestEqual(TEXT("The first block clause's path"), UVerseCodeModelTools::AddBlockClause(ClassPath, TEXT("set A = 1")), FString(TEXT("block[0]")));
		TestEqual(TEXT("One added last"), UVerseCodeModelTools::AddBlockClause(ClassPath, TEXT("set A = 3")), FString(TEXT("block[1]")));
		TestEqual(TEXT("One added between them"), UVerseCodeModelTools::AddBlockClause(ClassPath, TEXT("set A = 2"), 1), FString(TEXT("block[1]")));
		TestEqual(TEXT("Listed in the order they run"), Bodies(), FString(TEXT("setA=1|setA=2|setA=3")));

		UVerseCodeModelTools::MoveBlockClause(ClassPath, 2, 0);
		TestEqual(TEXT("The last moved to the front"), Bodies(), FString(TEXT("setA=3|setA=1|setA=2")));

		UVerseCodeModelTools::SetBlockClauseBody(ClassPath, 1, TEXT("set A = 10\nset A = A + 1"));
		TestEqual(TEXT("A body set"), Bodies(), FString(TEXT("setA=3|setA=10setA=A+1|setA=2")));

		UVerseCodeModelTools::RemoveBlockClause(ClassPath, 2);
		TestEqual(TEXT("The last removed"), Bodies(), FString(TEXT("setA=3|setA=10setA=A+1")));

		const TArray<FVerseCodeModelExprInfo> Rows = UVerseCodeModelTools::GetBlockClauseBody(ClassPath, 1);
		TestTrue(TEXT("The body tree's first row is the block, at the clause's path"), Rows.Num() > 2 && Rows[0].Kind == EVerseCodeModelNodeKind::Block && Rows[0].Path == TEXT("block[1]"));
		TestTrue(TEXT("A statement's row gives the path the statement tools take"), Rows.ContainsByPredicate([](const FVerseCodeModelExprInfo& Row) { return Row.Path == TEXT("block[1].1") && Row.Kind == EVerseCodeModelNodeKind::Assignment; }));

		UVerseCodeModelTools::InsertStatement(ClassPath, TEXT("block[1]"), -1, TEXT("set A = A * 2"));
		TestEqual(TEXT("A statement appended to a block clause"), Bodies(), FString(TEXT("setA=3|setA=10setA=A+1setA=A*2")));
		UVerseCodeModelTools::InsertStatement(ClassPath, TEXT("block[0]"), 0, TEXT("set A = 0"));
		TestEqual(TEXT("A statement inserted first in another"), Bodies(), FString(TEXT("setA=0setA=3|setA=10setA=A+1setA=A*2")));
		UVerseCodeModelTools::RemoveStatement(ClassPath, TEXT("block[1].1"));
		TestEqual(TEXT("A statement removed from a block clause"), Bodies(), FString(TEXT("setA=0setA=3|setA=10setA=A*2")));
		UVerseCodeModelTools::ReplaceExpr(ClassPath, TEXT("block[1].0"), TEXT("set A = 20"));
		TestEqual(TEXT("A statement of a block clause replaced"), Bodies(), FString(TEXT("setA=0setA=3|setA=20setA=A*2")));
		UVerseCodeModelTools::SetStatementComment(ClassPath, TEXT("block[1].1"), TEXT("doubled"));
		TestTrue(TEXT("A comment set above a statement of a block clause"), UVerseCodeModelTools::GetBlockClauses(ClassPath)[1].BodyText.Contains(TEXT("# doubled")));

		const FString Preview = StripWhitespace(UVerseCodeModelTools::PreviewClassSource(ClassPath));
		TestTrue(TEXT("The preview writes the block clauses as edited, in order"), Preview.Contains(TEXT("block:setA=0setA=3block:setA=20#doubledsetA=A*2")));
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	const FString InterfacePath = MakeUniqueClassPath();
	const FString Refusals = CaptureRaisedErrors([&ClassPath, &InterfacePath]()
	{
		UVerseCodeModelTools::ImportClass(TEXT("src<public> := interface:\n    Label<public>:string = \"x\"\n"), InterfacePath);
		UVerseCodeModelTools::AddBlockClause(InterfacePath, TEXT("set A = 1"));
		UVerseCodeModelTools::RemoveBlockClause(ClassPath, 7);
		UVerseCodeModelTools::SetBlockClauseBody(ClassPath, 0, TEXT("set A = ("));
		UVerseCodeModelTools::ReplaceExpr(ClassPath, TEXT("block[0]"), TEXT("set A = 1"));
	});
	TestTrue(TEXT("An interface refuses a block clause, with the reason"), Refusals.Contains(TEXT("is an interface, and only a class may hold a block clause")));
	TestTrue(TEXT("Removing where there is none is refused, with the reason"), Refusals.Contains(TEXT("has no block clause at 7")));
	TestTrue(TEXT("A body that does not parse is refused"), Refusals.Contains(TEXT("Cannot set the body of the block clause at")));
	TestTrue(TEXT("A whole block clause body is not replaced as an expression"), Refusals.Contains(TEXT("SetBlockClauseBody replaces one")));
	TestEqual(TEXT("The refusals left the block clauses as they were"), Bodies(), FString(TEXT("setA=0setA=3|setA=20#doubledsetA=A*2")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetClassEffectsTest, "System.VerseCodeModelToolset.ClassEffects", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetClassEffectsTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	const FString ClassPath = MakeUniqueClassPath();
	const FString Errors = CaptureRaisedErrors([this, &ClassPath]()
	{
		UVerseCodeModelTools::AddClass(ClassPath);
		TestTrue(TEXT("A new class states no effect"), UVerseCodeModelTools::GetClassInfo(ClassPath).Effects.IsEmpty());

		UVerseCodeModelTools::SetClassEffects(ClassPath, { EVerseCodeModelEffect::Writes, EVerseCodeModelEffect::Reads });
		TestEqual(TEXT("The class info lists the effects set, in enumerator order"), UVerseCodeModelTools::GetClassInfo(ClassPath).Effects, TArray<EVerseCodeModelEffect>({ EVerseCodeModelEffect::Reads, EVerseCodeModelEffect::Writes }));
		TestTrue(TEXT("The preview states them"), StripWhitespace(UVerseCodeModelTools::PreviewClassSource(ClassPath)).Contains(TEXT(":=class<reads><writes>")));
		TestTrue(TEXT("The declaration text states them"), StripWhitespace(UVerseCodeModelTools::GetClassDeclarationText(ClassPath)).Contains(TEXT(":=class<reads><writes>")));

		UVerseCodeModelTools::SetClassEffects(ClassPath, { EVerseCodeModelEffect::Transacts });
		TestEqual(TEXT("The effects are replaced"), UVerseCodeModelTools::GetClassInfo(ClassPath).Effects, TArray<EVerseCodeModelEffect>({ EVerseCodeModelEffect::Transacts }));

		const FString CopyPath = MakeUniqueClassPath();
		UVerseCodeModelTools::ImportClass(UVerseCodeModelTools::GetClassText(ClassPath), CopyPath);
		TestEqual(TEXT("A class imported from the text states the same effect"), UVerseCodeModelTools::GetClassInfo(CopyPath).Effects, TArray<EVerseCodeModelEffect>({ EVerseCodeModelEffect::Transacts }));

		UVerseCodeModelTools::SetClassEffects(ClassPath, {});
		TestTrue(TEXT("An empty list takes the effects off"), UVerseCodeModelTools::GetClassInfo(ClassPath).Effects.IsEmpty());

		UVerseCodeModelTools::AddClassEffect(ClassPath, EVerseCodeModelEffect::Predicts);
		UVerseCodeModelTools::AddClassEffect(ClassPath, EVerseCodeModelEffect::Reads);
		TestEqual(TEXT("Effects added one at a time are listed in enumerator order"), UVerseCodeModelTools::GetClassInfo(ClassPath).Effects, TArray<EVerseCodeModelEffect>({ EVerseCodeModelEffect::Reads, EVerseCodeModelEffect::Predicts }));
		TestTrue(TEXT("The preview states them"), StripWhitespace(UVerseCodeModelTools::PreviewClassSource(ClassPath)).Contains(TEXT(":=class<reads><predicts>")));

		UVerseCodeModelTools::RemoveClassEffect(ClassPath, EVerseCodeModelEffect::Reads);
		TestEqual(TEXT("One effect is taken off"), UVerseCodeModelTools::GetClassInfo(ClassPath).Effects, TArray<EVerseCodeModelEffect>({ EVerseCodeModelEffect::Predicts }));
		UVerseCodeModelTools::RemoveClassEffect(ClassPath, EVerseCodeModelEffect::Predicts);
		TestTrue(TEXT("And the other"), UVerseCodeModelTools::GetClassInfo(ClassPath).Effects.IsEmpty());
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	const FString Refusals = CaptureRaisedErrors([&ClassPath]()
	{
		UVerseCodeModelTools::SetClassEffects(ClassPath, { EVerseCodeModelEffect::Decides });
		UVerseCodeModelTools::RemoveClassEffect(ClassPath, EVerseCodeModelEffect::Writes);
		UVerseCodeModelTools::AddClassEffect(ClassPath, EVerseCodeModelEffect::Suspends);
	});
	TestTrue(TEXT("An effect a class may not state is refused, with the reason"), Refusals.Contains(TEXT("<decides> is not allowed on a class")));
	TestTrue(TEXT("Taking off an effect the class does not state is refused, with the reason"), Refusals.Contains(TEXT("has no 'writes' effect")));
	TestTrue(TEXT("Adding an effect a class may not state is refused, with the reason"), Refusals.Contains(TEXT("<suspends> is not allowed on a class")));
	TestTrue(TEXT("The refusal left the class with no effect"), UVerseCodeModelTools::GetClassInfo(ClassPath).Effects.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetRenameUsesTest, "System.VerseCodeModelToolset.RenameUses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetRenameUsesTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	const FString Errors = CaptureRaisedErrors([this]()
	{
		const FString ClassPath = MakeUniqueClassPath();
		UVerseCodeModelTools::AddClass(ClassPath);
		UVerseCodeModelTools::AddFields(ClassPath, TEXT("var Count<public>:int = 0"));
		UVerseCodeModelTools::AddFunction(ClassPath, TEXT("Get<public>():int = Count + 1"));
		UVerseCodeModelTools::AddFunction(ClassPath, TEXT("Twice<public>():int = Get() * 2"));
		UVerseCodeModelTools::AddBlockClause(ClassPath, TEXT("set Count = 5"));

		UVerseCodeModelTools::RenameField(ClassPath, TEXT("Count"), TEXT("Total"));
		const TArray<FVerseCodeModelFunctionInfo> Functions = UVerseCodeModelTools::GetFunctions(ClassPath);
		const FVerseCodeModelFunctionInfo* Get = Functions.FindByPredicate([](const FVerseCodeModelFunctionInfo& Function) { return Function.Name == TEXT("Get"); });
		TestTrue(TEXT("A function body spells the field's new name"), Get != nullptr && StripWhitespace(Get->BodyText) == TEXT("Total+1"));
		TestEqual(TEXT("A block clause spells the field's new name"), StripWhitespace(UVerseCodeModelTools::GetBlockClauses(ClassPath)[0].BodyText), FString(TEXT("setTotal=5")));

		UVerseCodeModelTools::RenameFunction(ClassPath, TEXT("Get"), TEXT("Read"));
		const TArray<FVerseCodeModelFunctionInfo> Renamed = UVerseCodeModelTools::GetFunctions(ClassPath);
		const FVerseCodeModelFunctionInfo* Twice = Renamed.FindByPredicate([](const FVerseCodeModelFunctionInfo& Function) { return Function.Name == TEXT("Twice"); });
		TestTrue(TEXT("A call spells the function's new name"), Twice != nullptr && StripWhitespace(Twice->BodyText) == TEXT("Read()*2"));

		const FString Preview = StripWhitespace(UVerseCodeModelTools::PreviewClassSource(ClassPath));
		TestTrue(TEXT("The preview spells the new names in the declarations and in their uses"),
			Preview.Contains(TEXT("varTotal<public>:int=0")) && Preview.Contains(TEXT("Read<public>():int=Total+1")) && Preview.Contains(TEXT("Read()*2")) && Preview.Contains(TEXT("block:setTotal=5")));
	});

	TestEqual(TEXT("Nothing was raised"), Errors, FString());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetAddClassKindTest, "System.VerseCodeModelToolset.AddClassKind", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetAddClassKindTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	const FString StructPath = MakeUniqueClassPath();
	const FString InterfacePath = MakeUniqueClassPath();
	const FString Errors = CaptureRaisedErrors([&StructPath, &InterfacePath]()
	{
		UVerseCodeModelTools::AddStruct(StructPath);
		UVerseCodeModelTools::AddInterface(InterfacePath);
	});
	if (!TestEqual(TEXT("Nothing was raised"), Errors, FString()))
	{
		return false;
	}

	TestTrue(TEXT("A struct"), UVerseCodeModelTools::GetClassInfo(StructPath).Kind == EVerseCodeModelClassKind::Struct);
	TestTrue(TEXT("An interface"), UVerseCodeModelTools::GetClassInfo(InterfacePath).Kind == EVerseCodeModelClassKind::Interface);
	TestTrue(TEXT("The struct's source declares a struct"), StripWhitespace(UVerseCodeModelTools::PreviewClassSource(StructPath)).Contains(TEXT(":=struct")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetRefusalsTest, "System.VerseCodeModelToolset.Refusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetRefusalsTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	TestTrue(TEXT("A missing class raises"),
		CaptureRaisedErrors([]() { UVerseCodeModelTools::GetClassInfo(TEXT("/vcm_toolset_missing/no_such_class")); })
			.Contains(TEXT("No class at Verse path")));

	const FString ClassPath = MakeUniqueClassPath();
	const FString SetupErrors = CaptureRaisedErrors([&ClassPath]()
	{
		UVerseCodeModelTools::AddClass(ClassPath);
		UVerseCodeModelTools::AddFields(ClassPath, TEXT("Count<public>:int = 3\n"));
	});
	if (!TestEqual(TEXT("The fixture class is set up"), SetupErrors, FString()))
	{
		return false;
	}

	TestTrue(TEXT("A missing value raises"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::SetValue(ClassPath, TEXT("Missing"), TEXT("1")); })
			.Contains(TEXT("declares no value at 'Missing'")));

	TestTrue(TEXT("Text of another type raises"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::SetValue(ClassPath, TEXT("Count"), TEXT("\"x\"")); })
			.Contains(TEXT("Cannot set value at 'Count'")));
	TestEqual(TEXT("A refused value is untouched"), UVerseCodeModelTools::GetValueText(ClassPath, TEXT("Count")), FString(TEXT("3")));

	TestTrue(TEXT("A missing member raises"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::RemoveField(ClassPath, TEXT("Missing")); })
			.Contains(TEXT("Cannot remove member 'Missing'")));

	TArray<FString> Added;
	TestTrue(TEXT("An expression raises"),
		CaptureRaisedErrors([&ClassPath, &Added]() { Added = UVerseCodeModelTools::AddFields(ClassPath, TEXT("42")); })
			.Contains(TEXT("Cannot add members from")));
	TestTrue(TEXT("An expression adds no member"), Added.IsEmpty());
	TestEqual(TEXT("Still one member"), UVerseCodeModelTools::GetFields(ClassPath).Num(), 1);

	TestTrue(TEXT("Text that is not Verse raises"),
		CaptureRaisedErrors([]() { UVerseCodeModelTools::ImportClass(TEXT("{{{"), MakeUniqueClassPath()); })
			.Contains(TEXT("Cannot import class")));

	TestTrue(TEXT("Adding a class twice raises"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::AddClass(ClassPath); })
			.Contains(TEXT("Cannot add class")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetFunctionsTest, "System.VerseCodeModelToolset.Functions", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetFunctionsTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	if (!TestTrue(TEXT("A program is available"), UVerseCodeModelTools::IsProgramAvailable()))
	{
		return false;
	}

	const FString ClassPath = MakeUniqueClassPath();
	const FString Errors = CaptureRaisedErrors([this, &ClassPath]()
	{
		UVerseCodeModelTools::AddClass(ClassPath);
		TestEqual(TEXT("Twice added"), UVerseCodeModelTools::AddFunction(ClassPath, TEXT("Twice<public>(X:int):int = X * 2")), FString(TEXT("Twice")));

		TArray<FVerseCodeModelFunctionInfo> Functions = UVerseCodeModelTools::GetFunctions(ClassPath);
		if (!TestEqual(TEXT("One function"), Functions.Num(), 1))
		{
			return;
		}

		TestEqual(TEXT("Name"), Functions[0].Name, FString(TEXT("Twice")));
		TestEqual(TEXT("Parameters"), Functions[0].ParametersText, FString(TEXT("(X:int)")));
		TestEqual(TEXT("Return type"), Functions[0].ReturnTypeText, FString(TEXT("int")));
		TestTrue(TEXT("Public"), Functions[0].Access == EVerseCodeModelAccess::Public);
		TestTrue(TEXT("Declared here"), Functions[0].Origin == EVerseCodeModelMemberOrigin::Declared);
		TestFalse(TEXT("Not inherited"), Functions[0].bIsInherited);
		TestTrue(TEXT("Unbuilt, so no signature yet"), Functions[0].Signature.IsEmpty());
		TestTrue(TEXT("Modified"), Functions[0].bIsModified);
		TestTrue(TEXT("The declaration reads back"),
			StripWhitespace(UVerseCodeModelTools::GetFunctionText(ClassPath, TEXT("Twice"))).Contains(TEXT("Twice<public>(X:int):int=X*2")));
		TestTrue(TEXT("The parameters text names it too"),
			StripWhitespace(UVerseCodeModelTools::GetFunctionText(ClassPath, TEXT("Twice"), TEXT("(X:int)"))).Contains(TEXT("Twice<public>")));

		UVerseCodeModelTools::RenameFunction(ClassPath, TEXT("Twice"), TEXT("Double"));
		UVerseCodeModelTools::SetFunctionAccess(ClassPath, TEXT("Double"), EVerseCodeModelAccess::Internal);
		UVerseCodeModelTools::ReplaceFunction(ClassPath, TEXT("Double"), TEXT("Double(X:int):int = X + X"));
		TestTrue(TEXT("The new body reads back, with the level set before it restated"),
			StripWhitespace(UVerseCodeModelTools::GetFunctionText(ClassPath, TEXT("Double"))).Contains(TEXT("Double<internal>(X:int):int=X+X")));

		Functions = UVerseCodeModelTools::GetFunctions(ClassPath);
		if (TestEqual(TEXT("Still one function"), Functions.Num(), 1))
		{
			TestEqual(TEXT("Renamed"), Functions[0].Name, FString(TEXT("Double")));
			TestTrue(TEXT("Internal, which the new text left unsaid"), Functions[0].Access == EVerseCodeModelAccess::Internal);
		}

		TestEqual(TEXT("A taken name is suffixed"), UVerseCodeModelTools::AddFunction(ClassPath, TEXT("Double(X:int):int = 0")), FString(TEXT("Double1")));
		UVerseCodeModelTools::RemoveFunction(ClassPath, TEXT("Double1"));
		TestEqual(TEXT("One function again"), UVerseCodeModelTools::GetFunctions(ClassPath).Num(), 1);
		TestTrue(TEXT("The class source carries the function"),
			StripWhitespace(UVerseCodeModelTools::PreviewClassSource(ClassPath)).Contains(TEXT("Double<internal>(X:int):int=X+X")));
	});
	if (!TestEqual(TEXT("No tool raised"), Errors, FString()))
	{
		return false;
	}

	TestTrue(TEXT("A missing function raises"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::RemoveFunction(ClassPath, TEXT("Missing")); })
			.Contains(TEXT("declares no function")));
	TestTrue(TEXT("A wrong signature raises and names the candidates"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::RemoveFunction(ClassPath, TEXT("Double"), TEXT("(X:float)")); })
			.Contains(TEXT("it has (X:int)")));
	TestTrue(TEXT("Another name is refused"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::ReplaceFunction(ClassPath, TEXT("Double"), TEXT("Other(X:int):int = X")); })
			.Contains(TEXT("Cannot replace function")));
	TestTrue(TEXT("An expression is not a function"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::AddFunction(ClassPath, TEXT("42")); })
			.Contains(TEXT("Cannot add a function from")));
	TestTrue(TEXT("Scoped cannot be set from here"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::SetFunctionAccess(ClassPath, TEXT("Double"), EVerseCodeModelAccess::Scoped); })
			.Contains(TEXT("names modules: set it with the scoped access tool")));
	TestTrue(TEXT("A function the class declares cannot be overridden"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::OverrideFunction(ClassPath, TEXT("Double")); })
			.Contains(TEXT("Cannot override function")));
	TestEqual(TEXT("A refused call leaves the function alone"), UVerseCodeModelTools::GetFunctions(ClassPath).Num(), 1);

	const UE::VerseCodeModel::Tests::FVerseCodeModelTestScope Scope(TEXT(R"(
		vcm_toolset_overloads<public> := class:
		    Pick(X:int):int = X
		    Pick(X:float):float = X
		    Keep():int = 0
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	// The tools work on the scope's code model, and record their edits through its transactions, until the test ends.
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions =
		FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get());
	const FScopedVerseCodeModelToolsTarget ToolsTarget(Transactions);

	const FString OverloadsPath = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_overloads")).ToString();
	TArray<FVerseCodeModelFunctionInfo> Picks;
	const FString OverloadErrors = CaptureRaisedErrors([&OverloadsPath, &Picks]()
	{
		for (const FVerseCodeModelFunctionInfo& Function : UVerseCodeModelTools::GetFunctions(OverloadsPath))
		{
			if (Function.Name == TEXT("Pick"))
			{
				Picks.Add(Function);
			}
		}
	});
	if (!TestEqual(TEXT("The built fixture lists"), OverloadErrors, FString()) || !TestEqual(TEXT("Two Picks"), Picks.Num(), 2))
	{
		return false;
	}

	TestFalse(TEXT("Built overloads carry their signatures"), Picks[0].Signature.IsEmpty() || Picks[1].Signature.IsEmpty());
	const FString Ambiguous = CaptureRaisedErrors([&OverloadsPath]() { UVerseCodeModelTools::RemoveFunction(OverloadsPath, TEXT("Pick")); });
	TestTrue(TEXT("An ambiguous name raises and lists both signatures"),
		Ambiguous.Contains(TEXT("no one function 'Pick'")) && Ambiguous.Contains(Picks[0].Signature) && Ambiguous.Contains(Picks[1].Signature));
	TestEqual(TEXT("Nothing was removed"), UVerseCodeModelTools::GetFunctions(OverloadsPath).Num(), 3);

	const FVerseCodeModelFunctionInfo* PickFloat = Picks.FindByPredicate([](const FVerseCodeModelFunctionInfo& Function) { return Function.ParametersText == TEXT("(X:float)"); });
	if (TestNotNull(TEXT("The float overload"), PickFloat))
	{
		FString Text;
		const FString ReadErrors = CaptureRaisedErrors([&OverloadsPath, PickFloat, &Text]() { Text = UVerseCodeModelTools::GetFunctionText(OverloadsPath, TEXT("Pick"), PickFloat->Signature); });
		TestEqual(TEXT("Its signature reads it"), ReadErrors, FString());
		TestTrue(TEXT("And it is the float one"), StripWhitespace(Text).Contains(TEXT("Pick(X:float):float=X")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetFunctionEditsTest, "System.VerseCodeModelToolset.FunctionEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetFunctionEditsTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	const FString ClassPath = MakeUniqueClassPath();
	const auto FindOps = [&ClassPath]() -> FVerseCodeModelFunctionInfo
	{
		const TArray<FVerseCodeModelFunctionInfo> Functions = UVerseCodeModelTools::GetFunctions(ClassPath);
		const FVerseCodeModelFunctionInfo* Ops = Functions.FindByPredicate([](const FVerseCodeModelFunctionInfo& Function) { return Function.Name == TEXT("Ops"); });
		return Ops != nullptr ? *Ops : FVerseCodeModelFunctionInfo();
	};

	const FString Errors = CaptureRaisedErrors([this, &ClassPath, &FindOps]()
	{
		UVerseCodeModelTools::AddClass(ClassPath);
		UVerseCodeModelTools::AddFunction(ClassPath, TEXT("Ops<public>(A:int, ?B:float = 1.5):int =\n    A"));

		UVerseCodeModelTools::AddFunctionParameter(ClassPath, TEXT("Ops"), TEXT("C:string"));
		TestEqual(TEXT("A parameter is appended, the others kept as written"), StripWhitespace(FindOps().ParametersText), FString(TEXT("(A:int,?B:float=1.5,C:string)")));

		UVerseCodeModelTools::SetFunctionParameterType(ClassPath, TEXT("Ops"), 1, TEXT("int"));
		TestEqual(TEXT("Only the type changes; the name, default and ? stay"), StripWhitespace(FindOps().ParametersText), FString(TEXT("(A:int,?B:int=1.5,C:string)")));

		UVerseCodeModelTools::RemoveFunctionParameter(ClassPath, TEXT("Ops"), 0);
		TestEqual(TEXT("The first parameter is gone"), StripWhitespace(FindOps().ParametersText), FString(TEXT("(?B:int=1.5,C:string)")));

		UVerseCodeModelTools::SetFunctionReturnType(ClassPath, TEXT("Ops"), TEXT("[]float"));
		TestEqual(TEXT("The return type changes"), FindOps().ReturnTypeText, FString(TEXT("[]float")));

		UVerseCodeModelTools::SetFunctionBody(ClassPath, TEXT("Ops"), TEXT("Twice := B * 2\narray{}"));
		TestEqual(TEXT("The body is replaced"), StripWhitespace(FindOps().BodyText), FString(TEXT("Twice:=B*2array{}")));
		TestEqual(TEXT("A body edit leaves the parameters"), StripWhitespace(FindOps().ParametersText), FString(TEXT("(?B:int=1.5,C:string)")));

		UVerseCodeModelTools::AddFunction(ClassPath, TEXT("Inline<public>(N:int):int = N"));
		UVerseCodeModelTools::SetFunctionBody(ClassPath, TEXT("Inline"), TEXT("M := N + 1\nM"));
		const TArray<FVerseCodeModelFunctionInfo> AfterInline = UVerseCodeModelTools::GetFunctions(ClassPath);
		const FVerseCodeModelFunctionInfo* Inline = AfterInline.FindByPredicate([](const FVerseCodeModelFunctionInfo& Function) { return Function.Name == TEXT("Inline"); });
		TestTrue(TEXT("An inline body becomes a block"), Inline != nullptr && StripWhitespace(Inline->BodyText) == TEXT("M:=N+1M") && StripWhitespace(Inline->ParametersText) == TEXT("(N:int)"));

		UVerseCodeModelTools::SetFunctionBody(ClassPath, TEXT("Ops"), FString());
		TestEqual(TEXT("An empty body is {}"), StripWhitespace(FindOps().BodyText), FString());
		TestTrue(TEXT("The declaration spells an empty body"), StripWhitespace(UVerseCodeModelTools::GetFunctionText(ClassPath, TEXT("Ops"))).EndsWith(TEXT("={}")));
	});
	TestEqual(TEXT("No tool raised"), Errors, FString());

	TestTrue(TEXT("A name another parameter has is refused"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::AddFunctionParameter(ClassPath, TEXT("Ops"), TEXT("C:int")); }).Contains(TEXT("Cannot add a parameter to")));
	TestTrue(TEXT("Text that is not one parameter is refused"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::AddFunctionParameter(ClassPath, TEXT("Ops"), TEXT("X:int, Y:int")); }).Contains(TEXT("Cannot add a parameter to")));
	TestTrue(TEXT("A missing parameter is refused"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::SetFunctionParameterType(ClassPath, TEXT("Ops"), 7, TEXT("int")); }).Contains(TEXT("Cannot change a parameter type of")));
	TestEqual(TEXT("Refusals leave the parameters"), StripWhitespace(FindOps().ParametersText), FString(TEXT("(?B:int=1.5,C:string)")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetClassAccessTest, "System.VerseCodeModelToolset.ClassAccess", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetClassAccessTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	if (!TestTrue(TEXT("A program is available"), UVerseCodeModelTools::IsProgramAvailable()))
	{
		return false;
	}

	const FString ClassPath = MakeUniqueClassPath();
	const FString Errors = CaptureRaisedErrors([this, &ClassPath]()
	{
		UVerseCodeModelTools::AddClass(ClassPath);
		UVerseCodeModelTools::AddFields(ClassPath, TEXT("Count<public>:int = 3"));

		FVerseCodeModelClassInfo Info = UVerseCodeModelTools::GetClassInfo(ClassPath);
		TestTrue(TEXT("An added class is public"), Info.Access == EVerseCodeModelAccess::Public && Info.bIsAccessExplicit);
		TestFalse(TEXT("An added class states no constructor access"), Info.bIsConstructorAccessExplicit);

		UVerseCodeModelTools::SetClassAccess(ClassPath, EVerseCodeModelAccess::Internal);
		Info = UVerseCodeModelTools::GetClassInfo(ClassPath);
		TestTrue(TEXT("The class access changed"), Info.Access == EVerseCodeModelAccess::Internal);
		TestTrue(TEXT("The regenerated source qualifies the class"), StripWhitespace(UVerseCodeModelTools::PreviewClassSource(ClassPath)).Contains(TEXT("<internal>:=class")));

		UVerseCodeModelTools::SetClassConstructorAccess(ClassPath, EVerseCodeModelAccess::Protected);
		Info = UVerseCodeModelTools::GetClassInfo(ClassPath);
		TestTrue(TEXT("The constructor access is stated"), Info.bIsConstructorAccessExplicit && Info.ConstructorAccess == EVerseCodeModelAccess::Protected);
		TestTrue(TEXT("The regenerated source qualifies the macro"), StripWhitespace(UVerseCodeModelTools::PreviewClassSource(ClassPath)).Contains(TEXT("class<protected>")));

		UVerseCodeModelTools::ClearClassConstructorAccess(ClassPath);
		Info = UVerseCodeModelTools::GetClassInfo(ClassPath);
		TestFalse(TEXT("The constructor access is cleared"), Info.bIsConstructorAccessExplicit);
		TestFalse(TEXT("The regenerated source drops the qualifier"), StripWhitespace(UVerseCodeModelTools::PreviewClassSource(ClassPath)).Contains(TEXT("class<protected>")));

		UVerseCodeModelTools::ChangeFieldType(ClassPath, TEXT("Count"), TEXT("float"));
		const TArray<FVerseCodeModelFieldInfo> Fields = UVerseCodeModelTools::GetFields(ClassPath);
		const FVerseCodeModelFieldInfo* Count = FindFieldInfo(Fields, TEXT("Count"));
		if (TestNotNull(TEXT("Count is still declared"), Count))
		{
			TestEqual(TEXT("Count is a float now"), Count->DeclaredTypeText, FString(TEXT("float")));
			TestEqual(TEXT("Count holds the float default"), Count->ValueText, FString(TEXT("0.0")));
		}

		UVerseCodeModelTools::ChangeFieldType(ClassPath, TEXT("Count"), TEXT("[]int"));
		const TArray<FVerseCodeModelFieldInfo> ArrayFields = UVerseCodeModelTools::GetFields(ClassPath);
		const FVerseCodeModelFieldInfo* CountArray = FindFieldInfo(ArrayFields, TEXT("Count"));
		if (TestNotNull(TEXT("Count is still declared after becoming an array"), CountArray))
		{
			TestEqual(TEXT("Count is an array of int now"), CountArray->DeclaredTypeText, FString(TEXT("[]int")));
		}
		TestTrue(TEXT("The regenerated source declares an empty array"), StripWhitespace(UVerseCodeModelTools::PreviewClassSource(ClassPath)).Contains(TEXT(":[]int=array{}")));

		UVerseCodeModelTools::AddFunction(ClassPath, TEXT("Scale<public>(Factor:float, ?Times:int = 2):void = {}"));
		UVerseCodeModelTools::AddFunction(ClassPath, TEXT("Greet<public>(Who:[](/Verse.org/Simulation:)agent, Name:string):void = {}"));
		const TArray<FVerseCodeModelFunctionInfo> Functions = UVerseCodeModelTools::GetFunctions(ClassPath);
		const FVerseCodeModelFunctionInfo* Scale = Functions.FindByPredicate([](const FVerseCodeModelFunctionInfo& Function) { return Function.Name == TEXT("Scale"); });
		if (TestNotNull(TEXT("The added function is listed"), Scale) && TestEqual(TEXT("Two parameters"), Scale->Parameters.Num(), 2))
		{
			TestTrue(TEXT("A plain parameter"), Scale->Parameters[0].Name == TEXT("Factor") && Scale->Parameters[0].TypeText == TEXT("float"));
			TestEqual(TEXT("Parameter text"), Scale->ParametersText, FString(TEXT("(Factor:float, ?Times:int = 2)")));
			TestEqual(TEXT("A named parameter's name"), Scale->Parameters[1].Name, FString(TEXT("Times")));
			TestEqual(TEXT("A named parameter's type"), Scale->Parameters[1].TypeText, FString(TEXT("int")));
			TestTrue(TEXT("A literal type resolves"), Scale->Parameters[0].TypeKind == EVerseCodeModelTypeKind::Float);
		}
		const FVerseCodeModelFunctionInfo* Greet = Functions.FindByPredicate([](const FVerseCodeModelFunctionInfo& Function) { return Function.Name == TEXT("Greet"); });
		if (TestNotNull(TEXT("The second function is listed"), Greet) && TestEqual(TEXT("Greet has two parameters"), Greet->Parameters.Num(), 2))
		{
			TestTrue(TEXT("An array of a qualified type resolves"), Greet->Parameters[0].TypeKind == EVerseCodeModelTypeKind::Array
				&& Greet->Parameters[0].TypeTerminalKind == EVerseCodeModelTypeKind::Named
				&& Greet->Parameters[0].TypeVersePath == TEXT("/Verse.org/Simulation/agent"));
			TestTrue(TEXT("A string parameter"), Greet->Parameters[1].TypeKind == EVerseCodeModelTypeKind::String);
		}

		UVerseCodeModelTools::AddFunction(ClassPath, TEXT("Echo<public>(Value:int, value:int):int =\n    Copy := Value + 1\n    Make(?Value := Value)\n    Value"));
		UVerseCodeModelTools::RenameFunctionParameter(ClassPath, TEXT("Echo"), 0, TEXT("Amount"));
		const TArray<FVerseCodeModelFunctionInfo> Renamed = UVerseCodeModelTools::GetFunctions(ClassPath);
		const FVerseCodeModelFunctionInfo* Echo = Renamed.FindByPredicate([](const FVerseCodeModelFunctionInfo& Function) { return Function.Name == TEXT("Echo"); });
		if (TestNotNull(TEXT("The renamed function is listed"), Echo))
		{
			TestEqual(TEXT("The parameter is renamed, the one differing in case is not"), StripWhitespace(Echo->ParametersText), FString(TEXT("(Amount:int,value:int)")));
			TestEqual(TEXT("The body's uses follow the rename, a named argument's label does not"), StripWhitespace(Echo->BodyText), FString(TEXT("Copy:=Amount+1Make(?Value:=Amount)Amount")));
		}
		TestTrue(TEXT("An empty array tells what its elements hold"), UVerseCodeModelTools::GetValueInfo(ClassPath, TEXT("Count")).ElementKind == EVerseCodeModelNodeKind::Int);
		TestEqual(TEXT("Adding an element names it"), UVerseCodeModelTools::AddArrayElement(ClassPath, TEXT("Count")), FString(TEXT("Count.0")));
		UVerseCodeModelTools::SetValue(ClassPath, TEXT("Count.0"), TEXT("4"));
		TestEqual(TEXT("A second element follows the first"), UVerseCodeModelTools::AddArrayElement(ClassPath, TEXT("Count")), FString(TEXT("Count.1")));
		TestEqual(TEXT("The array holds both elements"), StripWhitespace(UVerseCodeModelTools::GetValueText(ClassPath, TEXT("Count"))), FString(TEXT("array{4,0}")));
		UVerseCodeModelTools::RemoveArrayElement(ClassPath, TEXT("Count.0"));
		TestEqual(TEXT("Removing an element shifts the rest down"), StripWhitespace(UVerseCodeModelTools::GetValueText(ClassPath, TEXT("Count"))), FString(TEXT("array{0}")));

		UVerseCodeModelTools::AddFields(ClassPath, TEXT("Scores<public>:[string]int = map{}"));
		TestTrue(TEXT("An empty map tells its entries are tuples"), UVerseCodeModelTools::GetValueInfo(ClassPath, TEXT("Scores")).ElementKind == EVerseCodeModelNodeKind::Tuple);
		TestEqual(TEXT("Adding an entry names it"), UVerseCodeModelTools::AddMapEntry(ClassPath, TEXT("Scores")), FString(TEXT("Scores.0")));
		UVerseCodeModelTools::SetValue(ClassPath, TEXT("Scores.0.0"), TEXT("\"a\""));
		UVerseCodeModelTools::SetValue(ClassPath, TEXT("Scores.0.1"), TEXT("5"));
		TestEqual(TEXT("A second entry follows the first"), UVerseCodeModelTools::AddMapEntry(ClassPath, TEXT("Scores")), FString(TEXT("Scores.1")));
		TestEqual(TEXT("The map holds both entries"), StripWhitespace(UVerseCodeModelTools::GetValueText(ClassPath, TEXT("Scores"))), FString(TEXT("map{\"a\"=>5,\"\"=>0}")));
		UVerseCodeModelTools::RemoveMapEntry(ClassPath, TEXT("Scores.0"));
		TestEqual(TEXT("Removing an entry shifts the rest down"), StripWhitespace(UVerseCodeModelTools::GetValueText(ClassPath, TEXT("Scores"))), FString(TEXT("map{\"\"=>0}")));

		UVerseCodeModelTools::AddFields(ClassPath, TEXT("Letter<public>:char = 'a'"));
		UVerseCodeModelTools::SetCharValue(ClassPath, TEXT("Letter"), 'b');
		TestEqual(TEXT("A char set by its code unit"), UVerseCodeModelTools::GetValueText(ClassPath, TEXT("Letter")), FString(TEXT("'b'")));
		UVerseCodeModelTools::SetValue(ClassPath, TEXT("Letter"), TEXT("0o0A"));
		TestEqual(TEXT("A char set by its Verse spelling"), UVerseCodeModelTools::GetValueText(ClassPath, TEXT("Letter")), FString(TEXT("'\\n'")));
		UVerseCodeModelTools::AddFields(ClassPath, TEXT("Glyph<public>:char32 = 0u00041"));
		UVerseCodeModelTools::SetCharValue(ClassPath, TEXT("Glyph"), 0x1F600);
		TestEqual(TEXT("A char32 set by its code point"), UVerseCodeModelTools::GetValueText(ClassPath, TEXT("Glyph")), FString(TEXT("0u1F600")));

		UVerseCodeModelTools::AddFields(ClassPath, TEXT("Ratio<public>:rational = 3"));
		UVerseCodeModelTools::SetRationalValue(ClassPath, TEXT("Ratio"), 10, -2);
		TestEqual(TEXT("A rational set to a whole number is spelled as one"), UVerseCodeModelTools::GetValueText(ClassPath, TEXT("Ratio")), FString(TEXT("-5")));
		UVerseCodeModelTools::SetRationalValue(ClassPath, TEXT("Ratio"), 2, 4);
		const FVerseCodeModelValueInfo Half = UVerseCodeModelTools::GetValueInfo(ClassPath, TEXT("Ratio"));
		TestTrue(TEXT("A fraction is held in lowest terms"), Half.Kind == EVerseCodeModelNodeKind::Rational && Half.Numerator == 1 && Half.Denominator == 2);
		TestEqual(TEXT("Spelled as a division inside an or"), StripWhitespace(Half.ValueText), FString(TEXT("1/2or0")));
		UVerseCodeModelTools::SetValue(ClassPath, TEXT("Ratio"), TEXT("3/9"));
		const FVerseCodeModelValueInfo Third = UVerseCodeModelTools::GetValueInfo(ClassPath, TEXT("Ratio"));
		TestTrue(TEXT("A fraction set as Verse source"), Third.Numerator == 1 && Third.Denominator == 3);
		UVerseCodeModelTools::SetValue(ClassPath, TEXT("Ratio"), TEXT("7"));
		const FVerseCodeModelValueInfo Seven = UVerseCodeModelTools::GetValueInfo(ClassPath, TEXT("Ratio"));
		TestTrue(TEXT("A whole number set as Verse source"), Seven.Numerator == 7 && Seven.Denominator == 1 && Seven.ValueText == TEXT("7"));
	});
	TestEqual(TEXT("No tool raised"), Errors, FString());

	const FString MissingElement = CaptureRaisedErrors([&ClassPath]()
	{
		UVerseCodeModelTools::RemoveArrayElement(ClassPath, TEXT("Count.5"));
	});
	TestTrue(TEXT("A missing element is refused"), MissingElement.Contains(TEXT("Cannot remove the array element")));

	const FString MissingEntry = CaptureRaisedErrors([&ClassPath]()
	{
		UVerseCodeModelTools::RemoveMapEntry(ClassPath, TEXT("Scores.5"));
	});
	TestTrue(TEXT("A missing map entry is refused"), MissingEntry.Contains(TEXT("Cannot remove the map entry")));

	const FString CharOutOfRange = CaptureRaisedErrors([&ClassPath]()
	{
		UVerseCodeModelTools::SetCharValue(ClassPath, TEXT("Letter"), 0x1F600);
	});
	TestTrue(TEXT("A char takes one code unit only"), CharOutOfRange.Contains(TEXT("Cannot set the char at")));

	const FString ZeroDenominator = CaptureRaisedErrors([&ClassPath]()
	{
		UVerseCodeModelTools::SetRationalValue(ClassPath, TEXT("Ratio"), 1, 0);
	});
	TestTrue(TEXT("A zero denominator is refused"), ZeroDenominator.Contains(TEXT("Cannot set the rational at")));

	const FString DuplicateName = CaptureRaisedErrors([&ClassPath]()
	{
		UVerseCodeModelTools::RenameFunctionParameter(ClassPath, TEXT("Echo"), 0, TEXT("value"));
	});
	TestTrue(TEXT("A name another parameter has is refused"), DuplicateName.Contains(TEXT("Cannot rename a parameter of")));

	const FString Refused = CaptureRaisedErrors([&ClassPath]()
	{
		UVerseCodeModelTools::SetClassAccess(ClassPath, EVerseCodeModelAccess::Scoped);
	});
	TestTrue(TEXT("A scoped class access needs its modules"), Refused.Contains(TEXT("names modules: set it with the scoped access tool")));

	const FString BadType = CaptureRaisedErrors([&ClassPath]()
	{
		UVerseCodeModelTools::ChangeFieldType(ClassPath, TEXT("Count"), TEXT("/Nowhere.com/Nothing/nothing"));
	});
	TestTrue(TEXT("An unknown type is refused"), BadType.Contains(TEXT("is not a type a member can be given")));

	const FString BadArrayType = CaptureRaisedErrors([&ClassPath]()
	{
		UVerseCodeModelTools::ChangeFieldType(ClassPath, TEXT("Count"), TEXT("[]/Nowhere.com/Nothing/nothing"));
	});
	TestTrue(TEXT("An array of an unknown type is refused"), BadArrayType.Contains(TEXT("is not a type a member can be given")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetGeneratedClassTest, "System.VerseCodeModelToolset.GeneratedClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetGeneratedClassTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	using namespace UE::VerseCodeModel::Toolset::Tests;

	const UE::VerseCodeModel::Tests::FVerseCodeModelTestScope Scope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope::MakeWithNativePaths(TEXT("vcm_toolset_generated_unrelated<public> := class {}\n"), { TEXT("/Verse.org/Assets") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	// The tools work on the scope's code model, and record their edits through its transactions, until the test ends.
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions =
		FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get());
	const FScopedVerseCodeModelToolsTarget ToolsTarget(Transactions);

	const FString ClassPath = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_generated")).ToString();
	const FString Errors = CaptureRaisedErrors([this, &ClassPath]()
	{
		UVerseCodeModelTools::AddGeneratedClass(ClassPath);
		const FVerseCodeModelClassInfo Info = UVerseCodeModelTools::GetClassInfo(ClassPath);
		TestTrue(TEXT("Generated"), Info.Authorship == EVerseCodeModelClassAuthorship::Generated);
		TestFalse(TEXT("Not source editable"), Info.bIsSourceEditable);

		UVerseCodeModelTools::SetClassConstructorAccess(ClassPath, EVerseCodeModelAccess::Internal);
		UVerseCodeModelTools::AddSupertype(ClassPath, TEXT("/Verse.org/Assets/material"));
		UVerseCodeModelTools::OverrideField(ClassPath, TEXT("MaterialPath"));
		UVerseCodeModelTools::SetValue(ClassPath, TEXT("MaterialPath"), TEXT("\"/Test/M_Generated.M_Generated\""));
		UVerseCodeModelTools::AddFields(ClassPath, TEXT("var Roughness<public>:float = 0.25"));

		const FString Declaration = StripWhitespace(UVerseCodeModelTools::GetClassDeclarationText(ClassPath));
		TestTrue(TEXT("Header"), Declaration.Contains(TEXT("vcm_toolset_generated<public>:=class<internal>(material):"), ESearchCase::CaseSensitive));
		TestTrue(TEXT("Override"), Declaration.Contains(TEXT("MaterialPath<override>:string=\"/Test/M_Generated.M_Generated\""), ESearchCase::CaseSensitive));
		TestTrue(TEXT("Field"), Declaration.Contains(TEXT("varRoughness<public>:float=0.25"), ESearchCase::CaseSensitive));
		TestFalse(TEXT("No using"), Declaration.Contains(TEXT("using{"), ESearchCase::CaseSensitive));
	});
	TestEqual(TEXT("No errors raised"), Errors, FString());
	return true;
}

/** The access tools give epic_internal to a generated class and its members, and refuse it to the user's class with the reason. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetGeneratedEpicInternalTest, "System.VerseCodeModelToolset.GeneratedEpicInternal", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetGeneratedEpicInternalTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	using namespace UE::VerseCodeModel::Toolset::Tests;
	using UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot;
	using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

	const TCHAR* UserSnippet = TEXT("vcm_toolset_ei_user<public> := class:\n    Count<public>:int = 1\n    Do<public>():void = {}\n");
	const FVerseCodeModelTestScope Scope(UserSnippet, EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions =
		FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get());
	const FScopedVerseCodeModelToolsTarget ToolsTarget(Transactions);

	const FString GeneratedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_ei_generated"), EVerseCodeModelTestRoot::Epic).ToString();
	const FString UserPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_ei_user"), EVerseCodeModelTestRoot::Epic).ToString();

	FString Declaration;
	const FString Errors = CaptureRaisedErrors([this, &GeneratedPath, &Declaration]()
	{
		UVerseCodeModelTools::AddGeneratedClass(GeneratedPath);
		TestTrue(TEXT("The generated class would take epic_internal"), UVerseCodeModelTools::CanSetClassAccess(GeneratedPath, EVerseCodeModelAccess::EpicInternal).bAllowed);
		UVerseCodeModelTools::SetClassAccess(GeneratedPath, EVerseCodeModelAccess::EpicInternal);
		TestTrue(TEXT("Its constructor too"), UVerseCodeModelTools::CanSetClassConstructorAccess(GeneratedPath, EVerseCodeModelAccess::EpicInternal).bAllowed);
		UVerseCodeModelTools::SetClassConstructorAccess(GeneratedPath, EVerseCodeModelAccess::EpicInternal);
		TestTrue(TEXT("The class reports the level"), UVerseCodeModelTools::GetClassInfo(GeneratedPath).Access == EVerseCodeModelAccess::EpicInternal);

		UVerseCodeModelTools::AddFields(GeneratedPath, TEXT("Asset<epic_internal>:int = 3"));
		UVerseCodeModelTools::AddFields(GeneratedPath, TEXT("var Tally<public>:int = 0"));
		TestTrue(TEXT("Its field would take epic_internal"), UVerseCodeModelTools::CanSetFieldAccess(GeneratedPath, TEXT("Tally"), EVerseCodeModelAccess::EpicInternal).bAllowed);
		UVerseCodeModelTools::SetFieldAccess(GeneratedPath, TEXT("Tally"), EVerseCodeModelAccess::EpicInternal);
		UVerseCodeModelTools::SetFieldVarAccess(GeneratedPath, TEXT("Tally"), EVerseCodeModelAccess::EpicInternal);

		UVerseCodeModelTools::AddFunction(GeneratedPath, TEXT("Helper():int = 1"));
		TestTrue(TEXT("Its function would take epic_internal"), UVerseCodeModelTools::CanSetFunctionAccess(GeneratedPath, TEXT("Helper"), EVerseCodeModelAccess::EpicInternal).bAllowed);
		UVerseCodeModelTools::SetFunctionAccess(GeneratedPath, TEXT("Helper"), EVerseCodeModelAccess::EpicInternal);

		Declaration = UVerseCodeModelTools::GetClassDeclarationText(GeneratedPath);
	});
	TestEqual(TEXT("No errors raised"), Errors, FString());

	const FString Stripped = StripWhitespace(Declaration);
	TestTrue(TEXT("Header"), Stripped.Contains(TEXT("vcm_toolset_ei_generated<epic_internal>:=class<epic_internal>:"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The field added with the level"), Stripped.Contains(TEXT("Asset<epic_internal>:int=3"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The field and var given the level"), Stripped.Contains(TEXT("var<epic_internal>Tally<epic_internal>:int=0"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The function given the level"), Stripped.Contains(TEXT("Helper<epic_internal>():int=1"), ESearchCase::CaseSensitive));

	FVerseCodeModelCheckResult UserClass;
	FVerseCodeModelCheckResult UserConstructor;
	FVerseCodeModelCheckResult UserField;
	FVerseCodeModelCheckResult UserFunction;
	const FString CheckErrors = CaptureRaisedErrors([&UserPath, &UserClass, &UserConstructor, &UserField, &UserFunction]()
	{
		UserClass = UVerseCodeModelTools::CanSetClassAccess(UserPath, EVerseCodeModelAccess::EpicInternal);
		UserConstructor = UVerseCodeModelTools::CanSetClassConstructorAccess(UserPath, EVerseCodeModelAccess::EpicInternal);
		UserField = UVerseCodeModelTools::CanSetFieldAccess(UserPath, TEXT("Count"), EVerseCodeModelAccess::EpicInternal);
		UserFunction = UVerseCodeModelTools::CanSetFunctionAccess(UserPath, TEXT("Do"), EVerseCodeModelAccess::EpicInternal);
	});
	TestEqual(TEXT("A refusal is the answer, not an error"), CheckErrors, FString());
	TestTrue(TEXT("The user's class is refused it, with the reason"), !UserClass.bAllowed && UserClass.Reason.Contains(TEXT("epic_internal")));
	TestTrue(TEXT("Its constructor too"), !UserConstructor.bAllowed && UserConstructor.Reason.Contains(TEXT("epic_internal")));
	TestTrue(TEXT("Its field too"), !UserField.bAllowed && UserField.Reason.Contains(TEXT("epic_internal")));
	TestTrue(TEXT("Its function too"), !UserFunction.bAllowed && UserFunction.Reason.Contains(TEXT("epic_internal")));

	const FString SetRefused = CaptureRaisedErrors([&UserPath]() { UVerseCodeModelTools::SetClassAccess(UserPath, EVerseCodeModelAccess::EpicInternal); });
	TestTrue(TEXT("Setting it on the user's class raises the reason"), SetRefused.Contains(TEXT("epic_internal")));
	TestTrue(TEXT("The user's class is left as public"), UVerseCodeModelTools::GetClassInfo(UserPath).Access == EVerseCodeModelAccess::Public);

	// The host, an asset manifest under an Epic path, compiles what the tools printed.
	const FVerseCodeModelTestScope Reparsed(FString(UserSnippet) + TEXT("\n") + Declaration + TEXT("\n"), EVerseCodeModelTestRoot::Epic);
	Reparsed.ReportCompiled(*this);
	return true;
}

/** The editor's own program: a tool's edit announces itself first, so a generator may author the class it generated, and attributes are reported and listed. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetGeneratedTakeOverTest, "System.VerseCodeModelToolset.GeneratedTakeOver", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetGeneratedTakeOverTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	using namespace UE::VerseCodeModel::Toolset::Tests;

	const FToolsetEditorTestFile Host(TEXT("vcm_toolset_takeover_host"), TEXT("vcm_toolset_takeover_host<public> := class {}\n"));
	if (!Host.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = UVerseCodeModelSubsystem::Get()->GetMutableCodeModel();
	const FString Name = FString::Printf(TEXT("vcm_toolset_takeover_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower());
	const UE::Core::FVersePath ClassPath = MakeChildVersePath(Host.GetModulePath(), Name);
	const UE::Core::FVersePath TagPath = MakeChildVersePath(Host.GetModulePath(), TEXT("vcm_toolset_takeover_tag"));
	const FString ClassPathText = ClassPath.ToString();
	const FString FilePath = FPaths::Combine(FPaths::GetPath(Host.GetFilePath()), Name + TEXT(".verse"));

	// The generator's part: its generated class is the user's from their first edit, in the generator's file.
	const TSharedPtr<FVerseCodeModelTransactionContext> EditorTransactions = UVerseCodeModelTransactionSubsystem::Get()->GetEditorTransactions().Pin();
	if (!TestNotNull(TEXT("The editor's transactions"), EditorTransactions.Get()))
	{
		return false;
	}

	const FDelegateHandle ChangeOpeningHandle = EditorTransactions->OnClassChangeOpening().AddLambda([&CodeModel, &ClassPath](const UE::Core::FVersePath& VersePath)
		{
			const TSharedPtr<FVerseCodeModelClass> Class = VersePath == ClassPath ? CodeModel.FindClass(VersePath).Pin() : nullptr;
			if (Class.IsValid() && Class->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated)
			{
				Class->Author();
			}
		});

	const FString Errors = CaptureRaisedErrors([this, &CodeModel, &ClassPath, &TagPath, &ClassPathText]()
	{
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.AddGeneratedClass(ClassPath).Pin();
		if (!TestNotNull(TEXT("Generated"), Class.Get()))
		{
			return;
		}
		TestTrue(TEXT("Listed before any build"), UVerseCodeModelTools::ListClasses(TEXT("")).Contains(ClassPathText));
		TestTrue(TEXT("No attribute reported"), UVerseCodeModelTools::GetClassInfo(ClassPathText).Attributes.IsEmpty());
		TestFalse(TEXT("Not listed by a tag it lacks"), UVerseCodeModelTools::ListClassesWithAttribute(TagPath.ToString()).Contains(ClassPathText));

		// A generated class takes its generator's tag unverified: no program has to declare it.
		TestTrue(TEXT("Tagged"), Class->AddAttribute(TagPath).bOk);
		FVerseCodeModelClassInfo Info = UVerseCodeModelTools::GetClassInfo(ClassPathText);
		TestTrue(TEXT("Its tag is reported"), Info.Attributes.Contains(TagPath.ToString()));
		TestTrue(TEXT("Listed by its tag"), UVerseCodeModelTools::ListClassesWithAttribute(TagPath.ToString()).Contains(ClassPathText));
		TestFalse(TEXT("Nothing on disk"), Info.bHasSourceFileOnDisk);
		TestTrue(TEXT("Still generated: nothing edited it"), Info.Authorship == EVerseCodeModelClassAuthorship::Generated);

		UVerseCodeModelTools::AddFields(ClassPathText, TEXT("Extra<public>:int = 1"));
		Info = UVerseCodeModelTools::GetClassInfo(ClassPathText);
		TestTrue(TEXT("The edit was announced before it was made: the listener authored the class"), Info.Authorship == EVerseCodeModelClassAuthorship::Authored);
		TestTrue(TEXT("Still tagged"), Info.Attributes.Contains(TagPath.ToString()));
	});
	TestEqual(TEXT("No errors raised"), Errors, FString());

	EditorTransactions->OnClassChangeOpening().Remove(ChangeOpeningHandle);
	CodeModel.RemoveClass(ClassPath);
	IFileManager::Get().Delete(*FilePath, /*RequireExists*/ false, /*EvenReadOnly*/ true);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetFieldTypeTest, "System.VerseCodeModelToolset.FieldType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetFieldTypeTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	const UE::VerseCodeModel::Tests::FVerseCodeModelTestScope Scope(TEXT(R"(
		vcm_toolset_kind<public> := enum{Red, Green}
		vcm_toolset_part<public> := class<concrete> {}
		vcm_toolset_typed<public> := class:
		    Count<public>:int = 3
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	// The tools work on the scope's code model, and record their edits through its transactions, until the test ends.
	const TSharedRef<FVerseCodeModelTransactionContext> Transactions =
		FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get());
	const FScopedVerseCodeModelToolsTarget ToolsTarget(Transactions);

	const FString ClassPath = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_typed")).ToString();
	const auto CountInfo = [&ClassPath]() -> FVerseCodeModelFieldInfo
	{
		const TArray<FVerseCodeModelFieldInfo> Fields = UVerseCodeModelTools::GetFields(ClassPath);
		const FVerseCodeModelFieldInfo* Count = FindFieldInfo(Fields, TEXT("Count"));
		return Count != nullptr ? *Count : FVerseCodeModelFieldInfo();
	};

	const FString Errors = CaptureRaisedErrors([this, &ClassPath, &CountInfo]()
	{
		UVerseCodeModelTools::ChangeFieldType(ClassPath, TEXT("Count"), TEXT("[]int"));
		FVerseCodeModelFieldInfo Count = CountInfo();
		TestEqual(TEXT("An array type by its spelling"), Count.DeclaredTypeText, FString(TEXT("[]int")));
		TestEqual(TEXT("An array's default is empty"), StripWhitespace(Count.ValueText), FString(TEXT("array{}")));

		UVerseCodeModelTools::ChangeFieldType(ClassPath, TEXT("Count"), TEXT("vcm_toolset_part"));
		Count = CountInfo();
		TestEqual(TEXT("A class by name"), Count.DeclaredTypeText, FString(TEXT("vcm_toolset_part")));
		TestTrue(TEXT("A class's default is its archetype"), StripWhitespace(Count.ValueText).Contains(TEXT("vcm_toolset_part{")));

		UVerseCodeModelTools::ChangeFieldType(ClassPath, TEXT("Count"), TEXT("vcm_toolset_kind"));
		Count = CountInfo();
		TestEqual(TEXT("An enumeration by name"), Count.DeclaredTypeText, FString(TEXT("vcm_toolset_kind")));
		TestTrue(TEXT("An enumeration's default is its first enumerator"), Count.ValueText.EndsWith(TEXT("Red")));
	});
	TestEqual(TEXT("No tool raised"), Errors, FString());

	const FString Unknown = CaptureRaisedErrors([&ClassPath]()
	{
		UVerseCodeModelTools::ChangeFieldType(ClassPath, TEXT("Count"), TEXT("/Nowhere.com/Nothing/nothing"));
	});
	TestTrue(TEXT("An unknown type is refused"), Unknown.Contains(TEXT("is not a type a member can be given")));

	const FString Unsupported = CaptureRaisedErrors([&ClassPath]()
	{
		UVerseCodeModelTools::ChangeFieldType(ClassPath, TEXT("Count"), TEXT("weak_map(int, int)"));
	});
	TestTrue(TEXT("A type the model has no value for is refused"), Unsupported.Contains(TEXT("is not a type a member can be given")));

	return true;
}

// The body tree, flattened for a caller that cannot hold node objects: paths, steps, kinds and the referents the build resolved.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetBodyEditsTest, "System.VerseCodeModelToolset.BodyEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetBodyEditsTest::RunTest(const FString& Parameters)
{
	const FString ClassPath = MakeUniqueClassPath();
	const auto OpsBodyText = [&ClassPath]() -> FString
	{
		const TArray<FVerseCodeModelFunctionInfo> Functions = UVerseCodeModelTools::GetFunctions(ClassPath);
		const FVerseCodeModelFunctionInfo* Ops = Functions.FindByPredicate([](const FVerseCodeModelFunctionInfo& Function) { return Function.Name == TEXT("Ops"); });
		return Ops != nullptr ? StripWhitespace(Ops->BodyText) : FString();
	};

	const FString Errors = CaptureRaisedErrors([this, &ClassPath, &OpsBodyText]()
	{
		UVerseCodeModelTools::AddClass(ClassPath);
		UVerseCodeModelTools::AddFunction(ClassPath, TEXT("Ops<public>(A:int):int =\n    B := A * 2\n    B"));

		// An added function has a tree read from its text.
		const TArray<FVerseCodeModelExprInfo> Added = UVerseCodeModelTools::GetFunctionBody(ClassPath, TEXT("Ops"));
		TestTrue(TEXT("The body of an added function is a tree"), Added.Num() >= 3 && Added[0].Kind == EVerseCodeModelNodeKind::Block && Added[1].Kind == EVerseCodeModelNodeKind::Definition);

		UVerseCodeModelTools::InsertStatement(ClassPath, TEXT("Ops"), 1, TEXT("C := B + 1"));
		TestEqual(TEXT("The statement is inserted"), OpsBodyText(), FString(TEXT("B:=A*2C:=B+1B")));

		UVerseCodeModelTools::ReplaceExpr(ClassPath, TEXT("Ops.0.Value"), TEXT("A * 3"));
		TestEqual(TEXT("The value is replaced"), OpsBodyText(), FString(TEXT("B:=A*3C:=B+1B")));

		UVerseCodeModelTools::InsertStatement(ClassPath, TEXT("Ops"), -1, TEXT("D := 1\nD"));
		TestEqual(TEXT("Several statements append"), OpsBodyText(), FString(TEXT("B:=A*3C:=B+1BD:=1D")));
		const TArray<FVerseCodeModelExprInfo> Appended = UVerseCodeModelTools::GetFunctionBody(ClassPath, TEXT("Ops"));
		const FVerseCodeModelExprInfo* Fourth = Appended.FindByPredicate([](const FVerseCodeModelExprInfo& Info) { return Info.Path == TEXT("Ops.3"); });
		const FVerseCodeModelExprInfo* Fifth = Appended.FindByPredicate([](const FVerseCodeModelExprInfo& Info) { return Info.Path == TEXT("Ops.4"); });
		TestTrue(TEXT("Each appended statement is a statement of the body"), Fourth != nullptr && Fourth->Kind == EVerseCodeModelNodeKind::Definition && Fourth->Depth == 1
			&& Fifth != nullptr && Fifth->Kind == EVerseCodeModelNodeKind::Identifier && Fifth->Depth == 1);

		UVerseCodeModelTools::ReplaceExpr(ClassPath, TEXT("Ops.0"), TEXT("B := A * 4"));
		TestEqual(TEXT("A statement is replaced"), OpsBodyText(), FString(TEXT("B:=A*4C:=B+1BD:=1D")));

		UVerseCodeModelTools::RemoveStatement(ClassPath, TEXT("Ops.1"));
		TestEqual(TEXT("The statement is removed"), OpsBodyText(), FString(TEXT("B:=A*4BD:=1D")));

		UVerseCodeModelTools::SetStatementComment(ClassPath, TEXT("Ops.0"), TEXT("Doubled\nthen bumped"));
		TestEqual(TEXT("The comment is written above the statement"), OpsBodyText(), FString(TEXT("#Doubled#thenbumpedB:=A*4BD:=1D")));

		const TArray<FVerseCodeModelExprInfo> Edited = UVerseCodeModelTools::GetFunctionBody(ClassPath, TEXT("Ops"));
		TestTrue(TEXT("The tree reports the edits"), Edited.Num() >= 2 && Edited[0].bIsModified);
		const FVerseCodeModelExprInfo* Commented = Edited.FindByPredicate([](const FVerseCodeModelExprInfo& Info) { return Info.Path == TEXT("Ops.0"); });
		TestTrue(TEXT("The tree reports the comment"), Commented != nullptr && Commented->PrefixComment == TEXT("Doubled\nthen bumped"));

		UVerseCodeModelTools::SetStatementComment(ClassPath, TEXT("Ops.0"), FString());
		TestEqual(TEXT("An empty comment takes the lines away"), OpsBodyText(), FString(TEXT("B:=A*4BD:=1D")));
	});
	TestEqual(TEXT("No tool raised"), Errors, FString());

	TestTrue(TEXT("A comment goes only above a statement"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::SetStatementComment(ClassPath, TEXT("Ops.0.Value"), TEXT("Twice")); }).Contains(TEXT("set the comment above")));

	TestTrue(TEXT("A path that is not a statement position is refused"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::RemoveStatement(ClassPath, TEXT("Ops")); }).Contains(TEXT("statement position")));
	TestTrue(TEXT("Text that does not parse is refused"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::InsertStatement(ClassPath, TEXT("Ops"), 0, TEXT("if (")); }).Contains(TEXT("does not parse")));
	TestTrue(TEXT("The whole body is not an expression to replace"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::ReplaceExpr(ClassPath, TEXT("Ops"), TEXT("1")); }).Contains(TEXT("whole body")));
	TestTrue(TEXT("A position past the end is refused"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::InsertStatement(ClassPath, TEXT("Ops"), 9, TEXT("X := 1")); }).Contains(TEXT("not a statement position")));
	TestTrue(TEXT("Several statements do not replace one expression"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::ReplaceExpr(ClassPath, TEXT("Ops.0.Value"), TEXT("A\nB")); }).Contains(TEXT("one expression")));

	// A body the class inherits is the supertype's to edit.
	const FString BasePath = MakeUniqueClassPath();
	const FString BaseErrors = CaptureRaisedErrors([&ClassPath, &BasePath]()
	{
		UVerseCodeModelTools::AddClass(BasePath);
		UVerseCodeModelTools::AddFunction(BasePath, TEXT("Shared<public>():void =\n    Pass()"));
		UVerseCodeModelTools::AddSupertype(ClassPath, BasePath);
	});
	TestEqual(TEXT("No tool raised for the supertype"), BaseErrors, FString());
	TestTrue(TEXT("An inherited body is refused"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::InsertStatement(ClassPath, TEXT("Shared"), 0, TEXT("X := 1")); }).Contains(TEXT("inherits")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetFunctionBodyTest, "System.VerseCodeModelToolset.FunctionBody", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetFunctionBodyTest::RunTest(const FString& Parameters)
{
	IgnoreCapturedScriptErrors(*this);

	const UE::VerseCodeModel::Tests::FVerseCodeModelTestScope Scope(TEXT(R"(
		vcm_toolset_body<public> := class:
		    Limit<public>:int = 3
		    Clamp<public>(X:int):int =
		        if (X > Limit):
		            return Limit
		        X
		    Abstractish<public>():void = {}
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions =
		FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get());
	const FScopedVerseCodeModelToolsTarget ToolsTarget(Transactions);

	const FString ClassPath = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_body")).ToString();
	TArray<FVerseCodeModelExprInfo> Body;
	const FString Errors = CaptureRaisedErrors([&ClassPath, &Body]() { Body = UVerseCodeModelTools::GetFunctionBody(ClassPath, TEXT("Clamp")); });
	if (!TestEqual(TEXT("Nothing was raised"), Errors, FString()) || !TestTrue(TEXT("The body lists nodes"), Body.Num() > 5))
	{
		return false;
	}

	TestEqual(TEXT("The body block comes first, at the function's path"), Body[0].Path, FString(TEXT("Clamp")));
	TestEqual(TEXT("It is a block"), Body[0].Kind, EVerseCodeModelNodeKind::Block);
	TestEqual(TEXT("With two statements"), Body[0].ChildNum, 2);
	TestEqual(TEXT("At depth zero"), Body[0].Depth, 0);

	const FVerseCodeModelExprInfo* If = Body.FindByPredicate([](const FVerseCodeModelExprInfo& Info) { return Info.Path == TEXT("Clamp.0"); });
	if (TestNotNull(TEXT("The if statement"), If))
	{
		TestEqual(TEXT("Its kind"), If->Kind, EVerseCodeModelNodeKind::If);
		TestEqual(TEXT("Its step"), If->Step, FString(TEXT("0")));
		TestTrue(TEXT("Its text"), StripWhitespace(If->SourceText).StartsWith(TEXT("if(X>Limit):returnLimit")));
	}

	const FVerseCodeModelExprInfo* LimitRead = Body.FindByPredicate([](const FVerseCodeModelExprInfo& Info) { return Info.Path == TEXT("Clamp.0.Condition.0.1"); });
	if (TestNotNull(TEXT("The Limit read in the guard"), LimitRead))
	{
		TestEqual(TEXT("An identifier"), LimitRead->Kind, EVerseCodeModelNodeKind::Identifier);
		TestEqual(TEXT("Named Limit"), LimitRead->Name, FString(TEXT("Limit")));
		TestEqual(TEXT("Resolved to the field"), LimitRead->VersePath, UE::VerseCodeModel::Tests::FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_body/Limit")).ToString());
		TestEqual(TEXT("Under the guard"), LimitRead->Depth, 4);
	}

	const FVerseCodeModelExprInfo* Return = Body.FindByPredicate([](const FVerseCodeModelExprInfo& Info) { return Info.Path == TEXT("Clamp.0.Then.0"); });
	TestTrue(TEXT("The return under Then"), Return != nullptr && Return->Kind == EVerseCodeModelNodeKind::Return && Return->Step == TEXT("0"));

	TArray<FVerseCodeModelExprInfo> Empty;
	CaptureRaisedErrors([&ClassPath, &Empty]() { Empty = UVerseCodeModelTools::GetFunctionBody(ClassPath, TEXT("Abstractish")); });
	TestTrue(TEXT("An empty body is one block with nothing in it"), Empty.Num() == 1 && Empty[0].ChildNum == 0);

	TestTrue(TEXT("A missing function raises"),
		CaptureRaisedErrors([&ClassPath]() { UVerseCodeModelTools::GetFunctionBody(ClassPath, TEXT("Missing")); }).Contains(TEXT("Missing")));

	return true;
}

// Classes as a script edits them: renamed with what names them, declared in another class's file, taken out. Their undo
// is tested with the edit scope each tool opens, in VerseCodeModelTransactions: this module has no editor to undo with.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetClassEditsTest, "System.VerseCodeModelToolset.ClassEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetClassEditsTest::RunTest(const FString& Parameters)
{
	using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

	IgnoreCapturedScriptErrors(*this);

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		vcm_toolset_part<public> := class:
		    Count<public>:int = 1

		vcm_toolset_whole<public> := class:
		    Part<public>:vcm_toolset_part = vcm_toolset_part{}
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions =
		FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get());
	const FScopedVerseCodeModelToolsTarget ToolsTarget(Transactions);

	const FString PartPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_part")).ToString();
	const FString WholePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_whole")).ToString();
	const FString PiecePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_piece")).ToString();
	const FString AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_added")).ToString();
	const FString MissingPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_missing")).ToString();

	const auto IsClass = [](const FString& Path) { return UVerseCodeModelTools::GetVersePathKind(Path) == EVersePathKind::Class; };
	const auto IsUnknown = [](const FString& Path) { return UVerseCodeModelTools::GetVersePathKind(Path) == EVersePathKind::Unknown; };
	const auto TypeOfPart = [&WholePath]() -> FString
	{
		const TArray<FVerseCodeModelFieldInfo> Fields = UVerseCodeModelTools::GetFields(WholePath);
		const FVerseCodeModelFieldInfo* Part = FindFieldInfo(Fields, TEXT("Part"));
		return Part != nullptr ? Part->DeclaredTypeVersePath : FString();
	};

	// What is refused, on the classes as compiled.
	TestTrue(TEXT("A name that is no identifier is refused"),
		CaptureRaisedErrors([&PartPath]() { UVerseCodeModelTools::RenameClass(PartPath, TEXT("not a name")); }).Contains(TEXT("Cannot rename class to 'not a name'")));
	TestTrue(TEXT("A name the module declares is refused"),
		CaptureRaisedErrors([&PartPath]() { UVerseCodeModelTools::RenameClass(PartPath, TEXT("vcm_toolset_whole")); }).Contains(TEXT("Cannot rename class to 'vcm_toolset_whole'")));
	TestTrue(TEXT("A class that does not exist is not renamed"),
		CaptureRaisedErrors([&MissingPath]() { UVerseCodeModelTools::RenameClass(MissingPath, TEXT("vcm_toolset_piece")); }).Contains(TEXT("No class at Verse path")));
	TestTrue(TEXT("A refused rename leaves the class where it was"), IsClass(PartPath) && IsUnknown(PiecePath));
	TestTrue(TEXT("A class that does not exist is not removed"),
		CaptureRaisedErrors([&MissingPath]() { UVerseCodeModelTools::RemoveClass(MissingPath); }).Contains(TEXT("Cannot remove class")));

	// A class added, then taken out.
	TestEqual(TEXT("Adding a class raises nothing"), CaptureRaisedErrors([&AddedPath]()
	{
		UVerseCodeModelTools::AddClass(AddedPath);
		UVerseCodeModelTools::AddFields(AddedPath, TEXT("Size<public>:int = 2"));
	}), FString());
	TestTrue(TEXT("The class is added"), IsClass(AddedPath));
	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("vcm_toolset_added"), Source))
	{
		TestTrue(TEXT("Its file declares it"), StripWhitespace(Source).Contains(TEXT("vcm_toolset_added<public>:=class:Size<public>:int=2")));
	}

	TestEqual(TEXT("Removing an added class raises nothing"), CaptureRaisedErrors([&AddedPath]() { UVerseCodeModelTools::RemoveClass(AddedPath); }), FString());
	TestTrue(TEXT("The added class is gone"), IsUnknown(AddedPath));

	// Rename.
	FString NewPath;
	TestEqual(TEXT("The rename raises nothing"), CaptureRaisedErrors([&NewPath, &PartPath]() { NewPath = UVerseCodeModelTools::RenameClass(PartPath, TEXT("vcm_toolset_piece")); }), FString());
	TestEqual(TEXT("The rename answers the class's new path"), NewPath, PiecePath);
	TestTrue(TEXT("The class is at its new path, in the model's view"), IsClass(PiecePath) && IsUnknown(PartPath));
	TestEqual(TEXT("A class that names it is respelled"), TypeOfPart(), PiecePath);
	if (Scope.RegenerateSource(*this, TEXT("vcm_toolset_whole"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(TEXT("The source declares the class under its new name"), Stripped.Contains(TEXT("vcm_toolset_piece<public>:=class:")) && !Stripped.Contains(TEXT("vcm_toolset_part")));
		TestTrue(TEXT("And spells it where it is named"), Stripped.Contains(TEXT("Part<public>:vcm_toolset_piece=vcm_toolset_piece{}")));
	}

	// Remove a class the source declares.
	TestEqual(TEXT("Removing a class the source declares raises nothing"), CaptureRaisedErrors([&WholePath]() { UVerseCodeModelTools::RemoveClass(WholePath); }), FString());
	TestTrue(TEXT("The declared class is gone, in the model's view"), IsUnknown(WholePath));
	if (Scope.RegenerateSource(*this, TEXT("vcm_toolset_piece"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(TEXT("Its file is written without it"), !Stripped.Contains(TEXT("vcm_toolset_whole")) && Stripped.Contains(TEXT("vcm_toolset_piece<public>:=class:")));
	}

	return true;
}

// A member declared by its type alone, given another type: what narrows an override.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetSetFieldTypeTest, "System.VerseCodeModelToolset.SetFieldType", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetSetFieldTypeTest::RunTest(const FString& Parameters)
{
	using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

	IgnoreCapturedScriptErrors(*this);

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		vcm_toolset_owner<public> := class:
		    Count<public>:int = 1

		vcm_toolset_narrow_owner<public> := class(vcm_toolset_owner):
		    Extra<public>:int = 2

		vcm_toolset_owned<public> := class:
		    Owner<public>:vcm_toolset_owner

		vcm_toolset_narrow_owned<public> := class(vcm_toolset_owned):
		    Size<public>:int = 3
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedRef<FVerseCodeModelTransactionContext> Transactions =
		FVerseCodeModelTransactionContext::Create(Scope.GetMutableCodeModel(), *UVerseCodeModelTransactionSubsystem::Get());
	const FScopedVerseCodeModelToolsTarget ToolsTarget(Transactions);

	const FString NarrowOwnerPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_narrow_owner")).ToString();
	const FString NarrowOwnedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vcm_toolset_narrow_owned")).ToString();

	const FString Errors = CaptureRaisedErrors([&NarrowOwnedPath]()
	{
		UVerseCodeModelTools::OverrideField(NarrowOwnedPath, TEXT("Owner"));
		UVerseCodeModelTools::SetFieldType(NarrowOwnedPath, TEXT("Owner"), TEXT("vcm_toolset_narrow_owner"));
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	const TArray<FVerseCodeModelFieldInfo> Fields = UVerseCodeModelTools::GetFields(NarrowOwnedPath);
	const FVerseCodeModelFieldInfo* Owner = FindFieldInfo(Fields, TEXT("Owner"));
	if (TestNotNull(TEXT("The class declares the member"), Owner))
	{
		TestEqual(TEXT("With the type it was given"), Owner->DeclaredTypeVersePath, NarrowOwnerPath);
	}

	FString Source;
	if (Scope.RegenerateSource(*this, TEXT("vcm_toolset_narrow_owned"), Source))
	{
		const FString Stripped = StripWhitespace(Source);
		TestTrue(TEXT("The override is written with its new type"), Stripped.Contains(TEXT("Owner<override>:vcm_toolset_narrow_owner")));
		TestFalse(TEXT("And no initializer"), Stripped.Contains(TEXT("Owner<override>:vcm_toolset_narrow_owner=")));
		TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source));
	}

	TestTrue(TEXT("A member with an initializer is refused"),
		CaptureRaisedErrors([&NarrowOwnedPath]() { UVerseCodeModelTools::SetFieldType(NarrowOwnedPath, TEXT("Size"), TEXT("float")); }).Contains(TEXT("Cannot set the type of 'Size'")));
	TestTrue(TEXT("A type the class cannot name is refused"),
		CaptureRaisedErrors([&NarrowOwnedPath]() { UVerseCodeModelTools::SetFieldType(NarrowOwnedPath, TEXT("Owner"), TEXT("/Nowhere.com/Nothing/nothing")); }).Contains(TEXT("is not a type a member can be given")));
	TestTrue(TEXT("A member the class only inherits is refused"),
		CaptureRaisedErrors([&NarrowOwnerPath]() { UVerseCodeModelTools::SetFieldType(NarrowOwnerPath, TEXT("Count"), TEXT("float")); }).Contains(TEXT("declares no member 'Count'")));

	return true;
}

} // namespace UE::VerseCodeModel::Toolset::Tests

#endif // WITH_AUTOMATION_TESTS
