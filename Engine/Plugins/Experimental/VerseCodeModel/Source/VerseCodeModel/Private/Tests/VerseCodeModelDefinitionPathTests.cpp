// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelDefinitionPathTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

FString MemberPath(const TCHAR* ClassName, const TCHAR* MemberName)
{
	return MakeChildVersePath(FTestScope::MakeTestVersePath(ClassName), MemberName).ToString();
}

// Every path goes into the report as well as into an assertion, so a failure shows what the compiler or the model
// actually gave rather than only that it differs.
void ReportMember(FAutomationTestBase& Test, const FString& What, const FVerseCodeModelMember& Member)
{
	const FVerseCodeModelFunction* Function = CastNode<FVerseCodeModelFunction>(&Member);
	Test.AddInfo(FString::Printf(TEXT("%s: VersePath '%s', OverriddenVersePath '%s'%s"),
		*What,
		*Member.GetVersePath().ToString(),
		*Member.GetOverriddenVersePath().ToString(),
		Function != nullptr ? *FString::Printf(TEXT(", Signature '%s'"), *Function->GetSignature()) : TEXT("")));
}

void TestOverrideIdentity(FAutomationTestBase& Test, const FString& What, const FVerseCodeModelMember& Member, const TCHAR* OwnClass, const TCHAR* Name)
{
	ReportMember(Test, What, Member);
	Test.TestEqual(*FString::Printf(TEXT("%s: its own path names the class declaring it"), *What), Member.GetVersePath().ToString(), MemberPath(OwnClass, Name));
	Test.TestEqual(*FString::Printf(TEXT("%s: the overridden path names the base's declaration"), *What), Member.GetOverriddenVersePath().ToString(), MemberPath(TEXT("defpath_base"), Name));
}

const TCHAR* Snippet = TEXT(R"(
	defpath_base<public> := class:
	    X<public>:int = 1
	    Run<public>():int = 1
	    Pick<public>(A:int):int = A
	    Pick<public>(A:float):float = A

	defpath_derived<public> := class(defpath_base):
	    X<override>:int = 2
	    Run<override>():int = 2

	defpath_requester<public> := class(defpath_base):
	    Other<public>:int = 0
)");

}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelDefinitionPathIdentityTest, "System.VerseCodeModel.DefinitionPath.Identity", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelDefinitionPathIdentityTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelDefinitionPathTestsPrivate;

	const FTestScope Scope(Snippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("defpath_base"));
	const TSharedPtr<FVerseCodeModelClass> Derived = Scope.FindSubjectClass(*this, TEXT("defpath_derived"));
	const TSharedPtr<FVerseCodeModelClass> Requester = Scope.FindSubjectClass(*this, TEXT("defpath_requester"));
	if (!Base.IsValid() || !Derived.IsValid() || !Requester.IsValid())
	{
		return false;
	}

	// Overrides as the compiler extracts them from source.
	if (const TSharedPtr<FVerseCodeModelField> X = Derived->GetMutableField(TEXT("X")).Pin(); TestNotNull(TEXT("defpath_derived declares X"), X.Get()))
	{
		TestOverrideIdentity(*this, TEXT("Extracted field override"), *X, TEXT("defpath_derived"), TEXT("X"));
	}

	if (const TSharedPtr<FVerseCodeModelFunction> Run = Derived->GetMutableFunction(TEXT("Run")).Pin(); TestNotNull(TEXT("defpath_derived declares Run"), Run.Get()))
	{
		TestOverrideIdentity(*this, TEXT("Extracted function override"), *Run, TEXT("defpath_derived"), TEXT("Run"));
	}

	// Overloads: two declarations of one name in one class.
	TArray<TSharedRef<const FVerseCodeModelFunction>> Picks = Base->GetFunctions();
	Picks.RemoveAll([](const TSharedRef<const FVerseCodeModelFunction>& Function) { return Function->GetName() != FName(TEXT("Pick")); });
	if (TestEqual(TEXT("defpath_base declares two Pick overloads"), Picks.Num(), 2))
	{
		ReportMember(*this, TEXT("Overload 1"), *Picks[0]);
		ReportMember(*this, TEXT("Overload 2"), *Picks[1]);
		TestEqual(TEXT("The overloads share one Verse path"), Picks[0]->GetVersePath().ToString(), MemberPath(TEXT("defpath_base"), TEXT("Pick")));
		TestEqual(TEXT("The overloads share one Verse path"), Picks[1]->GetVersePath().ToString(), MemberPath(TEXT("defpath_base"), TEXT("Pick")));
		TestNotEqual(TEXT("The signature tells the overloads apart"), Picks[0]->GetSignature(), Picks[1]->GetSignature());
	}

	// Overrides as the model makes them before any build has seen them.
	if (const TSharedPtr<FVerseCodeModelField> X = Requester->RequestFieldOverride(TEXT("X")).Pin(); TestNotNull(TEXT("A field override can be requested"), X.Get()))
	{
		TestOverrideIdentity(*this, TEXT("Requested field override"), *X, TEXT("defpath_requester"), TEXT("X"));
	}

	if (const TSharedPtr<FVerseCodeModelFunction> Run = Requester->RequestFunctionOverride(TEXT("Run")).Pin(); TestNotNull(TEXT("A function override can be requested"), Run.Get()))
	{
		TestOverrideIdentity(*this, TEXT("Requested function override"), *Run, TEXT("defpath_requester"), TEXT("Run"));
	}

	// A rename: the member's own path follows its name; its source path stays the compiled declaration's, and the
	// overrides renamed with it point at the new path.
	if (const TSharedPtr<FVerseCodeModelField> X = Base->GetMutableField(TEXT("X")).Pin();
		TestNotNull(TEXT("defpath_base declares X"), X.Get()) && TestTrue(TEXT("Renames X"), Base->RenameField(TEXT("X"), TEXT("Z")).bOk))
	{
		ReportMember(*this, TEXT("Renamed base field"), *X);
		TestEqual(TEXT("Renamed: its own path follows its name"), X->GetVersePath().ToString(), MemberPath(TEXT("defpath_base"), TEXT("Z")));
		TestEqual(TEXT("Renamed: its source path is the compiled declaration's"), X->GetSourceVersePath().ToString(), MemberPath(TEXT("defpath_base"), TEXT("X")));
		TestTrue(TEXT("Renamed: at both paths"),
			X->IsAtVersePath(MakeChildVersePath(FTestScope::MakeTestVersePath(TEXT("defpath_base")), TEXT("Z")))
			&& X->IsAtVersePath(MakeChildVersePath(FTestScope::MakeTestVersePath(TEXT("defpath_base")), TEXT("X"))));

		const TSharedPtr<FVerseCodeModelField> Override = Derived->GetMutableField(TEXT("Z")).Pin();
		if (TestNotNull(TEXT("The subclass's override is renamed with it"), Override.Get()))
		{
			ReportMember(*this, TEXT("Renamed override"), *Override);
			TestTrue(TEXT("Renamed override: still an override of the base's"), Override->IsOverrideOf(*X));
			TestEqual(TEXT("Renamed override: the overridden path is the base's new path"), Override->GetOverriddenVersePath().ToString(), MemberPath(TEXT("defpath_base"), TEXT("Z")));
			TestEqual(TEXT("Renamed override: its source path is its compiled declaration's"), Override->GetSourceVersePath().ToString(), MemberPath(TEXT("defpath_derived"), TEXT("X")));
		}

		const TSharedPtr<FVerseCodeModelField> Requested = Requester->GetMutableField(TEXT("Z")).Pin();
		if (TestNotNull(TEXT("The requested override is renamed with it"), Requested.Get()))
		{
			TestFalse(TEXT("Requested override: no source path before a build"), Requested->GetSourceVersePath().IsValid());
		}
	}

	if (const TSharedPtr<FVerseCodeModelField> Added = Base->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(0)).Pin(); TestNotNull(TEXT("Adds a field"), Added.Get()))
	{
		TestFalse(TEXT("Added: no source path before a build"), Added->GetSourceVersePath().IsValid());
	}

	return true;
}


// -----------------------------------------------------------------------------------------------------
// Each Find call finds a definition by the path it is declared at: an inherited member is not at the subclass's
// path, overloads need their signature, and what the model added or requested is found before any build.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelDefinitionPathFindTest, "System.VerseCodeModel.DefinitionPath.Find", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelDefinitionPathFindTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelDefinitionPathTestsPrivate;

	const FTestScope Scope(TEXT(R"(
		deffind_base<public> := class:
		    X<public>:int = 1
		    Reset<public>():int = 0
		    Heal<public>(Amount:int):int = Amount
		    Pick<public>(A:int):int = A
		    Pick<public>(A:float):float = A

		deffind_derived<public> := class(deffind_base):
		    Heal<override>(Amount:int):int = Amount + 1
		    Y<public>:int = 2

		deffind_inner<public> := module:
		    deffind_nested<public> := class:
		        Z<public>:int = 3
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Base = Scope.FindSubjectClass(*this, TEXT("deffind_base"));
	const TSharedPtr<FVerseCodeModelClass> Derived = Scope.FindSubjectClass(*this, TEXT("deffind_derived"));
	if (!Base.IsValid() || !Derived.IsValid())
	{
		return false;
	}

	const auto Path = [](const TCHAR* RelativePath) { return FTestScope::MakeTestVersePath(RelativePath); };
	const auto DefinitionKind = [&CodeModel](const UE::Core::FVersePath& VersePath)
	{
		const TSharedPtr<FVerseCodeModelNode> Node = CodeModel.FindDefinition(VersePath).Pin();
		return Node.IsValid() ? FString(LexToString(Node->GetNodeKind())) : FString(TEXT("none"));
	};

	// Modules and classes.
	TestEqual(TEXT("A module"), DefinitionKind(Path(TEXT("deffind_inner"))), FString(LexToString(EVerseCodeModelNodeKind::Module)));
	TestEqual(TEXT("A class"), DefinitionKind(Path(TEXT("deffind_base"))), FString(LexToString(EVerseCodeModelNodeKind::Class)));
	TestEqual(TEXT("A class inside a module"), DefinitionKind(Path(TEXT("deffind_inner/deffind_nested"))), FString(LexToString(EVerseCodeModelNodeKind::Class)));

	// Fields.
	TestTrue(TEXT("A field at its declaring class's path"), CodeModel.FindField(Path(TEXT("deffind_base/X"))).Pin() == Base->GetMutableField(TEXT("X")).Pin());
	TestFalse(TEXT("No field at a path where it is only inherited"), CodeModel.FindField(Path(TEXT("deffind_derived/X"))).IsValid());
	TestEqual(TEXT("FindDefinition finds the field"), DefinitionKind(Path(TEXT("deffind_base/X"))), FString(LexToString(EVerseCodeModelNodeKind::Field)));
	TestFalse(TEXT("No field under a module, which holds no members the model represents"), CodeModel.FindField(Path(TEXT("deffind_inner/Z"))).IsValid());

	// Functions, with and without a signature.
	TestTrue(TEXT("Reset"), CodeModel.FindFunction(Path(TEXT("deffind_base/Reset"))).IsValid());
	TestTrue(TEXT("Reset by its signature"), CodeModel.FindFunction(Path(TEXT("deffind_base/Reset")), TEXT("()")).IsValid());
	TestFalse(TEXT("No Reset taking an int"), CodeModel.FindFunction(Path(TEXT("deffind_base/Reset")), TEXT("(:int)")).IsValid());
	TestTrue(TEXT("Heal, the only function at its path"), CodeModel.FindFunction(Path(TEXT("deffind_base/Heal"))).IsValid());
	TestFalse(TEXT("Pick without a signature names two functions"), CodeModel.FindFunction(Path(TEXT("deffind_base/Pick"))).IsValid());
	if (const TSharedPtr<FVerseCodeModelFunction> PickInt = CodeModel.FindFunction(Path(TEXT("deffind_base/Pick")), TEXT("(:int)")).Pin(); TestNotNull(TEXT("Pick(:int)"), PickInt.Get()))
	{
		TestEqual(TEXT("Pick(:int) is the int overload"), PickInt->GetSignature(), FString(TEXT("(:int)")));
	}
	if (const TSharedPtr<FVerseCodeModelFunction> PickFloat = CodeModel.FindFunction(Path(TEXT("deffind_base/Pick")), TEXT("(:float)")).Pin(); TestNotNull(TEXT("Pick(:float)"), PickFloat.Get()))
	{
		TestEqual(TEXT("Pick(:float) is the float overload"), PickFloat->GetSignature(), FString(TEXT("(:float)")));
	}
	TestEqual(TEXT("FindDefinition does not pick an overload"), DefinitionKind(Path(TEXT("deffind_base/Pick"))), FString(TEXT("none")));
	// A node path step without a signature names neither overload either.
	const auto StepTarget = [&Base](const TCHAR* Steps) -> FString
	{
		const TOptional<FVerseCodeModelNodePath> NodePath = FVerseCodeModelNodePath::Parse(Base->GetVersePath(), Steps);
		const FVerseCodeModelFunction* Function = NodePath.IsSet() ? CastNode<FVerseCodeModelFunction>(Base->FindDescendant(*NodePath)) : nullptr;
		return Function != nullptr ? Function->GetName().ToString() + Function->GetSignature() : FString(TEXT("none"));
	};
	TestEqual(TEXT("A Pick step without a signature names nothing"), StepTarget(TEXT("Pick")), FString(TEXT("none")));
	TestEqual(TEXT("A Pick(:int) step names the int overload"), StepTarget(TEXT("Pick(:int)")), FString(TEXT("Pick(:int)")));
	TestTrue(TEXT("A Heal step needs no signature"), StepTarget(TEXT("Heal")).StartsWith(TEXT("Heal")));
	if (const TSharedPtr<FVerseCodeModelFunction> Override = CodeModel.FindFunction(Path(TEXT("deffind_derived/Heal"))).Pin(); TestNotNull(TEXT("The subclass's override of Heal"), Override.Get()))
	{
		TestTrue(TEXT("It is the override"), Override->GetOrigin() == EVerseCodeModelMemberOrigin::Override);
	}
	TestFalse(TEXT("No Reset at a path where it is only inherited"), CodeModel.FindFunction(Path(TEXT("deffind_derived/Reset"))).IsValid());

	// What the model holds that no build has seen.
	const TSharedPtr<FVerseCodeModelField> Added = Derived->AddField(TEXT("Added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).Pin();
	if (TestNotNull(TEXT("Adds a field"), Added.Get()))
	{
		TestTrue(TEXT("An added field is found at its path"), CodeModel.FindField(Path(TEXT("deffind_derived/Added"))).Pin() == Added);
		TestEqual(TEXT("FindDefinition finds the added field"), DefinitionKind(Path(TEXT("deffind_derived/Added"))), FString(LexToString(EVerseCodeModelNodeKind::Field)));
	}

	const TSharedPtr<FVerseCodeModelField> Requested = Derived->RequestFieldOverride(TEXT("X")).Pin();
	if (TestNotNull(TEXT("Requests an override of X"), Requested.Get()))
	{
		TestTrue(TEXT("A requested override is found at the subclass's path"), CodeModel.FindField(Path(TEXT("deffind_derived/X"))).Pin() == Requested);
	}

	// A rename moves the field to its new path; the path it was built under is its source path until a save and build.
	const TSharedPtr<FVerseCodeModelField> Y = Derived->GetMutableField(TEXT("Y")).Pin();
	if (TestNotNull(TEXT("Y"), Y.Get()) && TestTrue(TEXT("Renames Y"), Derived->RenameField(TEXT("Y"), TEXT("Renamed")).bOk))
	{
		TestTrue(TEXT("A renamed field is found at its new path"), CodeModel.FindField(Path(TEXT("deffind_derived/Renamed"))).Pin() == Y);
		TestFalse(TEXT("No longer at the path it was built under"), CodeModel.FindField(Path(TEXT("deffind_derived/Y"))).IsValid());
		TestEqual(TEXT("Which is its source path"), Y->GetSourceVersePath().ToString(), Path(TEXT("deffind_derived/Y")).ToString());
	}

	TestEqual(TEXT("Nothing at a path nothing declares"), DefinitionKind(Path(TEXT("deffind_base/Missing"))), FString(TEXT("none")));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class body cannot declare a class, which the model relies on: a class's parent node is the module its path names.
// Verse refuses every type definition outside a module scope, "Type definitions are not yet implemented outside of a
// module scope": not yet, so should this ever compile, a nested type needs a parent node and a place in node paths.
// Compiled with a local compiler rather than a test scope to report the compiler's diagnostics.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelDefinitionPathNoNestedClassTest, "System.VerseCodeModel.DefinitionPath.NoNestedClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelDefinitionPathNoNestedClassTest::RunTest(const FString& Parameters)
{
	FVerseCodeModelBuildInputs Inputs;
	Inputs.PackageMode = EVerseCodeModelPackageMode::ReuseEditorDigests;
	Inputs.VersePath = TEXT("/vcm_nested_class_probe");
	Inputs.Snippets.Add({ TEXT("nested_class_probe.verse"), TEXT("outer_class<public> := class:\n    inner_class<public> := class:\n        V<public>:int = 0\n") });

	const TSharedRef<FVerseCodeModelCompiler> Compiler = FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs));
	const TSharedPtr<IVerseCodeModelProgram> Program = Compiler->Compile();
	if (!TestNotNull(TEXT("A local compile returns its program"), Program.Get()))
	{
		return false;
	}

	for (const FVerseCodeModelDiagnostic& Diagnostic : Program->GetDiagnostics())
	{
		AddInfo(FString::Printf(TEXT("%s %s(%d:%d): %s"), Diagnostic.bIsError ? TEXT("Error") : TEXT("Note"), *Diagnostic.Path, Diagnostic.Line, Diagnostic.Column, *Diagnostic.Message));
	}

	TestFalse(TEXT("A class declared inside a class does not compile"), Program->Succeeded());
	return true;
}

#endif
