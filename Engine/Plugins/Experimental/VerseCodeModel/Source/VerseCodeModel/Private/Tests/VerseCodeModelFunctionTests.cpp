// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

namespace UE::VerseCodeModel::Tests
{

/** The named function the class itself declares, with any failure already reported. */
static TSharedPtr<FVerseCodeModelFunction> FindOwnFunction(FAutomationTestBase& Test, FVerseCodeModelClass& Class, const TCHAR* FunctionName)
{
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.GetMutableFunction(FunctionName).Pin();
	Test.TestNotNull(*FString::Printf(TEXT("'%s' is declared"), FunctionName), Function.Get());
	return Function;
}

static bool HasFunctionNamed(const TArray<TSharedRef<const FVerseCodeModelFunction>>& Functions, const TCHAR* FunctionName)
{
	return Functions.ContainsByPredicate([FunctionName](const TSharedRef<const FVerseCodeModelFunction>& Function)
		{
			return Function->GetName() == FName(FunctionName);
		});
}

} // namespace UE::VerseCodeModel::Tests

// -----------------------------------------------------------------------------------------------------
// Functions are read off the program with their texts, their access, their override chain and their body, and
// what the model cannot hold - overloads, private inherited members - stays out.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFunctionExtractTest, "System.VerseCodeModel.Function.Extract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFunctionExtractTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		function_base<public> := class:
		    Greet<public>(Name:string)<transacts>:string = "Hi"
		    Count<protected>():int = 1
		    Hidden<private>():int = 0

		function_subject<public> := class(function_base):
		    Count<override>():int = 2
		    Twice(X:int):int = X * 2
		    Value<public>:int = 3

		function_interface<public> := interface:
		    Run<public>():void

		function_overloads<public> := class:
		    Pick(X:int):int = X
		    Pick(X:float):float = X
		    Keep():int = 0

		function_overload_subject<public> := class(function_overloads):
		    Pick<override>(X:int):int = X + 1
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("function_base"));
	const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("function_subject"));
	const TSharedPtr<FVerseCodeModelClass> Interface = Scope.FindSubjectClass(*this, TEXT("function_interface"));
	const TSharedPtr<FVerseCodeModelClass> Overloads = Scope.FindSubjectClass(*this, TEXT("function_overloads"));
	const TSharedPtr<FVerseCodeModelClass> OverloadSubject = Scope.FindSubjectClass(*this, TEXT("function_overload_subject"));
	if (!Base.IsValid() || !Subject.IsValid() || !Interface.IsValid() || !Overloads.IsValid() || !OverloadSubject.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("The subject declares two functions"), Subject->GetFunctions().Num(), 2);
	TestEqual(TEXT("And still one field"), Subject->GetFields().Num(), 1);

	if (const TSharedPtr<FVerseCodeModelFunction> Twice = FindOwnFunction(*this, *Subject, TEXT("Twice")))
	{
		TestEqual(TEXT("Twice is declared here"), Twice->GetOrigin(), EVerseCodeModelMemberOrigin::Declared);
		TestEqual(TEXT("Twice's parameters"), Twice->GetParametersText(), FString(TEXT("(X:int)")));
		TestEqual(TEXT("Twice's return type"), Twice->GetReturnTypeText(), FString(TEXT("int")));
		TestEqual(TEXT("Twice has no call specifier"), Twice->GetCallSpecifiers().Num(), 0);
		TestEqual(TEXT("Twice has a body"), Twice->GetImplementation(), EVerseCodeModelFunctionImplementation::Declared);
		TestEqual(TEXT("Twice takes the default access"), Twice->GetAccess().GetLevel(), EVerseCodeModelAccess::Internal);
		TestFalse(TEXT("Which the source does not state"), Twice->GetAccess().IsExplicit());
		TestTrue(TEXT("Twice's declaration carries its body"), StripWhitespace(Twice->GetDeclarationText()).Contains(TEXT("Twice(X:int):int=X*2")));
		TestFalse(TEXT("Twice is unmodified"), Twice->IsModified());
	}

	if (const TSharedPtr<FVerseCodeModelFunction> Count = FindOwnFunction(*this, *Subject, TEXT("Count")))
	{
		TestEqual(TEXT("Count overrides"), Count->GetOrigin(), EVerseCodeModelMemberOrigin::Override);
		TestTrue(TEXT("Count overrides the base's"), Count->GetOverriddenVersePath().ToString().EndsWith(TEXT("/function_base/Count")));
		TestFalse(TEXT("An override's access is the inherited one"), Count->IsAccessEditable());
	}

	if (const TSharedPtr<FVerseCodeModelFunction> Greet = FindOwnFunction(*this, *Base, TEXT("Greet")))
	{
		TestEqual(TEXT("Greet is public"), Greet->GetAccess().GetLevel(), EVerseCodeModelAccess::Public);
		TestTrue(TEXT("Which the source states"), Greet->GetAccess().IsExplicit());
		TestEqual(TEXT("Greet's parameters"), Greet->GetParametersText(), FString(TEXT("(Name:string)")));
		if (TestEqual(TEXT("Greet has one call specifier"), Greet->GetCallSpecifiers().Num(), 1))
		{
			TestEqual(TEXT("It transacts"), Greet->GetCallSpecifiers()[0], FString(TEXT("transacts")));
		}
	}

	const TArray<TSharedRef<const FVerseCodeModelFunction>> AllOfSubject = Subject->GetFunctions(EVerseCodeModelFieldFilter::All);
	TestEqual(TEXT("Own and inherited, the override in the inherited one's place"), AllOfSubject.Num(), 4);
	TestTrue(TEXT("Greet is inherited"), HasFunctionNamed(AllOfSubject, TEXT("Greet")));

	// Listed though private to the base - its name is taken there - but not overridable.
	TestTrue(TEXT("Hidden is listed"), HasFunctionNamed(AllOfSubject, TEXT("Hidden")));
	TestFalse(TEXT("Hidden cannot be overridden"), Subject->RequestFunctionOverride(TEXT("Hidden")).IsValid());
	TestTrue(TEXT("Greet reads as inherited"), Subject->IsFunctionInherited(TEXT("Greet")));
	TestFalse(TEXT("Count reads as the subject's own"), Subject->IsFunctionInherited(TEXT("Count")));
	TestTrue(TEXT("Greet resolves through the subject"), Subject->GetFunction(TEXT("Greet")).IsValid());

	if (const TSharedPtr<FVerseCodeModelFunction> Run = FindOwnFunction(*this, *Interface, TEXT("Run")))
	{
		TestEqual(TEXT("An interface's function has no body"), Run->GetImplementation(), EVerseCodeModelFunctionImplementation::Missing);
		TestEqual(TEXT("Run's return type"), Run->GetReturnTypeText(), FString(TEXT("void")));
	}

	TestEqual(TEXT("Every overload is modeled"), Overloads->GetFunctions().Num(), 3);
	TestTrue(TEXT("Keep is modeled"), Overloads->GetFunction(TEXT("Keep")).IsValid());
	TestTrue(TEXT("So is Pick"), Overloads->IsNameDeclared(TEXT("Pick")));
	TestTrue(TEXT("Whose name is ambiguous"), Overloads->IsNameAmbiguous(TEXT("Pick")));
	TestFalse(TEXT("Keep's is not"), Overloads->IsNameAmbiguous(TEXT("Keep")));

	TArray<FString> PickSignatures;
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Overloads->GetFunctions())
	{
		if (Function->GetName() == FName(TEXT("Pick")))
		{
			PickSignatures.Add(Function->GetSignature());
		}
	}
	if (TestEqual(TEXT("Two Picks"), PickSignatures.Num(), 2))
	{
		TestFalse(TEXT("Each has a signature"), PickSignatures[0].IsEmpty() || PickSignatures[1].IsEmpty());
		TestNotEqual(TEXT("Which tells them apart"), PickSignatures[0], PickSignatures[1]);
		TestTrue(TEXT("A signature names one overload"), Overloads->GetFunction(TEXT("Pick"), PickSignatures[0]).Pin()->GetSignature() == PickSignatures[0]);
		TestFalse(TEXT("No signature names neither"), Overloads->GetFunction(TEXT("Pick"), FString()).IsValid());
		TestFalse(TEXT("Nor does a wrong one"), Overloads->GetFunction(TEXT("Pick"), TEXT("(X:string)")).IsValid());
	}
	TestFalse(TEXT("The parameters text is not the key once a build has spelled the signature"), Overloads->GetMutableFunction(TEXT("Pick"), TEXT("(X:float)")).IsValid());
	TestTrue(TEXT("An unambiguous name needs no signature"), Overloads->GetFunction(TEXT("Keep"), FString()).IsValid());

	TestEqual(TEXT("The overload subject declares one function"), OverloadSubject->GetFunctions().Num(), 1);
	if (const TSharedPtr<FVerseCodeModelFunction> OverridingPick = FindOwnFunction(*this, *OverloadSubject, TEXT("Pick")))
	{
		TestEqual(TEXT("Which overrides"), OverridingPick->GetOrigin(), EVerseCodeModelMemberOrigin::Override);
		TestEqual(TEXT("The int overload"), OverridingPick->GetParametersText(), FString(TEXT("(X:int)")));
	}
	TestEqual(TEXT("Own and inherited, the override in its overload's place"), OverloadSubject->GetFunctions(EVerseCodeModelFieldFilter::All).Num(), 3);

	const TSharedPtr<FVerseCodeModelFunction> Pasted = Overloads->ImportFunctionVerseText(TEXT("Pick(X:string):string = X")).Pin();
	if (TestNotNull(TEXT("A function of a taken name imports"), Pasted.Get()))
	{
		TestEqual(TEXT("Under a free name rather than as a third overload"), Pasted->GetName().ToString(), FString(TEXT("Pick1")));
	}

	TestTrue(TEXT("An override of an ambiguous name is refused"),
		OverloadSubject->ImportFunctionVerseText(TEXT("Pick<override>(X:float):float = X")).Pin() == nullptr);

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A kept function is renamed and re-qualified in place, removed by taking its declaration out, and whatever
// the model does not hold stays in the source as it was.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFunctionWriteTest, "System.VerseCodeModel.Function.Write", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFunctionWriteTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		function_edit<public> := class:
		    First<public>():int = 1
		    Second():int = 2
		    Third<public>(X:int):int = X
		    Pick(X:int):int = X
		    Pick(X:float):float = X
		    Data<public>:int = 7
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("function_edit"));
	if (!Class.IsValid())
	{
		return false;
	}

	FString Untouched;
	if (!Scope.RegenerateSource(*this, TEXT("function_edit"), Untouched))
	{
		return false;
	}

	TestTrue(TEXT("Both overloads survive a regeneration"), StripWhitespace(Untouched).Contains(TEXT("Pick(X:int):int=X")) && StripWhitespace(Untouched).Contains(TEXT("Pick(X:float):float=X")));
	TestFalse(TEXT("Nothing is modified yet"), Class->IsModified());

	TestFalse(TEXT("A function cannot take a field's name"), Class->RenameFunction(TEXT("First"), TEXT("Data")).bOk);
	TestFalse(TEXT("Nor another function's"), Class->RenameFunction(TEXT("First"), TEXT("Second")).bOk);
	TestFalse(TEXT("Nor can a field take a function's"), Class->RenameField(TEXT("Data"), TEXT("Second")).bOk);
	TestTrue(TEXT("Renames First"), Class->RenameFunction(TEXT("First"), TEXT("Primary")).bOk);
	TestTrue(TEXT("The class is modified"), Class->IsModified());

	if (const TSharedPtr<FVerseCodeModelFunction> Second = FindOwnFunction(*this, *Class, TEXT("Second")))
	{
		TestTrue(TEXT("Second takes an explicit level"), Second->SetAccess(EVerseCodeModelAccess::Public));
	}

	if (const TSharedPtr<FVerseCodeModelFunction> Third = FindOwnFunction(*this, *Class, TEXT("Third")))
	{
		TestTrue(TEXT("Third's level is rewritten"), Third->SetAccess(EVerseCodeModelAccess::Internal));
	}

	TSharedPtr<FVerseCodeModelFunction> PickInt;
	TSharedPtr<FVerseCodeModelFunction> PickFloat;
	for (const TSharedRef<FVerseCodeModelFunction>& Function : Class->GetMutableFunctions())
	{
		if (Function->GetName() == FName(TEXT("Pick")))
		{
			(Function->GetParametersText() == TEXT("(X:int)") ? PickInt : PickFloat) = Function;
		}
	}
	if (!TestNotNull(TEXT("The int overload"), PickInt.Get()) || !TestNotNull(TEXT("The float overload"), PickFloat.Get()))
	{
		return false;
	}

	TestFalse(TEXT("An ambiguous name does not say which overload to rename"), Class->RenameFunction(TEXT("Pick"), TEXT("Chosen")).bOk);
	TestFalse(TEXT("A name the overloads hold is taken, whatever the signature"), Class->RenameFunction(TEXT("Third"), TEXT("Pick")).bOk);
	TestTrue(TEXT("The overload itself does"), Class->RenameFunction(*PickInt, TEXT("PickInt")).bOk);
	TestTrue(TEXT("Which leaves the other one in place"), PickFloat->GetName() == FName(TEXT("Pick")) && !PickFloat->IsModified());
	TestFalse(TEXT("The name is no longer ambiguous"), Class->IsNameAmbiguous(TEXT("Pick")));

	FString Edited;
	if (Scope.RegenerateSource(*this, TEXT("function_edit"), Edited))
	{
		const FString Stripped = StripWhitespace(Edited);
		TestTrue(TEXT("The rename shows"), Stripped.Contains(TEXT("Primary<public>():int=1")));
		TestFalse(TEXT("The old name is gone"), Stripped.Contains(TEXT("First")));
		TestTrue(TEXT("The added specifier shows"), Stripped.Contains(TEXT("Second<public>():int=2")));
		TestTrue(TEXT("The rewritten specifier shows"), Stripped.Contains(TEXT("Third<internal>(X:int):int=X")));
		TestTrue(TEXT("The renamed overload shows"), Stripped.Contains(TEXT("PickInt(X:int):int=X")));
		TestTrue(TEXT("The other overload is untouched"), Stripped.Contains(TEXT("Pick(X:float):float=X")));
		TestTrue(TEXT("So is the field"), Stripped.Contains(TEXT("Data<public>:int=7")));
	}

	TestTrue(TEXT("Removes Second"), Class->RemoveFunction(TEXT("Second")).bOk);
	TestTrue(TEXT("Removes one overload by itself"), Class->RemoveFunction(*PickFloat).bOk);
	TestEqual(TEXT("Three functions remain"), Class->GetFunctions().Num(), 3);

	FString Removed;
	if (Scope.RegenerateSource(*this, TEXT("function_edit"), Removed))
	{
		const FString Stripped = StripWhitespace(Removed);
		TestFalse(TEXT("Second's declaration is gone"), Stripped.Contains(TEXT("Second")));
		TestFalse(TEXT("So is the float overload's"), Stripped.Contains(TEXT("Pick(X:float)")));
		TestTrue(TEXT("Primary stays"), Stripped.Contains(TEXT("Primary<public>():int=1")));
		TestTrue(TEXT("The renamed overload stays"), Stripped.Contains(TEXT("PickInt(X:int):int=X")));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A function copies as the writer would spell it, pastes at the end of another class's body under a free name,
// and an override pastes only onto a function the class inherits.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFunctionImportTest, "System.VerseCodeModel.Function.Import", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFunctionImportTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		using { /Verse.org/Simulation }

		function_paste_source<public> := class:
		    Compute<public>(X:int)<transacts>:int = X + 1
		    Secret<scoped{/vcm_tests}>():int = 9

		function_paste_target<public> := class:
		    Compute():int = 0
		    Data<public>:int = 7

		function_paste_base<public> := class:
		    Run<public>():int = 1

		function_paste_sub<public> := class(function_paste_base):
		    Other():int = 2

		function_paste_interface<public> := interface:
		    Run<public>():void
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Source = Scope.FindSubjectClass(*this, TEXT("function_paste_source"));
	const TSharedPtr<FVerseCodeModelClass> Target = Scope.FindSubjectClass(*this, TEXT("function_paste_target"));
	const TSharedPtr<FVerseCodeModelClass> Sub = Scope.FindSubjectClass(*this, TEXT("function_paste_sub"));
	const TSharedPtr<FVerseCodeModelClass> Interface = Scope.FindSubjectClass(*this, TEXT("function_paste_interface"));
	if (!Source.IsValid() || !Target.IsValid() || !Sub.IsValid() || !Interface.IsValid())
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelFunction> SourceCompute = Source->GetFunction(TEXT("Compute")).Pin();
	if (!TestNotNull(TEXT("Source Compute"), SourceCompute.Get()))
	{
		return false;
	}

	const FString Copied = SourceCompute->ExportVerseText().Get(FString());
	TestTrue(TEXT("The copy spells the declaration"), StripWhitespace(Copied).Contains(TEXT("Compute<public>(X:int)<transacts>:int=X+1")));
	TestTrue(TEXT("The copy carries the file's using lines"), StripWhitespace(Copied).StartsWith(TEXT("using{/Verse.org/Simulation}")));

	TestFalse(TEXT("An expression is not a function"), Target->ImportFunctionVerseText(TEXT("42")).IsValid());
	TestFalse(TEXT("Nor is a field"), Target->ImportFunctionVerseText(TEXT("Count<public>:int = 3")).IsValid());
	TestTrue(TEXT("A function is not a field"), !Target->ImportFieldVerseText(Copied).IsValid());
	TestEqual(TEXT("Nothing was added"), Target->GetFunctions().Num(), 1);
	TestTrue(TEXT("The copy would import"), Target->CanImportFunctionVerseText(Copied).bOk);

	const TSharedPtr<FVerseCodeModelFunction> Imported = Target->ImportFunctionVerseText(Copied).Pin();
	if (!TestNotNull(TEXT("The declaration imported"), Imported.Get()))
	{
		return false;
	}

	TestEqual(TEXT("The taken name gained a suffix"), Imported->GetName().ToString(), FString(TEXT("Compute1")));
	TestEqual(TEXT("Access is public"), Imported->GetAccess().GetLevel(), EVerseCodeModelAccess::Public);
	TestEqual(TEXT("It has a body"), Imported->GetImplementation(), EVerseCodeModelFunctionImplementation::Declared);
	TestEqual(TEXT("Its parameters"), Imported->GetParametersText(), FString(TEXT("(X:int)")));
	if (TestEqual(TEXT("One call specifier"), Imported->GetCallSpecifiers().Num(), 1))
	{
		TestEqual(TEXT("It transacts"), Imported->GetCallSpecifiers()[0], FString(TEXT("transacts")));
	}
	TestEqual(TEXT("Two functions now"), Target->GetFunctions().Num(), 2);
	TestTrue(TEXT("The target is modified"), Target->IsModified());

	FString TargetSource;
	if (Scope.RegenerateSource(*this, TEXT("function_paste_target"), TargetSource))
	{
		const FString Stripped = StripWhitespace(TargetSource);
		TestTrue(TEXT("The source declares the imported function"), Stripped.Contains(TEXT("Compute1<public>(X:int)<transacts>:int=X+1")));
		TestTrue(TEXT("And still the original"), Stripped.Contains(TEXT("Compute():int=0")));
		TestTrue(TEXT("And the field"), Stripped.Contains(TEXT("Data<public>:int=7")));
	}

	TestTrue(TEXT("Renames the added function"), Target->RenameFunction(TEXT("Compute1"), TEXT("Compute2")).bOk);
	TestTrue(TEXT("Re-qualifies it"), Imported->SetAccess(EVerseCodeModelAccess::Internal));
	if (Scope.RegenerateSource(*this, TEXT("function_paste_target"), TargetSource))
	{
		TestTrue(TEXT("Both edits show on the added declaration"), StripWhitespace(TargetSource).Contains(TEXT("Compute2<internal>(X:int)<transacts>:int=X+1")));
	}

	const TSharedPtr<FVerseCodeModelFunction> Plain = Target->ImportFunctionVerseText(TEXT("Plain():int = 1")).Pin();
	if (TestNotNull(TEXT("An unqualified declaration imports"), Plain.Get()))
	{
		TestEqual(TEXT("With the class's default level"), Plain->GetAccess().GetLevel(), EVerseCodeModelAccess::Internal);
		TestFalse(TEXT("Which the text did not state"), Plain->GetAccess().IsExplicit());
		if (Scope.RegenerateSource(*this, TEXT("function_paste_target"), TargetSource))
		{
			TestTrue(TEXT("It is written unqualified"), StripWhitespace(TargetSource).Contains(TEXT("Plain():int=1")));
			TestFalse(TEXT("Not widened to public"), StripWhitespace(TargetSource).Contains(TEXT("Plain<public>")));
		}

		TestTrue(TEXT("Re-qualifies the unqualified one"), Plain->SetAccess(EVerseCodeModelAccess::Private));
		if (Scope.RegenerateSource(*this, TEXT("function_paste_target"), TargetSource))
		{
			TestTrue(TEXT("The chosen level shows"), StripWhitespace(TargetSource).Contains(TEXT("Plain<private>():int=1")));
		}
	}

	const TSharedPtr<const FVerseCodeModelFunction> SourceSecret = Source->GetFunction(TEXT("Secret")).Pin();
	if (TestNotNull(TEXT("Source Secret"), SourceSecret.Get()))
	{
		TestEqual(TEXT("Secret is scoped"), SourceSecret->GetAccess().GetLevel(), EVerseCodeModelAccess::Scoped);
		const FString CopiedSecret = SourceSecret->ExportVerseText().Get(FString());
		TestTrue(TEXT("The copy keeps the module list"), StripWhitespace(CopiedSecret).Contains(TEXT("Secret<scoped{/vcm_tests}>():int=9")));

		const TSharedPtr<FVerseCodeModelFunction> ImportedSecret = Target->ImportFunctionVerseText(CopiedSecret).Pin();
		if (TestNotNull(TEXT("A scoped declaration imports"), ImportedSecret.Get()))
		{
			TestEqual(TEXT("As scoped"), ImportedSecret->GetAccess().GetLevel(), EVerseCodeModelAccess::Scoped);
			TestTrue(TEXT("Whose level can be edited, its module list being recorded"), ImportedSecret->IsAccessEditable());
			if (Scope.RegenerateSource(*this, TEXT("function_paste_target"), TargetSource))
			{
				TestTrue(TEXT("The module list is written as it was"), StripWhitespace(TargetSource).Contains(TEXT("Secret<scoped{/vcm_tests}>():int=9")));
			}
		}
	}

	TestFalse(TEXT("An override of nothing is refused"), Sub->ImportFunctionVerseText(TEXT("Missing<override>():int = 5")).IsValid());
	const TSharedPtr<FVerseCodeModelFunction> Override = Sub->ImportFunctionVerseText(TEXT("Run<override>():int = 5")).Pin();
	if (TestNotNull(TEXT("An override of an inherited function imports"), Override.Get()))
	{
		TestEqual(TEXT("As an override"), Override->GetOrigin(), EVerseCodeModelMemberOrigin::Override);
		TestTrue(TEXT("Of the base's Run"), Override->GetOverriddenVersePath().ToString().EndsWith(TEXT("/function_paste_base/Run")));
		TestFalse(TEXT("A second override is refused"), Sub->ImportFunctionVerseText(TEXT("Run<override>():int = 6")).IsValid());
	}

	FString SubSource;
	if (Scope.RegenerateSource(*this, TEXT("function_paste_sub"), SubSource))
	{
		const FString Stripped = StripWhitespace(SubSource);
		TestTrue(TEXT("The override is declared with <override> alone"), Stripped.Contains(TEXT("Run<override>():int=5")));
		TestTrue(TEXT("After the existing member"), Stripped.Find(TEXT("Other():int=2")) < Stripped.Find(TEXT("Run<override>")));
	}

	const TSharedPtr<FVerseCodeModelFunction> Bodiless = Interface->ImportFunctionVerseText(TEXT("Stop<public>():void")).Pin();
	if (TestNotNull(TEXT("A bodiless declaration imports"), Bodiless.Get()))
	{
		TestEqual(TEXT("Without a body"), Bodiless->GetImplementation(), EVerseCodeModelFunctionImplementation::Missing);
	}

	FString InterfaceSource;
	if (Scope.RegenerateSource(*this, TEXT("function_paste_interface"), InterfaceSource))
	{
		const FString Stripped = StripWhitespace(InterfaceSource);
		TestTrue(TEXT("The interface declares both"), Stripped.Contains(TEXT("Run<public>():void")) && Stripped.Contains(TEXT("Stop<public>():void")));
	}

	const UE::Core::FVersePath PastedClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("function_pasted_class"));
	if (TestTrue(TEXT("A class with a method imports"), CodeModel.Text().ImportClassText(TEXT("function_pasted_class<public> := class:\n    Size<public>:int = 2\n    Grow<public>():int = Size + 1\n"), PastedClassPath).bOk))
	{
		const TSharedPtr<FVerseCodeModelClass> Pasted = CodeModel.FindClass(PastedClassPath).Pin();
		if (TestNotNull(TEXT("The pasted class resolves"), Pasted.Get()))
		{
			TestEqual(TEXT("With its field"), Pasted->GetFields().Num(), 1);
			TestEqual(TEXT("And its method"), Pasted->GetFunctions().Num(), 1);

			FString PastedSource;
			if (TestTrue(TEXT("Its source builds"), CodeModel.Source().RegenerateClassSourceText(PastedClassPath, PastedSource)))
			{
				TestTrue(TEXT("Declaring the method"), StripWhitespace(PastedSource).Contains(TEXT("Grow<public>():int=Size+1")));
			}
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A body with locals, loops, branches, string interpolation and comments comes through extraction, export,
// import and regeneration whole, and what the writer regenerates still compiles.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFunctionComplexBodyTest, "System.VerseCodeModel.Function.ComplexBody", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFunctionComplexBodyTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString Regenerated;
	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT(R"(
			function_body_source<public> := class:
			    Scale<public>:int = 2

			    # Picks a label for a count.
			    Describe<public>(Count:int):string =
			        # Singular and plural read differently.
			        Label := if (Count = 1) then "item" else "items"
			        "{Count} {Label}"

			    Total<public>(Values:[]int)<transacts>:int =
			        var Sum:int = 0
			        for (Value : Values):
			            set Sum += Value * Scale
			        Sum

			    Limit<public>(X:int, Low:int, High:int):int =
			        if (X < Low):
			            Low
			        else if (X > High):
			            High
			        else:
			            X

			    FirstPositive<public>(Values:[]int)<decides><transacts>:int =
			        var Found:?int = false
			        for (Value : Values, not Found?, Value > 0):
			            set Found = option{Value}
			        Found?

			function_body_target<public> := class:
			    Count<public>:int = 0
		)"), { TEXT("/Verse.org/Verse") });

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Source = Scope.FindSubjectClass(*this, TEXT("function_body_source"));
		const TSharedPtr<FVerseCodeModelClass> Target = Scope.FindSubjectClass(*this, TEXT("function_body_target"));
		if (!Source.IsValid() || !Target.IsValid())
		{
			return false;
		}

		TestEqual(TEXT("Four functions"), Source->GetFunctions().Num(), 4);

		if (const TSharedPtr<FVerseCodeModelFunction> Describe = FindOwnFunction(*this, *Source, TEXT("Describe")))
		{
			const FString Body = StripWhitespace(Describe->GetDeclarationText());
			TestTrue(TEXT("Describe keeps its conditional local"), Body.Contains(TEXT("Label:=if(Count=1)then\"item\"else\"items\"")));
			TestTrue(TEXT("And its interpolated result"), Body.Contains(TEXT("\"{Count}{Label}\"")));
			TestTrue(TEXT("And the comment inside its body"), Body.Contains(TEXT("#Singularandpluralreaddifferently.")));
			TestEqual(TEXT("Describe returns a string"), Describe->GetReturnTypeText(), FString(TEXT("string")));
		}

		if (const TSharedPtr<FVerseCodeModelFunction> Total = FindOwnFunction(*this, *Source, TEXT("Total")))
		{
			const FString Body = StripWhitespace(Total->GetDeclarationText());
			TestTrue(TEXT("Total keeps its var"), Body.Contains(TEXT("varSum:int=0")));
			TestTrue(TEXT("And its loop"), Body.Contains(TEXT("for(Value:Values):setSum+=Value*Scale")));
			TestEqual(TEXT("Total's parameters"), Total->GetParametersText(), FString(TEXT("(Values:[]int)")));
			if (TestEqual(TEXT("Total has one specifier"), Total->GetCallSpecifiers().Num(), 1))
			{
				TestEqual(TEXT("It transacts"), Total->GetCallSpecifiers()[0], FString(TEXT("transacts")));
			}
		}

		if (const TSharedPtr<FVerseCodeModelFunction> Limit = FindOwnFunction(*this, *Source, TEXT("Limit")))
		{
			const FString Body = StripWhitespace(Limit->GetDeclarationText());
			TestTrue(TEXT("Limit keeps its branches"), Body.Contains(TEXT("if(X<Low):Low")) && Body.Contains(TEXT("elseif(X>High):High")) && Body.Contains(TEXT("else:X")));
			TestEqual(TEXT("Limit's parameters"), Limit->GetParametersText(), FString(TEXT("(X:int, Low:int, High:int)")));
		}

		if (const TSharedPtr<FVerseCodeModelFunction> FirstPositive = FindOwnFunction(*this, *Source, TEXT("FirstPositive")))
		{
			const FString Body = StripWhitespace(FirstPositive->GetDeclarationText());
			TestTrue(TEXT("FirstPositive keeps its option"), Body.Contains(TEXT("varFound:?int=false")));
			TestTrue(TEXT("And its filtered loop"), Body.Contains(TEXT("for(Value:Values,notFound?,Value>0):setFound=option{Value}")));
			if (TestEqual(TEXT("FirstPositive has two specifiers"), FirstPositive->GetCallSpecifiers().Num(), 2))
			{
				TestEqual(TEXT("Decides first"), FirstPositive->GetCallSpecifiers()[0], FString(TEXT("decides")));
				TestEqual(TEXT("Then transacts"), FirstPositive->GetCallSpecifiers()[1], FString(TEXT("transacts")));
			}
		}

		const TSharedPtr<FVerseCodeModelIntValue> Scale = ResolveMutableValueAs<FVerseCodeModelIntValue>(Source->GetMutableField(TEXT("Scale")));
		if (TestNotNull(TEXT("Scale is an int"), Scale.Get()))
		{
			Scale->SetValue(3);
		}

		FString SourceText;
		if (Scope.RegenerateSource(*this, TEXT("function_body_source"), SourceText))
		{
			const FString Stripped = StripWhitespace(SourceText);
			TestTrue(TEXT("The field edit shows"), Stripped.Contains(TEXT("Scale<public>:int=3")));
			TestTrue(TEXT("Every body is still there"),
				Stripped.Contains(TEXT("for(Value:Values):setSum+=Value*Scale"))
				&& Stripped.Contains(TEXT("elseif(X>High):High"))
				&& Stripped.Contains(TEXT("setFound=option{Value}"))
				&& Stripped.Contains(TEXT("\"{Count}{Label}\"")));
			TestTrue(TEXT("So is the comment above a member"), Stripped.Contains(TEXT("#Picksalabelforacount.")));
		}

		const TSharedPtr<const FVerseCodeModelFunction> SourceTotal = Source->GetFunction(TEXT("Total")).Pin();
		const TSharedPtr<const FVerseCodeModelFunction> SourceFirstPositive = Source->GetFunction(TEXT("FirstPositive")).Pin();
		if (!TestNotNull(TEXT("Source Total"), SourceTotal.Get()) || !TestNotNull(TEXT("Source FirstPositive"), SourceFirstPositive.Get()))
		{
			return false;
		}

		const FString CopiedTotal = SourceTotal->ExportVerseText().Get(FString());
		TestTrue(TEXT("The copy spells the loop"), StripWhitespace(CopiedTotal).Contains(TEXT("for(Value:Values):setSum+=Value*Scale")));
		TestTrue(TEXT("The copy would import"), Target->CanImportFunctionVerseText(CopiedTotal).bOk);

		const TSharedPtr<FVerseCodeModelFunction> ImportedTotal = Target->ImportFunctionVerseText(CopiedTotal).Pin();
		const TSharedPtr<FVerseCodeModelFunction> ImportedFirstPositive = Target->ImportFunctionVerseText(SourceFirstPositive->ExportVerseText().Get(FString())).Pin();
		if (!TestNotNull(TEXT("Total imported"), ImportedTotal.Get()) || !TestNotNull(TEXT("FirstPositive imported"), ImportedFirstPositive.Get()))
		{
			return false;
		}

		TestEqual(TEXT("Imported Total keeps its name"), ImportedTotal->GetName().ToString(), FString(TEXT("Total")));
		TestTrue(TEXT("Imported Total keeps its body"), StripWhitespace(ImportedTotal->GetDeclarationText()).Contains(TEXT("setSum+=Value*Scale")));
		if (TestEqual(TEXT("Imported FirstPositive keeps both specifiers"), ImportedFirstPositive->GetCallSpecifiers().Num(), 2))
		{
			TestEqual(TEXT("Decides first"), ImportedFirstPositive->GetCallSpecifiers()[0], FString(TEXT("decides")));
		}

		// The target's scale is the source's: the imported body names a member the target does not have, so it
		// is given one before the regenerated source is asked to compile.
		TestTrue(TEXT("Adds Scale to the target"), Target->AddField(TEXT("Scale"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(1))).IsValid());

		Scope.RegenerateSource(*this, TEXT("function_body_target"), Regenerated);
	}

	if (Regenerated.IsEmpty())
	{
		return false;
	}

	const FVerseCodeModelTestScope Recompiled = FVerseCodeModelTestScope::MakeWithNativePaths(Regenerated, { TEXT("/Verse.org/Verse") });
	if (!Recompiled.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Target = Recompiled.FindSubjectClass(*this, TEXT("function_body_target"));
	if (!Target.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("The recompiled target declares both functions"), Target->GetFunctions().Num(), 2);
	if (const TSharedPtr<FVerseCodeModelFunction> Total = FindOwnFunction(*this, *Target, TEXT("Total")))
	{
		TestEqual(TEXT("With a body"), Total->GetImplementation(), EVerseCodeModelFunctionImplementation::Declared);
		TestTrue(TEXT("The same body"), StripWhitespace(Total->GetDeclarationText()).Contains(TEXT("for(Value:Values):setSum+=Value*Scale")));
		TestEqual(TEXT("Public, as written"), Total->GetAccess().GetLevel(), EVerseCodeModelAccess::Public);
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// An inherited function is overridden with a stub spelled from the inherited declaration that defers to the
// supertype's, and the override is dropped the way a field's is: forgotten while pending, flagged out once
// written, and kept again when asked for a second time.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFunctionOverrideTest, "System.VerseCodeModel.Function.Override", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFunctionOverrideTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString Regenerated;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			override_base<public> := class:
			    Step<public>(X:int)<transacts>:int = X
			    Try<public>(X:int)<decides>:int = X
			    Label<public>(?Prefix:string)<transacts>:string = Prefix
			    Locked<public><final>():int = 1

			override_subject<public> := class(override_base):
			    Keep():int = 0

			override_written<public> := class(override_base):
			    Step<override>(X:int)<transacts>:int = X + 1

			override_abstract<public> := class<abstract>:
			    Shape<public>():int
			    Reset<public>():void

			override_implementor<public> := class<abstract>(override_abstract):
			    Keep():int = 0
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("override_subject"));
		const TSharedPtr<FVerseCodeModelClass> Written = Scope.FindSubjectClass(*this, TEXT("override_written"));
		const TSharedPtr<FVerseCodeModelClass> Implementor = Scope.FindSubjectClass(*this, TEXT("override_implementor"));
		if (!Subject.IsValid() || !Written.IsValid() || !Implementor.IsValid())
		{
			return false;
		}

		TestFalse(TEXT("A function the class declares cannot be overridden"), Subject->RequestFunctionOverride(TEXT("Keep")).IsValid());
		TestFalse(TEXT("Nor one it does not inherit"), Subject->RequestFunctionOverride(TEXT("Missing")).IsValid());
		const TSharedPtr<const FVerseCodeModelFunction> Locked = Subject->GetFunction(TEXT("Locked")).Pin();
		TestTrue(TEXT("Locked is read as final"), Locked.IsValid() && Locked->IsFinal());
		TestFalse(TEXT("Nor a final one"), Subject->RequestFunctionOverride(TEXT("Locked")).IsValid());

		const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("override_base"));
		const TSharedPtr<FVerseCodeModelFunction> BaseStep = Base.IsValid() ? Base->GetMutableFunction(TEXT("Step")).Pin() : nullptr;
		const TSharedPtr<FVerseCodeModelFunction> BaseTry = Base.IsValid() ? Base->GetMutableFunction(TEXT("Try")).Pin() : nullptr;
		TestTrue(TEXT("A function a subclass overrides cannot be made final"), BaseStep.IsValid() && !BaseStep->CanAddSpecifier(EVerseCodeModelMemberSpecifier::Final).bOk);
		TestTrue(TEXT("One no subclass overrides can"), BaseTry.IsValid() && BaseTry->CanAddSpecifier(EVerseCodeModelMemberSpecifier::Final).bOk);
		TestEqual(TEXT("Nothing was added"), Subject->GetFunctions().Num(), 1);

		const TSharedPtr<FVerseCodeModelFunction> Step = Subject->RequestFunctionOverride(TEXT("Step")).Pin();
		if (TestNotNull(TEXT("Step is overridden"), Step.Get()))
		{
			TestEqual(TEXT("As an override"), Step->GetOrigin(), EVerseCodeModelMemberOrigin::Override);
			TestTrue(TEXT("Pending until saved"), Step->IsOverridePending());
			TestTrue(TEXT("Of the base's Step"), Step->GetOverriddenVersePath().ToString().EndsWith(TEXT("/override_base/Step")));
			TestEqual(TEXT("With the inherited access"), Step->GetAccess().GetLevel(), EVerseCodeModelAccess::Public);
			TestTrue(TEXT("Deferring to the supertype"), StripWhitespace(Step->GetDeclarationText()).Contains(TEXT("Step<override>(X:int)<transacts>:int=(super:)Step(X)")));
			TestFalse(TEXT("No longer inherited"), Subject->IsFunctionInherited(TEXT("Step")));
			TestTrue(TEXT("A second request answers with the pending override"), Subject->RequestFunctionOverride(TEXT("Step")).Pin() == Step);

			const EVerseCodeModelMemberSpecifier Final = EVerseCodeModelMemberSpecifier::Final;
			TestFalse(TEXT("The override has no final to take off"), Step->CanRemoveSpecifier(Final).bOk);
			TestTrue(TEXT("It can be made final"), Step->CanAddSpecifier(Final).bOk);
			TestTrue(TEXT("And is"), Step->AddSpecifier(Final).bOk && Step->IsFinal() && Step->HasSpecifier(Final) && Step->GetSpecifiers().Num() == 1);
			TestTrue(TEXT("Written on its name"), StripWhitespace(Step->GetDeclarationText()).Contains(TEXT("Step<override><final>(X:int)")));
			TestTrue(TEXT("Making it final again is accepted"), Step->AddSpecifier(Final).bOk && Step->GetSpecifiers().Num() == 1);
			TestTrue(TEXT("Its final can be taken off"), Step->CanRemoveSpecifier(Final).bOk && Step->RemoveSpecifier(Final).bOk && !Step->IsFinal());
			TestFalse(TEXT("And is gone from its name"), Step->GetDeclarationText().Contains(TEXT("final")));
			TestTrue(TEXT("Its override stays"), StripWhitespace(Step->GetDeclarationText()).Contains(TEXT("Step<override>(X:int)")));
			TestFalse(TEXT("Not twice"), Step->RemoveSpecifier(Final).bOk);
		}

		const TSharedPtr<FVerseCodeModelFunction> Try = Subject->RequestFunctionOverride(TEXT("Try")).Pin();
		if (TestNotNull(TEXT("Try is overridden"), Try.Get()))
		{
			TestTrue(TEXT("A decides function is called with brackets"), StripWhitespace(Try->GetDeclarationText()).Contains(TEXT("Try<override>(X:int)<decides>:int=(super:)Try[X]")));
		}

		const TSharedPtr<FVerseCodeModelFunction> Label = Subject->RequestFunctionOverride(TEXT("Label")).Pin();
		if (TestNotNull(TEXT("Label is overridden"), Label.Get()))
		{
			TestTrue(TEXT("A named parameter is forwarded by name"), StripWhitespace(Label->GetDeclarationText()).Contains(TEXT("(super:)Label(?Prefix:=Prefix)")));
		}

		TestTrue(TEXT("The pending override of Step is dropped"), Subject->ClearFunctionOverride(TEXT("Step")).IsValid());
		TestTrue(TEXT("Step is inherited again"), Subject->IsFunctionInherited(TEXT("Step")));
		TestFalse(TEXT("There is no override of Step left to drop"), Subject->ClearFunctionOverride(TEXT("Step")).IsValid());
		TestEqual(TEXT("Keep, Try and Label remain"), Subject->GetFunctions().Num(), 3);

		const TSharedPtr<const FVerseCodeModelFunction> WrittenStep = Written->ClearFunctionOverride(TEXT("Step")).Pin();
		if (TestNotNull(TEXT("The written override of Step is dropped"), WrittenStep.Get()))
		{
			TestTrue(TEXT("Flagged to come out"), WrittenStep->IsDeclarationRemoved());
			TestFalse(TEXT("A declaration coming out takes no specifier"), WrittenStep->CanAddSpecifier(EVerseCodeModelMemberSpecifier::Final).bOk);
			TestTrue(TEXT("Which modifies the class"), Written->IsModified());
			TestTrue(TEXT("The dropped override stands in the inherited one's place until the save"), HasFunctionNamed(Written->GetFunctions(EVerseCodeModelFieldFilter::All), TEXT("Step")));

			FString WrittenSource;
			if (Scope.RegenerateSource(*this, TEXT("override_written"), WrittenSource))
			{
				TestFalse(TEXT("The source no longer declares it"), StripWhitespace(WrittenSource).Contains(TEXT("Step<override>")));
			}

			const TSharedPtr<FVerseCodeModelFunction> Kept = Written->RequestFunctionOverride(TEXT("Step")).Pin();
			TestTrue(TEXT("Asking again keeps the written declaration"), Kept.Get() == WrittenStep.Get());
			TestFalse(TEXT("Which is no longer flagged"), WrittenStep->IsDeclarationRemoved());
			TestFalse(TEXT("And leaves the class as it was"), Written->IsModified());
			if (Scope.RegenerateSource(*this, TEXT("override_written"), WrittenSource))
			{
				TestTrue(TEXT("The source keeps the original body"), StripWhitespace(WrittenSource).Contains(TEXT("Step<override>(X:int)<transacts>:int=X+1")));
			}
		}

		// Taken before the implementor's overrides, one of which is bodiless on purpose and would not compile.
		Scope.RegenerateSource(*this, TEXT("override_subject"), Regenerated);

		const TSharedPtr<FVerseCodeModelFunction> Reset = Implementor->RequestFunctionOverride(TEXT("Reset")).Pin();
		if (TestNotNull(TEXT("Reset is overridden"), Reset.Get()))
		{
			TestEqual(TEXT("With a body, there being nothing to defer to"), Reset->GetImplementation(), EVerseCodeModelFunctionImplementation::Declared);
			TestTrue(TEXT("An empty one"), StripWhitespace(Reset->GetDeclarationText()).Contains(TEXT("Reset<override>():void=")));
		}

		const TSharedPtr<FVerseCodeModelFunction> Shape = Implementor->RequestFunctionOverride(TEXT("Shape")).Pin();
		if (TestNotNull(TEXT("Shape is overridden"), Shape.Get()))
		{
			TestEqual(TEXT("Without a body, there being no value to stand in for the result"), Shape->GetImplementation(), EVerseCodeModelFunctionImplementation::Missing);
		}
	}

	if (Regenerated.IsEmpty())
	{
		return false;
	}

	const FVerseCodeModelTestScope Recompiled(Regenerated);
	if (!Recompiled.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Subject = Recompiled.FindSubjectClass(*this, TEXT("override_subject")))
	{
		TestEqual(TEXT("The recompiled subject declares Keep, Try and Label"), Subject->GetFunctions().Num(), 3);
		if (const TSharedPtr<FVerseCodeModelFunction> Try = FindOwnFunction(*this, *Subject, TEXT("Try")))
		{
			TestEqual(TEXT("Try is an override once compiled"), Try->GetOrigin(), EVerseCodeModelMemberOrigin::Override);
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A parametric function is a member like any other; a getter, a setter and an extension method are not, and
// the source keeps them as they were through a write.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFunctionKindsTest, "System.VerseCodeModel.Function.Kinds", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFunctionKindsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT(R"(
		function_kinds<public> := class:
		    Identity<public>(X:t where t:type):t = X
		    var Guarded<public><getter(GetGuarded)><setter(SetGuarded)>:int
		    GetGuarded(:accessor)<transacts>:int = 0
		    SetGuarded(:accessor, :int)<transacts>:void = false
		    Plain<public>():int = 0

		(Target:function_kinds).Extended<public>():int = 1
	)"), { TEXT("/Verse.org/Verse") });

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("function_kinds"));
	if (!Class.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("Identity and Plain are members; the accessors and the extension are not"), Class->GetFunctions().Num(), 2);
	TestFalse(TEXT("A getter is not a member"), Class->GetFunction(TEXT("GetGuarded")).IsValid());
	TestFalse(TEXT("Nor a setter"), Class->GetFunction(TEXT("SetGuarded")).IsValid());
	TestFalse(TEXT("Nor an extension method"), Class->GetFunction(TEXT("Extended")).IsValid());

	if (const TSharedPtr<const FVerseCodeModelField> Guarded = Class->GetField(TEXT("Guarded")).Pin())
	{
		TestTrue(TEXT("The field they serve is read as having accessors"), Guarded->HasAccessors());
	}

	if (const TSharedPtr<FVerseCodeModelFunction> Identity = FindOwnFunction(*this, *Class, TEXT("Identity")))
	{
		TestEqual(TEXT("Identity's parameters carry the where clause"), Identity->GetParametersText(), FString(TEXT("(X:t where t:type)")));
		TestEqual(TEXT("Identity's return type"), Identity->GetReturnTypeText(), FString(TEXT("t")));
		TestFalse(TEXT("Identity has a signature"), Identity->GetSignature().IsEmpty());
		TestTrue(TEXT("Identity renames"), Class->RenameFunction(*Identity, TEXT("Same")).bOk);
	}

	FString Regenerated;
	if (Scope.RegenerateSource(*this, TEXT("function_kinds"), Regenerated))
	{
		const FString Stripped = StripWhitespace(Regenerated);
		TestTrue(TEXT("The rename shows with the where clause intact"), Stripped.Contains(TEXT("Same<public>(X:twheret:type):t=X")));
		TestFalse(TEXT("The old name is gone"), Stripped.Contains(TEXT("Identity")));
		TestTrue(TEXT("The getter is untouched"), Stripped.Contains(TEXT("GetGuarded(:accessor)<transacts>:int=0")));
		TestTrue(TEXT("So is the setter"), Stripped.Contains(TEXT("SetGuarded(:accessor,:int)<transacts>:void=false")));
		TestTrue(TEXT("And the field that names them"), Stripped.Contains(TEXT("varGuarded<public><getter(GetGuarded)><setter(SetGuarded)>:int")));
		TestTrue(TEXT("And the extension method"), Stripped.Contains(TEXT("(Target:function_kinds).Extended<public>():int=1")));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A declaration is replaced whole from new text and written in its own place, under the same member object;
// text that would change the name, the override relationship or make the function native is refused.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFunctionReplaceTest, "System.VerseCodeModel.Function.Replace", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFunctionReplaceTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString Regenerated;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			replace_subject<public> := class:
			    First<public>():int = 1
			    Middle(X:int):int = X
			    Last():int = 3

			replace_sub<public> := class(replace_subject):
			    Middle<override>(X:int):int = X + 1
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("replace_subject"));
		const TSharedPtr<FVerseCodeModelClass> Sub = Scope.FindSubjectClass(*this, TEXT("replace_sub"));
		if (!Subject.IsValid() || !Sub.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelFunction> Middle = FindOwnFunction(*this, *Subject, TEXT("Middle"));
		const TSharedPtr<FVerseCodeModelFunction> First = FindOwnFunction(*this, *Subject, TEXT("First"));
		const TSharedPtr<FVerseCodeModelFunction> Last = FindOwnFunction(*this, *Subject, TEXT("Last"));
		const TSharedPtr<FVerseCodeModelFunction> SubMiddle = FindOwnFunction(*this, *Sub, TEXT("Middle"));
		if (!Middle.IsValid() || !First.IsValid() || !Last.IsValid() || !SubMiddle.IsValid())
		{
			return false;
		}

		TestTrue(TEXT("Middle takes a new body"), Middle->SetDeclarationText(TEXT("Middle(X:int):int = X * 2")));
		TestTrue(TEXT("The declaration is the new one"), StripWhitespace(Middle->GetDeclarationText()).Contains(TEXT("Middle(X:int):int=X*2")));
		TestTrue(TEXT("Middle is modified"), Middle->IsModified());
		TestTrue(TEXT("So is the class"), Subject->IsModified());
		TestTrue(TEXT("Under the same object"), Subject->GetMutableFunction(TEXT("Middle")).Pin() == Middle);
		TestEqual(TEXT("Still three functions"), Subject->GetFunctions().Num(), 3);

		TestFalse(TEXT("Another name is refused"), Middle->SetDeclarationText(TEXT("Other(X:int):int = X")));
		TestFalse(TEXT("Two declarations are refused"), Middle->SetDeclarationText(TEXT("Middle():int = 1\nLast():int = 2")));
		TestFalse(TEXT("An expression is refused"), Middle->SetDeclarationText(TEXT("42")));
		TestFalse(TEXT("<override> on a declaration of its own is refused"), Middle->SetDeclarationText(TEXT("Middle<override>(X:int):int = X")));
		TestFalse(TEXT("A native declaration is refused"), Middle->SetDeclarationText(TEXT("Middle(X:int)<native>:int")));
		TestTrue(TEXT("A refusal leaves the declaration as it was"), StripWhitespace(Middle->GetDeclarationText()).Contains(TEXT("Middle(X:int):int=X*2")));

		TestTrue(TEXT("First states a level"), First->SetDeclarationText(TEXT("First<internal>():int = 10")));
		TestEqual(TEXT("Which the model takes"), First->GetAccess().GetLevel(), EVerseCodeModelAccess::Internal);
		TestTrue(TEXT("Last takes a parameter and states no level"), Last->SetDeclarationText(TEXT("Last(Y:int):int = Y + 30")));
		TestEqual(TEXT("The parameters are the new ones"), Last->GetParametersText(), FString(TEXT("(Y:int)")));
		TestEqual(TEXT("And the level is kept"), Last->GetAccess().GetLevel(), EVerseCodeModelAccess::Internal);

		TestFalse(TEXT("An override has to say so"), SubMiddle->SetDeclarationText(TEXT("Middle(X:int):int = X + 2")));
		TestTrue(TEXT("And then it replaces"), SubMiddle->SetDeclarationText(TEXT("Middle<override>(X:int):int = X + 2")));

		const TSharedPtr<FVerseCodeModelFunction> Extra = Subject->ImportFunctionVerseText(TEXT("Extra():int = 1")).Pin();
		if (TestNotNull(TEXT("An added function"), Extra.Get()))
		{
			TestTrue(TEXT("Takes new text too"), Extra->SetDeclarationText(TEXT("Extra():int = 2")));
		}

		if (Scope.RegenerateSource(*this, TEXT("replace_subject"), Regenerated))
		{
			const FString Stripped = StripWhitespace(Regenerated);
			const int32 FirstAt = Stripped.Find(TEXT("First<internal>():int=10"));
			const int32 MiddleAt = Stripped.Find(TEXT("Middle(X:int):int=X*2"));
			const int32 LastAt = Stripped.Find(TEXT("Last(Y:int):int=Y+30"));
			TestTrue(TEXT("Each replaced declaration is written"), FirstAt != INDEX_NONE && MiddleAt != INDEX_NONE && LastAt != INDEX_NONE);
			TestTrue(TEXT("In its own place"), FirstAt < MiddleAt && MiddleAt < LastAt);
			TestFalse(TEXT("The old First is gone"), Stripped.Contains(TEXT("First<public>")));
			TestFalse(TEXT("So is the old Last"), Stripped.Contains(TEXT("Last():int=3")));
			TestTrue(TEXT("The added function carries its new text"), Stripped.Contains(TEXT("Extra():int=2")));
			TestFalse(TEXT("And only that"), Stripped.Contains(TEXT("Extra():int=1")));
		}

		FString SubSource;
		if (Scope.RegenerateSource(*this, TEXT("replace_sub"), SubSource))
		{
			TestTrue(TEXT("The override keeps <override> with its new body"), StripWhitespace(SubSource).Contains(TEXT("Middle<override>(X:int):int=X+2")));
		}
	}

	if (Regenerated.IsEmpty())
	{
		return false;
	}

	const FVerseCodeModelTestScope Recompiled(Regenerated);
	if (!Recompiled.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Subject = Recompiled.FindSubjectClass(*this, TEXT("replace_subject")))
	{
		if (const TSharedPtr<FVerseCodeModelFunction> Last = FindOwnFunction(*this, *Subject, TEXT("Last")))
		{
			TestEqual(TEXT("The recompiled Last has the new parameters"), Last->GetParametersText(), FString(TEXT("(Y:int)")));
			TestFalse(TEXT("And is unmodified"), Last->IsModified());
		}
		if (const TSharedPtr<FVerseCodeModelFunction> Middle = FindOwnFunction(*this, *Subject, TEXT("Middle")))
		{
			TestTrue(TEXT("The recompiled Middle has the new body"), StripWhitespace(Middle->GetDeclarationText()).Contains(TEXT("Middle(X:int):int=X*2")));
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFunctionBodyTextTest, "System.VerseCodeModel.Function.BodyText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFunctionBodyTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	FString Regenerated;
	{
		const FVerseCodeModelTestScope Scope(TEXT(R"(
			body_subject<public> := class:
			    Single(X:int):int = X + 1

			    Block<public>(Values:[]int):int =
			        var Sum:int = 0
			        for (Value : Values):
			            set Sum += Value
			        Sum

			body_contract<public> := interface:
			    Open<public>():void
		)"));

		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Subject = Scope.FindSubjectClass(*this, TEXT("body_subject"));
		const TSharedPtr<FVerseCodeModelClass> Contract = Scope.FindSubjectClass(*this, TEXT("body_contract"));
		if (!Subject.IsValid() || !Contract.IsValid())
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelFunction> Single = FindOwnFunction(*this, *Subject, TEXT("Single"));
		const TSharedPtr<FVerseCodeModelFunction> Block = FindOwnFunction(*this, *Subject, TEXT("Block"));
		const TSharedPtr<FVerseCodeModelFunction> Open = FindOwnFunction(*this, *Contract, TEXT("Open"));
		if (!Single.IsValid() || !Block.IsValid() || !Open.IsValid())
		{
			return false;
		}

		TestEqual(TEXT("A one-expression body"), StripWhitespace(Single->GetBodyText()), FString(TEXT("X+1")));
		TestEqual(TEXT("A block body, statements only"), StripWhitespace(Block->GetBodyText()), FString(TEXT("varSum:int=0for(Value:Values):setSum+=ValueSum")));
		TestFalse(TEXT("The signature is not in the body"), Block->GetBodyText().Contains(TEXT("Block")));
		TestTrue(TEXT("The block spans lines"), Block->GetBodyText().Contains(TEXT("\n")));
		TestTrue(TEXT("A signature alone has no body"), Open->GetBodyText().IsEmpty());

		TestTrue(TEXT("Single takes a new expression"), Single->SetBodyText(TEXT("X * 2")));
		TestTrue(TEXT("Under the same signature"), StripWhitespace(Single->GetDeclarationText()).Contains(TEXT("Single(X:int):int=X*2")));
		TestEqual(TEXT("Which the body reads back"), StripWhitespace(Single->GetBodyText()), FString(TEXT("X*2")));
		TestEqual(TEXT("The parameters are untouched"), Single->GetParametersText(), FString(TEXT("(X:int)")));
		TestTrue(TEXT("Single is modified"), Single->IsModified());

		TestTrue(TEXT("Block takes one expression for its block"), Block->SetBodyText(TEXT("Values.Length")));
		TestTrue(TEXT("Keeping its access and parameters"), StripWhitespace(Block->GetDeclarationText()).Contains(TEXT("Block<public>(Values:[]int):int=Values.Length")));

		TestTrue(TEXT("Single takes a block"), Single->SetBodyText(TEXT("Doubled := X * 2\nDoubled + 1")));
		TestEqual(TEXT("Both statements, in order"), StripWhitespace(Single->GetBodyText()), FString(TEXT("Doubled:=X*2Doubled+1")));
		TestTrue(TEXT("Laid out under the signature"), Single->GetDeclarationText().Contains(TEXT("\n")));

		TestFalse(TEXT("Text that is not Verse is refused"), Single->SetBodyText(TEXT("if (")));
		TestEqual(TEXT("And leaves the body as it was"), StripWhitespace(Single->GetBodyText()), FString(TEXT("Doubled:=X*2Doubled+1")));
		TestFalse(TEXT("A signature alone takes no body"), Open->SetBodyText(TEXT("1")));

		if (!Scope.RegenerateSource(*this, TEXT("body_subject"), Regenerated))
		{
			return false;
		}
	}

	const FVerseCodeModelTestScope Recompiled(Regenerated);
	if (!Recompiled.ReportCompiled(*this))
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Subject = Recompiled.FindSubjectClass(*this, TEXT("body_subject")))
	{
		if (const TSharedPtr<FVerseCodeModelFunction> Single = FindOwnFunction(*this, *Subject, TEXT("Single")))
		{
			TestEqual(TEXT("The recompiled Single has the block"), StripWhitespace(Single->GetBodyText()), FString(TEXT("Doubled:=X*2Doubled+1")));
			TestFalse(TEXT("And is unmodified"), Single->IsModified());
		}
		if (const TSharedPtr<FVerseCodeModelFunction> Block = FindOwnFunction(*this, *Subject, TEXT("Block")))
		{
			TestEqual(TEXT("The recompiled Block has the expression"), StripWhitespace(Block->GetBodyText()), FString(TEXT("Values.Length")));
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A declaration's text read with no function to ask: each part as the text spells it, and text that is
// not one function declaration is refused.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFunctionParseDeclarationTextTest, "System.VerseCodeModel.Function.ParseDeclarationText", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFunctionParseDeclarationTextTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const TOptional<FVerseCodeModelFunctionDeclarationText> Full = FVerseCodeModelFunction::ParseDeclarationText(
		TEXT("Scale<override><public>(Count:int, Factor:float)<transacts><decides>:float =\n    Doubled := Count * 2\n    Doubled * Factor"));
	if (TestTrue(TEXT("A full declaration parses"), Full.IsSet()))
	{
		TestEqual(TEXT("The name is read"), Full->Name, FString(TEXT("Scale")));
		TestEqual(TEXT("The words on the name are read in order"), FString::Join(Full->NameSpecifiers, TEXT(",")), FString(TEXT("override,public")));
		TestEqual(TEXT("The parameter list is read with its parentheses"), StripWhitespace(Full->ParametersText), FString(TEXT("(Count:int,Factor:float)")));
		TestEqual(TEXT("The words on the parameter list are read in order"), FString::Join(Full->CallSpecifiers, TEXT(",")), FString(TEXT("transacts,decides")));
		TestEqual(TEXT("The return type is read"), Full->ReturnTypeText, FString(TEXT("float")));
		TestEqual(TEXT("The body is read as its statements"), StripWhitespace(Full->BodyText), FString(TEXT("Doubled:=Count*2Doubled*Factor")));
	}

	const TOptional<FVerseCodeModelFunctionDeclarationText> Bare = FVerseCodeModelFunction::ParseDeclarationText(TEXT("Refresh():void"));
	if (TestTrue(TEXT("A signature alone parses"), Bare.IsSet()))
	{
		TestEqual(TEXT("Its name is read"), Bare->Name, FString(TEXT("Refresh")));
		TestTrue(TEXT("It has no word on its name"), Bare->NameSpecifiers.IsEmpty());
		TestTrue(TEXT("It has no word on its parameter list"), Bare->CallSpecifiers.IsEmpty());
		TestEqual(TEXT("Its return type is read"), Bare->ReturnTypeText, FString(TEXT("void")));
		TestTrue(TEXT("It has no body"), Bare->BodyText.IsEmpty());
	}

	TestFalse(TEXT("A field declaration is refused"), FVerseCodeModelFunction::ParseDeclarationText(TEXT("Count<public>:int = 1")).IsSet());
	TestFalse(TEXT("An expression is refused"), FVerseCodeModelFunction::ParseDeclarationText(TEXT("Count + 1")).IsSet());
	TestFalse(TEXT("Text that does not parse is refused"), FVerseCodeModelFunction::ParseDeclarationText(TEXT("Scale(Count:int:")).IsSet());
	TestFalse(TEXT("Empty text is refused"), FVerseCodeModelFunction::ParseDeclarationText(FString()).IsSet());

	return true;
}

#endif // WITH_AUTOMATION_TESTS
