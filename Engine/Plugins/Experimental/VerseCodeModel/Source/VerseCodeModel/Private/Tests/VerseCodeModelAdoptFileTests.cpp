// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/IDelegateInstance.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Tests/VerseCodeModelScopedRegenerateBySplicing.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "Write/VerseCodeModelWrite.h"

namespace VerseCodeModelAdoptFileTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

const FString AdoptSnippet = TEXT(R"(
	adopt_subject<public> := class<concrete>:
	    Width<public>:int = 5
	    Height<public>:int = 2

	adopt_other<public> := class<concrete>:
	    Depth<public>:int = 1
)");

const FString WidthLine = TEXT("\t    Width<public>:int = 5\n");

const FString OtherDeclaration = TEXT("\tadopt_other<public> := class<concrete>:\n\t    Depth<public>:int = 1\n");

UE::Core::FVersePath PathOf(const TCHAR* RelativePath)
{
	return FTestScope::MakeTestVersePath(RelativePath);
}

FString ValueText(const FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<const FVerseCodeModelField> Field = Class.GetField(FieldName).Pin();
	const TSharedPtr<const FVerseCodeModelValue> Value = Field.IsValid() ? Field->GetValue().Pin() : nullptr;
	return Value.IsValid() ? Value->ToDisplayString() : FString();
}

int32 CountOf(const FString& Text, const TCHAR* Needle)
{
	int32 Count = 0;
	for (int32 Index = Text.Find(Needle); Index != INDEX_NONE; Index = Text.Find(Needle, ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + 1))
	{
		++Count;
	}
	return Count;
}

/** A text typed for a file, compiled as a text editor compiles it: a variant of a model's program, and a model over it. */
struct FTypedText
{
	FTypedText(const FVerseCodeModel& CodeModel, const FString& FilePath, const FString& Text)
	{
		const TOptional<FVerseCodeModelBuildInputs> Inputs = CodeModel.Source().DescribeInputsWithOverride({ FilePath, Text });
		if (!Inputs.IsSet())
		{
			return;
		}

		const TSharedRef<FVerseCodeModelCompiler> Compiler = FVerseCodeModelCompiler::MakeLocal(Inputs.GetValue());
		Program = Compiler->Compile();
		Model = MakeUnique<FVerseCodeModel>(Compiler);
	}

	bool Compiled() const
	{
		return Program.IsValid() && Program->Succeeded();
	}

	TSharedPtr<IVerseCodeModelProgram> Program;

	TUniquePtr<FVerseCodeModel> Model;
};

/** Compiles Text for the file and has CodeModel adopt it; false when it did not compile or was not adopted. */
bool AdoptText(FVerseCodeModel& CodeModel, const FString& FilePath, const FString& Text)
{
	const FTypedText Typed(CodeModel, FilePath, Text);
	return Typed.Compiled() && CodeModel.Source().AdoptFileFrom(*Typed.Model, FilePath);
}

/** A rig whose Build gives AddModifier an archetype holding another, on one line, between statements the printer would space out. */
const FString SpellingSnippet =
	TEXT("as_vec<public> := class<concrete>:\n")
	TEXT("    Forward<public>:float = 0.0\n")
	TEXT("    Up<public>:float = 0.0\n")
	TEXT("\n")
	TEXT("as_modifier<public> := class<concrete>:\n")
	TEXT("    Translation<public>:as_vec = as_vec{}\n")
	TEXT("\n")
	TEXT("as_rig<public> := class<concrete>:\n")
	TEXT("    AddModifier<public>(Modifier:as_modifier):void = {}\n")
	TEXT("\n")
	TEXT("    Build<public>():void =\n")
	TEXT("        A:int=1+2\n")
	TEXT("        AddModifier(as_modifier{Translation := as_vec{Forward := -384.0, Up := 190.0}})\n")
	TEXT("        B:int=A*3   # as typed\n");

const FString SpellingCallLine = TEXT("        AddModifier(as_modifier{Translation := as_vec{Forward := -384.0, Up := 190.0}})\n");

/** SpellingCallLine as someone typed it over several lines, with a space left after a comma. */
const FString SpellingTypedCall =
	TEXT("        AddModifier(\n")
	TEXT("            as_modifier {\n")
	TEXT("                Translation := as_vec {\n")
	TEXT("                    Forward := -384.0, \n")
	TEXT("                    Up := 190.0\n")
	TEXT("                }\n")
	TEXT("            })\n");

/** The archetype the second statement of Build gives AddModifier. */
TSharedPtr<FVerseCodeModelArchetypeExpr> FindModifierArchetype(FVerseCodeModelClass& Rig)
{
	const TSharedPtr<FVerseCodeModelFunction> Build = Rig.GetMutableFunction(TEXT("Build")).Pin();
	const TSharedPtr<FVerseCodeModelBlockExpr> Body = Build.IsValid() ? Build->GetMutableBody().Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelInvocationExpr> Call = Body.IsValid() ? CastNode<FVerseCodeModelInvocationExpr>(Body->GetMutableStatement(1).Pin()) : nullptr;
	return Call.IsValid() ? CastNode<FVerseCodeModelArchetypeExpr>(Call->GetMutableArgument(0).Pin()) : nullptr;
}

/** Has the scope's model adopt Typed, runs Edit on the rig, and regenerates the file over the typed model; false, reported, when a step failed. */
bool AdoptEditAndRegenerate(FAutomationTestBase& Test, const FTestScope& Scope, const FString& Typed, TFunctionRef<bool(FVerseCodeModelClass&)> Edit, FString& OutRegenerated)
{
	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Rig = Scope.FindSubjectClass(Test, TEXT("as_rig"));
	if (!Rig.IsValid())
	{
		return false;
	}

	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(PathOf(TEXT("as_rig")));
	const FTypedText TypedText(CodeModel, FilePath, Typed);
	return Test.TestTrue(TEXT("The typed text compiles and is adopted"), TypedText.Compiled() && CodeModel.Source().AdoptFileFrom(*TypedText.Model, FilePath))
		&& Test.TestTrue(TEXT("The body is edited"), Edit(*Rig))
		&& Test.TestTrue(TEXT("The file is regenerated over the model it was adopted from"), CodeModel.Source().RegenerateClassSourceTextOver(*TypedText.Model, PathOf(TEXT("as_rig")), OutRegenerated));
}

} // namespace VerseCodeModelAdoptFileTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAdoptFileTypedMembersTest, "System.VerseCodeModel.AdoptFile.TypedMembersReachTheModel", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAdoptFileTypedMembersTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAdoptFileTestsPrivate;

	const FTestScope Scope(AdoptSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("adopt_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	// A field added, a value changed, a field typed away.
	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(PathOf(TEXT("adopt_subject")));
	const FString Typed = AdoptSnippet
		.Replace(*WidthLine, TEXT("\t    Width<public>:int = 9\n\t    Typed<public>:int = 42\n"))
		.Replace(TEXT("\t    Height<public>:int = 2\n"), TEXT(""));
	if (!TestTrue(TEXT("The typed text compiles and is adopted"), AdoptText(CodeModel, FilePath, Typed)))
	{
		return false;
	}

	// The model the text was adopted from is gone by now: the classes were copied.
	TestTrue(TEXT("The file is adopted"), CodeModel.Source().IsFileAdopted(FilePath));
	TestTrue(TEXT("The same node is held"), CodeModel.FindClass(PathOf(TEXT("adopt_subject"))).Pin() == Subject);
	TestEqual(TEXT("The typed field is a member"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("42")));
	TestEqual(TEXT("The typed value is the field's"), ValueText(*Subject, TEXT("Width")), FString(TEXT("9")));
	TestFalse(TEXT("The field typed away is gone"), Subject->GetField(TEXT("Height")).IsValid());
	TestFalse(TEXT("Nothing is left to write: the text has it all"), Subject->IsModified());
	TestTrue(TEXT("The model's view knows the typed field"), CodeModel.Query().GetVersePathKind(PathOf(TEXT("adopt_subject/Typed"))) == EVersePathKind::Data);
	TestTrue(TEXT("And no longer the one typed away"), CodeModel.Query().GetVersePathKind(PathOf(TEXT("adopt_subject/Height"))) == EVersePathKind::Unknown);
	TestFalse(TEXT("The file on disk is untouched"), CodeModel.Source().GetSourceText(PathOf(TEXT("adopt_subject"))).Contains(TEXT("Typed")));

	FString Regenerated;
	TestFalse(TEXT("The model does not regenerate a file whose text it does not hold"), CodeModel.Source().RegenerateClassSourceText(PathOf(TEXT("adopt_subject")), Regenerated));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAdoptFileUiEditAfterTypingTest, "System.VerseCodeModel.AdoptFile.UiEditAfterTyping", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAdoptFileUiEditAfterTypingTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAdoptFileTestsPrivate;

	const FTestScope Scope(AdoptSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("adopt_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(PathOf(TEXT("adopt_subject")));
	const FString Typed = AdoptSnippet.Replace(*WidthLine, TEXT("\t    Width<public>:int = 5\n\t    Typed<public>:int = 42\n"));
	const FTypedText TypedText(CodeModel, FilePath, Typed);
	if (!TestTrue(TEXT("The typed text compiles and is adopted"), TypedText.Compiled() && CodeModel.Source().AdoptFileFrom(*TypedText.Model, FilePath)))
	{
		return false;
	}

	// Then a UI edit of a field that was typed and of one that was not.
	const TSharedPtr<FVerseCodeModelIntValue> TypedValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Typed")));
	const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
	TestTrue(TEXT("The typed field is edited"), TypedValue.IsValid() && TypedValue->SetValue(43));
	TestTrue(TEXT("The other field is edited"), WidthValue.IsValid() && WidthValue->SetValue(6));
	TestTrue(TEXT("The class is modified"), Subject->IsModified());

	// What the holder of the text does next: regenerate the file over its own model, and compile that as typed text.
	FString Regenerated;
	if (!TestTrue(TEXT("The file is regenerated over the model it was adopted from"), CodeModel.Source().RegenerateClassSourceTextOver(*TypedText.Model, PathOf(TEXT("adopt_subject")), Regenerated)))
	{
		return false;
	}

	const FString Stripped = UE::VerseCodeModel::Tests::StripWhitespace(Regenerated);
	TestTrue(TEXT("The regenerated text keeps the typed field, with the UI's value"), Stripped.Contains(TEXT("Typed<public>:int=43")));
	TestTrue(TEXT("And the other UI edit"), Stripped.Contains(TEXT("Width<public>:int=6")));
	TestEqual(TEXT("The typed field once"), CountOf(Regenerated, TEXT("Typed<public>:int")), 1);

	if (!TestTrue(TEXT("The regenerated text compiles and is adopted"), AdoptText(CodeModel, FilePath, Regenerated)))
	{
		return false;
	}

	TestFalse(TEXT("The UI edits are in the text now: nothing is left to write"), Subject->IsModified());
	TestEqual(TEXT("The typed field holds the UI's value"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("43")));
	TestEqual(TEXT("And the other field"), ValueText(*Subject, TEXT("Width")), FString(TEXT("6")));

	// And typing again after the UI edit: the text, typed last, wins.
	if (TestTrue(TEXT("Typing after the UI edit compiles"), AdoptText(CodeModel, FilePath, Regenerated.Replace(TEXT("43"), TEXT("44")))))
	{
		TestEqual(TEXT("The text typed last wins"), ValueText(*Subject, TEXT("Typed")), FString(TEXT("44")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAdoptFileClassesTest, "System.VerseCodeModel.AdoptFile.TypedClasses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAdoptFileClassesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAdoptFileTestsPrivate;

	const FTestScope Scope(AdoptSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Other = Scope.FindSubjectClass(*this, TEXT("adopt_other"));
	if (!Other.IsValid())
	{
		return false;
	}

	// A class typed in, one typed away.
	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(PathOf(TEXT("adopt_subject")));
	const FString Typed = AdoptSnippet.Replace(*OtherDeclaration, TEXT("\tadopt_typed<public> := class<concrete>(adopt_subject):\n\t    Extra<public>:int = 3\n"));
	if (!TestTrue(TEXT("The typed text compiles and is adopted"), AdoptText(CodeModel, FilePath, Typed)))
	{
		return false;
	}

	const UE::Core::FVersePath TypedPath = PathOf(TEXT("adopt_typed"));
	TestTrue(TEXT("The typed class is found"), CodeModel.FindClass(TypedPath).IsValid());
	TestTrue(TEXT("It is a class of the model's view"), CodeModel.Query().HasVersePath(TypedPath));
	TestFalse(TEXT("And not of the program"), CodeModel.Program().HasVersePath(TypedPath));
	TestEqual(TEXT("It has the file it was typed in"), CodeModel.Source().GetClassSourceFilePath(TypedPath), FilePath);

	TArray<UE::Core::FVersePath> Implementors;
	CodeModel.Query().GatherImplementors(PathOf(TEXT("adopt_subject")), Implementors);
	TestTrue(TEXT("It inherits as the text says"), Implementors.Contains(TypedPath));

	TArray<UE::Core::FVersePath> AllClasses;
	CodeModel.Query().GatherAllClassVersePaths(AllClasses);
	TestTrue(TEXT("It is listed"), AllClasses.Contains(TypedPath));
	TestFalse(TEXT("The class typed away is not"), AllClasses.Contains(PathOf(TEXT("adopt_other"))));
	TestFalse(TEXT("And is not found"), CodeModel.FindClass(PathOf(TEXT("adopt_other"))).IsValid());

	// Typed back: the same node is found again.
	if (TestTrue(TEXT("The original text compiles and is adopted"), AdoptText(CodeModel, FilePath, AdoptSnippet)))
	{
		TestTrue(TEXT("The class typed back is the node held before"), CodeModel.FindClass(PathOf(TEXT("adopt_other"))).Pin() == Other);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAdoptFileFailureTest, "System.VerseCodeModel.AdoptFile.FailedTextIsNotAdopted", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAdoptFileFailureTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAdoptFileTestsPrivate;

	const FTestScope Scope(AdoptSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("adopt_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(PathOf(TEXT("adopt_subject")));
	if (!TestTrue(TEXT("The typed text compiles and is adopted"), AdoptText(CodeModel, FilePath, AdoptSnippet.Replace(*WidthLine, TEXT("\t    Width<public>:int = 9\n")))))
	{
		return false;
	}

	const uint32 Generation = CodeModel.GetProgramGeneration();
	const FTypedText Broken(CodeModel, FilePath, AdoptSnippet.Replace(*WidthLine, TEXT("\t    Width<public>:int = \"nine\"\n")));
	TestTrue(TEXT("The broken text is compiled and fails"), Broken.Program.IsValid() && !Broken.Program->Succeeded());
	TestFalse(TEXT("A model over a failed compile is not adopted from"), Broken.Model.IsValid() && CodeModel.Source().AdoptFileFrom(*Broken.Model, FilePath));
	TestEqual(TEXT("The model keeps the last text it adopted"), ValueText(*Subject, TEXT("Width")), FString(TEXT("9")));
	TestEqual(TEXT("Nothing was taken in"), CodeModel.GetProgramGeneration(), Generation);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAdoptFileAnnouncesTest, "System.VerseCodeModel.AdoptFile.AnnouncesTheClassesItReplaces", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAdoptFileAnnouncesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAdoptFileTestsPrivate;

	const FTestScope Scope(AdoptSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(PathOf(TEXT("adopt_subject")));

	TArray<UE::Core::FVersePath> Announced;
	const FDelegateHandle Handle = CodeModel.Event().OnClassAboutToChange().AddLambda(
		[&Announced](const UE::Core::FVersePath& VersePath)
		{
			Announced.Add(VersePath);
		});

	// A value changed in one class, a class typed away, a class typed in.
	const uint32 Generation = CodeModel.GetProgramGeneration();
	const FString Typed = AdoptSnippet
		.Replace(*WidthLine, TEXT("\t    Width<public>:int = 9\n"))
		.Replace(*OtherDeclaration, TEXT("\tadopt_typed<public> := class<concrete>:\n\t    Count<public>:int = 3\n"));
	const bool bAdopted = AdoptText(CodeModel, FilePath, Typed);
	CodeModel.Event().OnClassAboutToChange().Remove(Handle);
	if (!TestTrue(TEXT("The typed text compiles and is adopted"), bAdopted))
	{
		return false;
	}

	TestTrue(TEXT("The class read again was announced"), Announced.Contains(PathOf(TEXT("adopt_subject"))));
	TestTrue(TEXT("And the class typed away"), Announced.Contains(PathOf(TEXT("adopt_other"))));
	TestTrue(TEXT("And the class typed in, before the model held it"), Announced.Contains(PathOf(TEXT("adopt_typed"))));
	TestEqual(TEXT("Each once"), Announced.Num(), 3);
	TestEqual(TEXT("An adoption is no new program: what is recorded against the model still applies"), CodeModel.GetProgramGeneration(), Generation);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAdoptFileMarkTest, "System.VerseCodeModel.AdoptFile.MarkFileAdopted", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAdoptFileMarkTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAdoptFileTestsPrivate;

	const FTestScope Scope(AdoptSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("adopt_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
	if (!TestTrue(TEXT("The field is edited in the model"), WidthValue.IsValid() && WidthValue->SetValue(7)))
	{
		return false;
	}

	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(PathOf(TEXT("adopt_subject")));
	const uint32 Generation = CodeModel.GetProgramGeneration();

	CodeModel.Source().MarkFileAdopted(FilePath, true);
	TestTrue(TEXT("The file is adopted"), CodeModel.Source().IsFileAdopted(FilePath));
	TestTrue(TEXT("No class was read again: the edit is kept"), Subject->IsModified() && ValueText(*Subject, TEXT("Width")) == TEXT("7"));

	CodeModel.Source().MarkFileAdopted(FilePath, false);
	TestFalse(TEXT("The file is no longer adopted"), CodeModel.Source().IsFileAdopted(FilePath));
	TestTrue(TEXT("Again no class was read: the edit is kept"), Subject->IsModified() && ValueText(*Subject, TEXT("Width")) == TEXT("7"));
	TestEqual(TEXT("Nothing was taken in"), CodeModel.GetProgramGeneration(), Generation);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAdoptFileRemovedTypedClassTest, "System.VerseCodeModel.AdoptFile.RemovedTypedClassIsNotWritten", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAdoptFileRemovedTypedClassTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAdoptFileTestsPrivate;

	const FTestScope Scope(AdoptSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("adopt_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(PathOf(TEXT("adopt_subject")));
	if (!TestTrue(TEXT("The text with a typed class compiles and is adopted"), AdoptText(CodeModel, FilePath, AdoptSnippet + TEXT("\n\tadopt_typed<public> := class<concrete>:\n\t    Count<public>:int = 3\n"))))
	{
		return false;
	}

	// As the undo of that adoption leaves the model: the typed class taken out, the file no longer adopted.
	TestTrue(TEXT("The typed class is taken out"), CodeModel.RemoveClass(PathOf(TEXT("adopt_typed"))).bOk);
	CodeModel.Source().MarkFileAdopted(FilePath, false);

	const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
	TestTrue(TEXT("A field of another class of the file is edited"), WidthValue.IsValid() && WidthValue->SetValue(7));

	FString Regenerated;
	if (TestTrue(TEXT("The file is regenerated: a class no source declares has nothing to take out"), CodeModel.Source().RegenerateClassSourceText(PathOf(TEXT("adopt_subject")), Regenerated)))
	{
		TestFalse(TEXT("Without the typed class"), Regenerated.Contains(TEXT("adopt_typed")));
		TestTrue(TEXT("With the edit"), Regenerated.Replace(TEXT(" "), TEXT("")).Contains(TEXT("Width<public>:int=7")));
		TestTrue(TEXT("And the class the file declares beside it"), Regenerated.Contains(TEXT("adopt_other")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAdoptFileReleaseTest, "System.VerseCodeModel.AdoptFile.Release", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAdoptFileReleaseTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAdoptFileTestsPrivate;

	const FTestScope Scope(AdoptSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("adopt_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(PathOf(TEXT("adopt_subject")));
	const FString Typed = AdoptSnippet
		.Replace(*WidthLine, TEXT("\t    Width<public>:int = 9\n\t    Typed<public>:int = 42\n"))
		.Replace(*OtherDeclaration, TEXT("\tadopt_typed<public> := class<concrete>:\n\t    Extra<public>:int = 3\n"));
	if (!TestTrue(TEXT("The typed text compiles and is adopted"), AdoptText(CodeModel, FilePath, Typed)))
	{
		return false;
	}

	CodeModel.Source().ReleaseAdoptedFile(FilePath);

	TestFalse(TEXT("The file is no longer adopted"), CodeModel.Source().IsFileAdopted(FilePath));
	TestEqual(TEXT("The class reads as the file on disk"), ValueText(*Subject, TEXT("Width")), FString(TEXT("5")));
	TestFalse(TEXT("Without the typed field"), Subject->GetField(TEXT("Typed")).IsValid());
	TestFalse(TEXT("The typed class is forgotten"), CodeModel.Query().HasVersePath(PathOf(TEXT("adopt_typed"))));
	TestTrue(TEXT("The class typed away is back"), CodeModel.FindClass(PathOf(TEXT("adopt_other"))).IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAdoptFileBuildTest, "System.VerseCodeModel.AdoptFile.BuildEndsTheAdoption", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAdoptFileBuildTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAdoptFileTestsPrivate;

	const FTestScope Scope(AdoptSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("adopt_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(PathOf(TEXT("adopt_subject")));
	if (!TestTrue(TEXT("The typed text compiles and is adopted"), AdoptText(CodeModel, FilePath, AdoptSnippet.Replace(*WidthLine, TEXT("\t    Width<public>:int = 5\n\t    Typed<public>:int = 42\n")))))
	{
		return false;
	}

	// A build of the file on disk, which does not have the text: the model reads its own program again, and whoever
	// holds the text adopts it anew.
	if (!TestTrue(TEXT("The file on disk builds"), Scope.Recompile()))
	{
		return false;
	}

	TestFalse(TEXT("The build ends the adoption"), CodeModel.Source().IsFileAdopted(FilePath));
	const TSharedPtr<FVerseCodeModelClass> Rebuilt = CodeModel.FindClass(PathOf(TEXT("adopt_subject"))).Pin();
	TestTrue(TEXT("The class reads as the build has it"), Rebuilt.IsValid() && !Rebuilt->GetField(TEXT("Typed")).IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAdoptFileSaveTest, "System.VerseCodeModel.AdoptFile.SaveGoesToWhoAdopted", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAdoptFileSaveTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAdoptFileTestsPrivate;

	const FTestScope Scope(AdoptSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("adopt_subject"));
	if (!Subject.IsValid())
	{
		return false;
	}

	const UE::Core::FVersePath SubjectPath = PathOf(TEXT("adopt_subject"));
	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(SubjectPath);
	const FTypedText TypedText(CodeModel, FilePath, AdoptSnippet.Replace(*WidthLine, TEXT("\t    Width<public>:int = 5\n\t    Typed<public>:int = 42\n")));
	if (!TestTrue(TEXT("The typed text compiles and is adopted"), TypedText.Compiled() && CodeModel.Source().AdoptFileFrom(*TypedText.Model, FilePath)))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelIntValue> WidthValue = ResolveMutableValueAs<FVerseCodeModelIntValue>(Subject->GetMutableField(TEXT("Width")));
	TestTrue(TEXT("The field is edited"), WidthValue.IsValid() && WidthValue->SetValue(6));

	AddExpectedError(TEXT("nothing is bound to save it"), EAutomationExpectedErrorFlags::Contains, 1);
	TestFalse(TEXT("With nobody to save an adopted file, the save is refused"), CodeModel.Save(SubjectPath));

	// Whoever adopted saves: the file regenerated over its own model, written where the compiler reads it.
	FString Saved;
	CodeModel.Source().OnSaveAdoptedClass().BindLambda(
		[&CodeModel, &TypedText, &Saved](const FString& SavedFilePath, const UE::Core::FVersePath& VersePath)
		{
			return CodeModel.Source().RegenerateClassSourceTextOver(*TypedText.Model, VersePath, Saved)
				&& CodeModel.Source().SaveSourceText(SavedFilePath, Saved);
		});
	const bool bSaved = CodeModel.Save(SubjectPath);
	CodeModel.Source().OnSaveAdoptedClass().Unbind();
	if (!TestTrue(TEXT("The class saves through who adopted its file"), bSaved))
	{
		return false;
	}

	const FString Stripped = UE::VerseCodeModel::Tests::StripWhitespace(Saved);
	TestTrue(TEXT("The save wrote the typed field"), Stripped.Contains(TEXT("Typed<public>:int=42")));
	TestTrue(TEXT("And the UI edit"), Stripped.Contains(TEXT("Width<public>:int=6")));

	// The build of what the save wrote: the program has the text now.
	if (!TestTrue(TEXT("The saved text builds"), Scope.RecompileWithTexts(Saved)))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Rebuilt = CodeModel.FindClass(SubjectPath).Pin();
	if (TestTrue(TEXT("The class is read from the build"), Rebuilt.IsValid()))
	{
		TestEqual(TEXT("With the typed field, now from the program"), ValueText(*Rebuilt, TEXT("Typed")), FString(TEXT("42")));
		TestEqual(TEXT("And the UI's value"), ValueText(*Rebuilt, TEXT("Width")), FString(TEXT("6")));
		TestFalse(TEXT("Nothing is left to write"), Rebuilt->IsModified());
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAdoptFileBodyEditSpellingTest, "System.VerseCodeModel.AdoptFile.BodyEditKeepsTheTypedSpelling", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAdoptFileBodyEditSpellingTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAdoptFileTestsPrivate;
	using UE::VerseCodeModel::FWriter;

	const UE::VerseCodeModel::Tests::FScopedRegenerateBySplicing Splicing(true);

	const FString TypedLf = SpellingSnippet.Replace(*SpellingCallLine, *SpellingTypedCall, ESearchCase::CaseSensitive);
	const TPair<const TCHAR*, FString> TypedTexts[] =
	{
		TPair<const TCHAR*, FString>(TEXT("LF"), TypedLf),
		TPair<const TCHAR*, FString>(TEXT("CRLF"), TypedLf.Replace(TEXT("\n"), TEXT("\r\n"), ESearchCase::CaseSensitive))
	};
	for (const TPair<const TCHAR*, FString>& Typed : TypedTexts)
	{
		const FTestScope Scope(SpellingSnippet);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const int32 DroppedNumBefore = FWriter::GetRegenerateStats().FunctionPrintedNum;
		FString Regenerated;
		const bool bRegenerated = AdoptEditAndRegenerate(*this, Scope, Typed.Value,
			[](FVerseCodeModelClass& Rig)
			{
				const TSharedPtr<FVerseCodeModelArchetypeExpr> Modifier = FindModifierArchetype(Rig);
				const TSharedPtr<FVerseCodeModelArchetypeExpr> Translation = Modifier.IsValid() ? CastNode<FVerseCodeModelArchetypeExpr>(Modifier->FindMutableArgument(TEXT("Translation")).Pin()) : nullptr;
				const TSharedPtr<FVerseCodeModelLiteralExpr> Up = Translation.IsValid() ? CastNode<FVerseCodeModelLiteralExpr>(Translation->FindMutableArgument(TEXT("Up")).Pin()) : nullptr;
				return Up.IsValid() && Up->SetValue(FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(200.0));
			},
			Regenerated);
		if (!bRegenerated)
		{
			return false;
		}

		TestEqual(*FString::Printf(TEXT("%s: only the number changed in the text as typed"), Typed.Key), Regenerated, Typed.Value.Replace(TEXT("190.0"), TEXT("200.0"), ESearchCase::CaseSensitive));
		TestEqual(*FString::Printf(TEXT("%s: no function was printed whole"), Typed.Key), FWriter::GetRegenerateStats().FunctionPrintedNum, DroppedNumBefore);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAdoptFileSameShapeValueTest, "System.VerseCodeModel.AdoptFile.SameShapeValueKeepsTheTypedSpelling", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAdoptFileSameShapeValueTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelAdoptFileTestsPrivate;
	using UE::VerseCodeModel::FWriter;

	const UE::VerseCodeModel::Tests::FScopedRegenerateBySplicing Splicing(true);

	const FTestScope Scope(SpellingSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	// As a panel sets a value: the whole member's text parsed, and put in the place of the member's value.
	const FString Typed = SpellingSnippet.Replace(*SpellingCallLine, *SpellingTypedCall, ESearchCase::CaseSensitive);
	const int32 DroppedNumBefore = FWriter::GetRegenerateStats().FunctionPrintedNum;
	FString Regenerated;
	const bool bRegenerated = AdoptEditAndRegenerate(*this, Scope, Typed,
		[](FVerseCodeModelClass& Rig)
		{
			const TSharedPtr<FVerseCodeModelFunction> Build = Rig.GetMutableFunction(TEXT("Build")).Pin();
			const TSharedPtr<FVerseCodeModelArchetypeExpr> Modifier = FindModifierArchetype(Rig);
			const TSharedPtr<FVerseCodeModelExpr> Value = Modifier.IsValid() ? Build->ParseExpr(TEXT("as_vec{Forward := -384.0, Up := 200.0}")) : nullptr;
			return Value.IsValid() && Modifier->SetArgument(TEXT("Translation"), Value.ToSharedRef());
		},
		Regenerated);
	if (!bRegenerated)
	{
		return false;
	}

	TestEqual(TEXT("Only the number changed in the text as typed"), Regenerated, Typed.Replace(TEXT("190.0"), TEXT("200.0"), ESearchCase::CaseSensitive));
	TestEqual(TEXT("No function was printed whole"), FWriter::GetRegenerateStats().FunctionPrintedNum, DroppedNumBefore);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
