// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelValidation.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Tests/VerseCodeModelEditorTestFile.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/VerseCodeModelType.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelGeneratedClassTestsPrivate
{

const TCHAR* const MaterialTypePath = TEXT("/Verse.org/Assets/material");
const TCHAR* const TextureTypePath = TEXT("/Verse.org/Assets/texture");
const TCHAR* const ColorTypePath = TEXT("/Verse.org/Colors/color");
const TCHAR* const EditableAttributePath = TEXT("/Verse.org/Simulation/editable");
const TCHAR* const CategoryAttributePath = TEXT("/Verse.org/Simulation/category");

/** The modules of the native types and attributes the tests add to a class, which no snippet of theirs spells. */
const TArray<FString> NativePaths = { TEXT("/Verse.org/Assets"), TEXT("/Verse.org/Colors"), TEXT("/Verse.org/Simulation") };

/** A reflected type as VerseAssetReflection generates one for a material: internal constructor, one override, three parameters. */
bool GenerateReflectedType(FAutomationTestBase& Test, FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassPath)
{
	using namespace UE::VerseCodeModel;

	if (!Test.TestTrue(TEXT("Generated"), CodeModel.AddGeneratedClass(ClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
	if (!Test.TestNotNull(TEXT("The generated class opens"), Class.Get()))
	{
		return false;
	}

	if (!Test.TestTrue(TEXT("Constructor access"), Class->SetConstructorAccess(EVerseCodeModelAccess::Internal).bOk)
		|| !Test.TestTrue(TEXT("Supertype"), Class->AddSupertype(MakeVersePath(MaterialTypePath)).bOk))
	{
		return false;
	}

	// Requested like any class's, the supertype read from the native packages' program when the compiler has none.
	const TSharedPtr<FVerseCodeModelStringValue> MaterialPath = ResolveMutableValueAs<FVerseCodeModelStringValue>(Class->RequestFieldOverride(FName("MaterialPath")).Node);
	if (!Test.TestNotNull(TEXT("Override"), MaterialPath.Get()))
	{
		return false;
	}
	MaterialPath->SetValue(TEXT("/Test/M_Generated.M_Generated"));

	const TSharedPtr<FVerseCodeModelField> Roughness = Class->AddField(FName("Roughness"), FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(0.25)).Pin();
	if (!Test.TestNotNull(TEXT("Float field"), Roughness.Get())
		|| !Test.TestTrue(TEXT("Float var"), Roughness->SetStorage(EVerseCodeModelFieldStorage::Var))
		|| !Test.TestTrue(TEXT("Editable"), Roughness->AddAttribute(MakeVersePath(EditableAttributePath)).bOk)
		|| !Test.TestTrue(TEXT("Category"), Roughness->AddAttribute(MakeVersePath(CategoryAttributePath), FString(TEXT("Material Parameters"))).bOk))
	{
		return false;
	}

	TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> ColorMembers;
	ColorMembers.Emplace(FName("R"), FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(1.0));
	ColorMembers.Emplace(FName("G"), FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(0.5));
	ColorMembers.Emplace(FName("B"), FVerseCodeModelValue::Make<FVerseCodeModelFloatValue>(0.25));
	const TSharedPtr<FVerseCodeModelField> Tint = Class->AddField(FName("Tint"),
		FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(MakeVersePath(ColorTypePath), MoveTemp(ColorMembers), true)).Pin();
	if (!Test.TestNotNull(TEXT("Color field"), Tint.Get()) || !Test.TestTrue(TEXT("Color var"), Tint->SetStorage(EVerseCodeModelFieldStorage::Var)))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Detail = Class->AddField(FName("Detail"),
		FVerseCodeModelValue::Make<FVerseCodeModelAssetValue>(MakeVersePath(TextureTypePath), FString(TEXT("/Engine/EngineResources/DefaultTexture.DefaultTexture")))).Pin();
	return Test.TestNotNull(TEXT("Texture field"), Detail.Get()) && Test.TestTrue(TEXT("Texture var"), Detail->SetStorage(EVerseCodeModelFieldStorage::Var));
}

/** The default concrete class over a reflected type: concrete, nothing of its own. */
bool GenerateConcreteClass(FAutomationTestBase& Test, FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassPath, const UE::Core::FVersePath& ReflectedPath)
{
	if (!Test.TestTrue(TEXT("Generated concrete"), CodeModel.AddGeneratedClass(ClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
	return Test.TestNotNull(TEXT("The concrete class opens"), Class.Get())
		&& Test.TestTrue(TEXT("Concrete supertype"), Class->AddSupertype(ReflectedPath).bOk)
		&& Test.TestTrue(TEXT("Concrete specifier"), Class->AddSpecifier(EVerseCodeModelClassSpecifier::Concrete).bOk);
}

void TestReflectedTypeText(FAutomationTestBase& Test, const FString& Text)
{
	const FString Stripped = UE::VerseCodeModel::Tests::StripWhitespace(Text);
	Test.TestTrue(TEXT("Header"), Stripped.Contains(TEXT("gc_reflected<public>:=class<internal>(material):"), ESearchCase::CaseSensitive));
	Test.TestTrue(TEXT("Override"), Stripped.Contains(TEXT("MaterialPath<override>:string=\"/Test/M_Generated.M_Generated\""), ESearchCase::CaseSensitive));
	Test.TestTrue(TEXT("Float with attributes"), Stripped.Contains(TEXT("@editable@category(\"MaterialParameters\")varRoughness<public>:float=0.25"), ESearchCase::CaseSensitive));
	Test.TestTrue(TEXT("Color"), Stripped.Contains(TEXT("varTint<public>:color=color{R:=1.0,G:=0.5,B:=0.25}"), ESearchCase::CaseSensitive));
	Test.TestTrue(TEXT("Texture"), Stripped.Contains(TEXT("varDetail<public>:texture=MakeAsset(texture,\"/Engine/EngineResources/DefaultTexture.DefaultTexture\")"), ESearchCase::CaseSensitive));
	Test.TestFalse(TEXT("No using"), Stripped.Contains(TEXT("using{"), ESearchCase::CaseSensitive));
}

} // namespace VerseCodeModelGeneratedClassTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelGeneratedClassAddTest, "System.VerseCodeModel.GeneratedClass.Add", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelGeneratedClassAddTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelGeneratedClassTestsPrivate;

	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT("gc_existing<public> := class {}\ngc_edited<public> := class {}\n"), NativePaths);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_reflected"));

	TestFalse(TEXT("Not an identifier"), CodeModel.AddGeneratedClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("1bad"))).IsValid());

	if (!GenerateReflectedType(*this, CodeModel, ClassPath))
	{
		return false;
	}

	TestFalse(TEXT("Not added at a generated path"), CodeModel.AddClass(ClassPath).IsValid());

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("Generated class resolves"), Class.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Generated"), Class->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated);
	TestFalse(TEXT("Not source text editable"), CodeModel.Source().IsSourceTextEditable(ClassPath));
	TestFalse(TEXT("Nothing pending for a save"), Class->IsModified());
	TestEqual(TEXT("Own fields"), Class->GetFields().Num(), 4);
	TestEqual(TEXT("Supertypes"), Class->GetSupertypes().Num(), 1);
	TestTrue(TEXT("Internal constructor"), Class->GetConstructorAccess().IsExplicit() && Class->GetConstructorAccess().GetLevel() == EVerseCodeModelAccess::Internal);
	TestTrue(TEXT("Field is a var"), Class->GetField(FName("Roughness")).Pin()->GetStorage() == EVerseCodeModelFieldStorage::Var);
	TestEqual(TEXT("Field attributes"), Class->GetField(FName("Roughness")).Pin()->GetAttributes().Num(), 2);
	TestTrue(TEXT("Override origin"), Class->GetField(FName("MaterialPath")).Pin()->GetOrigin() == EVerseCodeModelMemberOrigin::Override);
	TestEqual(TEXT("Overridden path"), Class->GetField(FName("MaterialPath")).Pin()->GetOverriddenVersePath().ToString(), FString(MaterialTypePath) + TEXT("/MaterialPath"));
	TestFalse(TEXT("Not saved"), CodeModel.Save(ClassPath));

	// A member of the generated class is judged as the class is, by the next build, not refused from the module around it.
	const FVerseCodeModelAccessCheck MemberContextCheck = CodeModel.Validation().CanRead(
		FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_reflected/Rebuild")),
		Class->GetField(FName("MaterialPath")).Pin()->GetOverriddenVersePath());
	TestTrue(TEXT("A member context of a generated class is unverified"), MemberContextCheck.bAllowed && MemberContextCheck.bUnverified);

	// The asset changed: its generator generates again, over the previous declaration.
	TestTrue(TEXT("Generated again"), CodeModel.AddGeneratedClass(ClassPath).IsValid());
	TestEqual(TEXT("The new declaration took over"), CodeModel.FindClass(ClassPath).Pin()->GetFields().Num(), 0);

	// A compiled class the user has not touched is the manifest's own from the last build; an edited one is the user's.
	const UE::Core::FVersePath EditedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_edited"));
	const TSharedPtr<FVerseCodeModelClass> Edited = CodeModel.FindClass(EditedPath).Pin();
	if (TestNotNull(TEXT("A compiled class opens"), Edited.Get()))
	{
		TestTrue(TEXT("Edited"), Edited->AddField(FName("Extra"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(1)).IsValid());
		TestFalse(TEXT("Not generated over an edited class"), CodeModel.AddGeneratedClass(EditedPath).IsValid());
	}
	const UE::Core::FVersePath ExistingPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_existing"));
	TestTrue(TEXT("Generated over an unedited compiled class"), CodeModel.FindClass(ExistingPath).IsValid() && CodeModel.AddGeneratedClass(ExistingPath).IsValid());
	TestTrue(TEXT("The generated class took the path"), CodeModel.FindClass(ExistingPath).Pin()->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated);

	TestTrue(TEXT("Forgotten"), CodeModel.RemoveClass(ClassPath).bOk);
	TestFalse(TEXT("Gone"), CodeModel.FindClass(ClassPath).IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelGeneratedClassConcreteTest, "System.VerseCodeModel.GeneratedClass.ConcreteOverReflected", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelGeneratedClassConcreteTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelGeneratedClassTestsPrivate;

	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT("gc_concrete_unrelated<public> := class {}\n"), NativePaths);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ReflectedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_reflected"));
	const UE::Core::FVersePath ConcretePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_concrete"));
	if (!GenerateReflectedType(*this, CodeModel, ReflectedPath) || !GenerateConcreteClass(*this, CodeModel, ConcretePath, ReflectedPath))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Concrete = CodeModel.FindClass(ConcretePath).Pin();
	if (!TestNotNull(TEXT("Concrete class resolves"), Concrete.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Generated"), Concrete->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated);
	TestTrue(TEXT("Derives the reflected type"), Concrete->IsSubtypeOf(ReflectedPath));
	TestTrue(TEXT("Concrete specifier"), Concrete->HasSpecifier(EVerseCodeModelClassSpecifier::Concrete));
	TestEqual(TEXT("Nothing of its own"), Concrete->GetFields().Num(), 0);
	TestEqual(TEXT("Inherits the reflected type's fields"), Concrete->GetFields(EVerseCodeModelFieldFilter::All).Num(), 4);
	TestTrue(TEXT("Inherited field"), Concrete->IsFieldInherited(FName("Roughness")));

	FString ConcreteText;
	TestTrue(TEXT("Concrete prints"), CodeModel.Text().BuildClassDeclarationText(ConcretePath, ConcreteText));
	TestTrue(TEXT("Concrete text"), StripWhitespace(ConcreteText).Contains(TEXT("gc_concrete<public>:=class<concrete>(gc_reflected)"), ESearchCase::CaseSensitive));

	// An override of the reflected type's member is requested the ordinary way: the supertype is in the model.
	TestTrue(TEXT("Overrides a parameter"), Concrete->RequestFieldOverride(FName("Tint")).IsValid());
	TestEqual(TEXT("One of its own"), Concrete->GetFields().Num(), 1);

	FString OverridingText;
	TestTrue(TEXT("Overriding concrete prints"), CodeModel.Text().BuildClassDeclarationText(ConcretePath, OverridingText));
	TestTrue(TEXT("Overriding text"), StripWhitespace(OverridingText).Contains(TEXT("varTint<override>:color=color{R:=1.0,G:=0.5,B:=0.25}"), ESearchCase::CaseSensitive));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelGeneratedClassPrintTest, "System.VerseCodeModel.GeneratedClass.PrintsWholeDeclaration", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelGeneratedClassPrintTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelGeneratedClassTestsPrivate;

	FString ReflectedText;
	FString ConcreteText;
	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT("gc_print_unrelated<public> := class {}\n"), NativePaths);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const UE::Core::FVersePath ReflectedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_reflected"));
		const UE::Core::FVersePath ConcretePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_concrete"));
		if (!GenerateReflectedType(*this, CodeModel, ReflectedPath) || !GenerateConcreteClass(*this, CodeModel, ConcretePath, ReflectedPath))
		{
			return false;
		}

		if (!TestTrue(TEXT("Reflected prints"), CodeModel.Text().BuildClassDeclarationText(ReflectedPath, ReflectedText))
			|| !TestTrue(TEXT("Concrete prints"), CodeModel.Text().BuildClassDeclarationText(ConcretePath, ConcreteText)))
		{
			return false;
		}
	}

	TestReflectedTypeText(*this, ReflectedText);

	// The host supplies the `using`s, as the asset manifest's module block does.
	const FString Hosted = TEXT("using {/Verse.org/Assets}\nusing {/Verse.org/Colors}\nusing {/Verse.org/Simulation}\n") + ReflectedText + TEXT("\n") + ConcreteText + TEXT("\n");
	const FVerseCodeModelTestScope Reparsed(Hosted);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Compiled = Reparsed.FindSubjectClass(*this, TEXT("gc_concrete"));
	if (Compiled.IsValid())
	{
		TestEqual(TEXT("The compiled concrete class inherits the reflected type's fields"), Compiled->GetFields(EVerseCodeModelFieldFilter::All).Num(), 4);
		TestTrue(TEXT("The compiled class is authored"), Compiled->GetAuthorship() == EVerseCodeModelClassAuthorship::Authored);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelGeneratedClassNoProgramTest, "System.VerseCodeModel.GeneratedClass.PrintsWithoutProgram", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelGeneratedClassNoProgramTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelGeneratedClassTestsPrivate;

	// A compiler that never compiled: the editor's before the first Verse build of a session.
	FVerseCodeModelBuildInputs Inputs;
	Inputs.PackageMode = EVerseCodeModelPackageMode::ReuseEditorDigests;
	Inputs.VersePath = TEXT("/vcm_tests");
	Inputs.Snippets.Add({ TEXT("gc_no_program.verse"), TEXT("gc_no_program_unused<public> := class {}\n") });
	FVerseCodeModel CodeModel(FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs)));
	if (!TestFalse(TEXT("No program"), CodeModel.IsProgramAvailable()))
	{
		return false;
	}

	const UE::Core::FVersePath ReflectedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_reflected"));
	const UE::Core::FVersePath ConcretePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_concrete"));
	if (!GenerateReflectedType(*this, CodeModel, ReflectedPath) || !GenerateConcreteClass(*this, CodeModel, ConcretePath, ReflectedPath))
	{
		return false;
	}

	TestTrue(TEXT("The generated class resolves with no program"), CodeModel.FindClass(ReflectedPath).IsValid());
	TestEqual(TEXT("The concrete class inherits through the reflected type"), CodeModel.FindClass(ConcretePath).Pin()->GetFields(EVerseCodeModelFieldFilter::All).Num(), 4);

	// Only here, with no program: the print tests that compile their text would need the enumeration declared.
	const UE::Core::FVersePath FinishKindPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_finish_kind"));
	TestTrue(TEXT("Enumerator field"), CodeModel.FindClass(ReflectedPath).Pin()->AddField(FName("Finish"),
		FVerseCodeModelValue::Make<FVerseCodeModelReferenceValue>(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_finish_kind/Matte")), FVerseCodeModelType::Named(FinishKindPath))).IsValid());

	FString ReflectedText;
	FString ConcreteText;
	if (!TestTrue(TEXT("Reflected prints with no program"), CodeModel.Text().BuildClassDeclarationText(ReflectedPath, ReflectedText))
		|| !TestTrue(TEXT("Concrete prints with no program"), CodeModel.Text().BuildClassDeclarationText(ConcretePath, ConcreteText)))
	{
		return false;
	}

	TestReflectedTypeText(*this, ReflectedText);
	TestTrue(TEXT("Enumerator through its enumeration"), StripWhitespace(ReflectedText).Contains(TEXT("Finish<public>:gc_finish_kind=gc_finish_kind.Matte"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("Concrete text"), StripWhitespace(ConcreteText).Contains(TEXT("gc_concrete<public>:=class<concrete>(gc_reflected)"), ESearchCase::CaseSensitive));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelGeneratedClassSurvivesBuildTest, "System.VerseCodeModel.GeneratedClass.SurvivesBuild", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelGeneratedClassSurvivesBuildTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelGeneratedClassTestsPrivate;

	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT("gc_build_unrelated<public> := class {}\n"), NativePaths);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ReflectedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_reflected"));
	if (!GenerateReflectedType(*this, CodeModel, ReflectedPath))
	{
		return false;
	}

	// The model's own: a build that lacks the class neither evicts nor refreshes it.
	if (!TestTrue(TEXT("Recompiled"), Scope.Recompile()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ReflectedPath).Pin();
	if (TestNotNull(TEXT("Held through the build"), Class.Get()))
	{
		TestTrue(TEXT("Still generated"), Class->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated);
		TestEqual(TEXT("Still four fields"), Class->GetFields().Num(), 4);
	}

	TestTrue(TEXT("The snippet's class still resolves"), Scope.FindSubjectClass(*this, TEXT("gc_build_unrelated")).IsValid());
	return true;
}

/** A generated class the program holds a printing of, as it does of every reflected class after the first build. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelGeneratedClassNoSourceFileTest, "System.VerseCodeModel.GeneratedClass.NoSourceFile", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelGeneratedClassNoSourceFileTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT("gc_twice_base<public> := class {}\ngc_twice<public> := class(gc_twice_base) {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_twice"));
	if (!TestTrue(TEXT("Generated over the compiled class"), CodeModel.AddGeneratedClass(ClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("The generated class opens"), Class.Get())
		|| !TestTrue(TEXT("Supertype"), Class->AddSupertype(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_twice_base"))).bOk))
	{
		return false;
	}

	FString SourceText;
	TestFalse(TEXT("No source file regenerates"), CodeModel.Source().RegenerateClassSourceText(ClassPath, SourceText));

	FString DeclarationText;
	TestTrue(TEXT("The declaration prints"), CodeModel.Text().BuildClassDeclarationText(ClassPath, DeclarationText));
	const FString ExportedText = CodeModel.Text().ExportClassText(ClassPath);
	for (const FString& Text : { DeclarationText, ExportedText })
	{
		const FString Stripped = StripWhitespace(Text);
		TestTrue(TEXT("Declaration"), Stripped.Contains(TEXT("gc_twice<public>:=class(gc_twice_base)"), ESearchCase::CaseSensitive));
		TestEqual(TEXT("The supertype is named once"),
			Stripped.Find(TEXT("gc_twice_base"), ESearchCase::CaseSensitive),
			Stripped.Find(TEXT("gc_twice_base"), ESearchCase::CaseSensitive, ESearchDir::FromEnd));
	}
	return true;
}

/** The exported text of a generated class names what it uses through the `using`s it carries, so it compiles on its own. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelGeneratedClassExportTest, "System.VerseCodeModel.GeneratedClass.Exports", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelGeneratedClassExportTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelGeneratedClassTestsPrivate;

	FString ExportedText;
	{
		const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT("gc_export_unrelated<public> := class {}\n"), NativePaths);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const UE::Core::FVersePath ReflectedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_reflected"));
		if (!GenerateReflectedType(*this, CodeModel, ReflectedPath))
		{
			return false;
		}

		ExportedText = CodeModel.Text().ExportClassText(ReflectedPath);
		if (!TestFalse(TEXT("A generated class exports"), ExportedText.IsEmpty()))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(ExportedText);
	TestTrue(TEXT("Header"), Stripped.Contains(TEXT("gc_reflected<public>:=class<internal>(material):"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("Assets using"), Stripped.Contains(TEXT("using{/Verse.org/Assets}"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("Colors using"), Stripped.Contains(TEXT("using{/Verse.org/Colors}"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("Simulation using"), Stripped.Contains(TEXT("using{/Verse.org/Simulation}"), ESearchCase::CaseSensitive));

	const FVerseCodeModelTestScope Reparsed(ExportedText + TEXT("\n"));
	if (Reparsed.ReportCompiled(*this))
	{
		const TSharedPtr<FVerseCodeModelClass> Compiled = Reparsed.FindSubjectClass(*this, TEXT("gc_reflected"));
		if (TestNotNull(TEXT("The exported class compiles"), Compiled.Get()))
		{
			TestTrue(TEXT("Its fields compile with it"), Compiled->GetField(FName("Roughness")).IsValid() && Compiled->GetField(FName("Tint")).IsValid() && Compiled->GetField(FName("Detail")).IsValid());
		}
	}
	return true;
}

/** The editor's own program: a class a .verse file declares is the user's, which no generator may take. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelGeneratedClassEditorProgramTest, "System.VerseCodeModel.GeneratedClass.EditorProgram", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelGeneratedClassEditorProgramTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelEditorTestFile Host(TEXT("vcm_gc_file_class"), TEXT("vcm_gc_file_class<public> := class {}\n"));
	if (!Host.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = UVerseCodeModelSubsystem::Get()->GetMutableCodeModel();
	TestTrue(TEXT("A class a file declares is editable source"), CodeModel.Source().IsSourceTextEditable(Host.GetClassPath()));
	TestFalse(TEXT("Not generated over a class a file declares"), CodeModel.AddGeneratedClass(Host.GetClassPath()).IsValid());

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(Host.GetClassPath()).Pin();
	if (TestNotNull(TEXT("The file's class opens"), Class.Get()))
	{
		TestTrue(TEXT("Edited"), Class->AddField(FName("Extra"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(1)).IsValid());
		TestFalse(TEXT("Not generated over an edited class a file declares"), CodeModel.AddGeneratedClass(Host.GetClassPath()).IsValid());

		// No build between the file going and the generation: the program still declares the class from the file.
		IFileManager::Get().Delete(*Host.GetFilePath(), /*bRequireExists*/ false, /*bEvenReadOnly*/ true);
		TestTrue(TEXT("Generated over an edited class whose file is gone"), CodeModel.AddGeneratedClass(Host.GetClassPath()).IsValid());
		TestTrue(TEXT("The generated class took the path"), CodeModel.FindClass(Host.GetClassPath()).Pin()->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated);
		TestTrue(TEXT("Forgotten"), CodeModel.RemoveClass(Host.GetClassPath()).bOk);
	}
	return true;
}

/**
 * A generator overrides a member whose inherited value cannot be written by giving the override its value. One unwritable
 * member fails the whole declaration's print, so a generated class is refused the plain override as any class is.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelGeneratedClassOverrideWithValueTest, "System.VerseCodeModel.GeneratedClass.OverrideWithValue", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelGeneratedClassOverrideWithValueTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		gc_owv_part<public> := class:
		    Thing<public>:any

		gc_owv_base<public> := class:
		    Held<public>:gc_owv_part = gc_owv_part{Thing := 1}
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_owv_generated"));
	const UE::Core::FVersePath PartPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_owv_part"));

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.AddGeneratedClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("Generated"), Class.Get())
		|| !TestTrue(TEXT("Supertype"), Class->AddSupertype(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_owv_base"))).bOk))
	{
		return false;
	}

	TestFalse(TEXT("A copy of a value that cannot be written is refused"), Class->RequestFieldOverride(FName("Held")).IsValid());

	const TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> NoMembers;
	TestFalse(TEXT("A given value that cannot be written is refused"),
		Class->RequestFieldOverride(FName("Held"), FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(PartPath, NoMembers, /*bInCanInstantiate*/ false)).IsValid());
	TestEqual(TEXT("Neither refusal declared anything"), Class->GetFields().Num(), 0);

	const TSharedPtr<FVerseCodeModelField> Held = Class->RequestFieldOverride(FName("Held"),
		FVerseCodeModelValue::Make<FVerseCodeModelAssetValue>(PartPath, FString(TEXT("/Game/Parts/First.First")))).Pin();
	if (!TestNotNull(TEXT("Overridden with a value that can be written"), Held.Get()))
	{
		return false;
	}

	const FVerseCodeModelAssetValue* First = CastNode<FVerseCodeModelAssetValue>(Held->GetValue().Pin().Get());
	if (TestNotNull(TEXT("The override holds the value given"), First))
	{
		TestEqual(TEXT("The first asset"), First->GetObjectPath(), FString(TEXT("/Game/Parts/First.First")));
	}

	// Of the override's own type and kind, which ChangeType would leave as it is.
	const TSharedPtr<FVerseCodeModelField> HeldAgain = Class->RequestFieldOverride(FName("Held"),
		FVerseCodeModelValue::Make<FVerseCodeModelAssetValue>(PartPath, FString(TEXT("/Game/Parts/Second.Second")))).Pin();
	TestTrue(TEXT("Requesting again gives the same override"), HeldAgain == Held);
	TestEqual(TEXT("And does not stack"), Class->GetFields().Num(), 1);

	const FVerseCodeModelAssetValue* Second = CastNode<FVerseCodeModelAssetValue>(Held->GetValue().Pin().Get());
	if (TestNotNull(TEXT("The override holds the second value given"), Second))
	{
		TestEqual(TEXT("The second asset"), Second->GetObjectPath(), FString(TEXT("/Game/Parts/Second.Second")));
	}

	FString DeclarationText;
	if (TestTrue(TEXT("The declaration prints"), CodeModel.Text().BuildClassDeclarationText(ClassPath, DeclarationText)))
	{
		TestTrue(TEXT("With the override"), DeclarationText.Contains(TEXT("Held<override>"), ESearchCase::CaseSensitive));
		TestTrue(TEXT("Holding the second asset"), DeclarationText.Contains(TEXT("/Game/Parts/Second.Second"), ESearchCase::CaseSensitive));
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A generated class is printed into an asset manifest, which is Epic's, so its generator states epic_internal
// on it and on its members. The scope is rooted under an Epic path: only there does the printed text compile.
// -----------------------------------------------------------------------------------------------------

namespace VerseCodeModelGeneratedClassTestsPrivate
{

const TCHAR* const EpicInternalBaseSnippet = TEXT(R"(
gc_ei_base<public> := class:
    Hidden<epic_internal>():void = {}
    Secret<epic_internal>:int = 1
)");

} // namespace VerseCodeModelGeneratedClassTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelGeneratedClassEpicInternalTest, "System.VerseCodeModel.GeneratedClass.StatesEpicInternal", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelGeneratedClassEpicInternalTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelGeneratedClassTestsPrivate;

	FString DeclarationText;
	{
		const FVerseCodeModelTestScope Scope(EpicInternalBaseSnippet, EVerseCodeModelTestRoot::Epic);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_ei_generated"), EVerseCodeModelTestRoot::Epic);
		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.AddGeneratedClass(ClassPath).Pin();
		if (!TestNotNull(TEXT("Generated"), Class.Get())
			|| !TestTrue(TEXT("Supertype"), Class->AddSupertype(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_ei_base"), EVerseCodeModelTestRoot::Epic)).bOk))
		{
			return false;
		}

		TestTrue(TEXT("A generated class states every level"), Class->CanStateAccessLevel(EVerseCodeModelAccess::EpicInternal));
		TestTrue(TEXT("The class would take epic_internal"), Class->CanSetAccess(EVerseCodeModelAccess::EpicInternal).bOk);
		TestTrue(TEXT("The class takes epic_internal"), Class->SetAccess(EVerseCodeModelAccess::EpicInternal).bOk);
		TestEqual(TEXT("The class reads as epic_internal"), Class->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
		TestTrue(TEXT("Which its generator may replace"), Class->IsAccessEditable());
		TestTrue(TEXT("The constructor takes epic_internal"), Class->SetConstructorAccess(EVerseCodeModelAccess::EpicInternal).bOk);
		TestTrue(TEXT("Which its generator may replace too"), Class->IsConstructorAccessEditable());

		const TSharedPtr<FVerseCodeModelField> Asset = Class->AddField(FName("Asset"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).Pin();
		if (TestNotNull(TEXT("An added field"), Asset.Get()))
		{
			TestTrue(TEXT("The added field takes epic_internal"), Asset->SetAccess(EVerseCodeModelAccess::EpicInternal));
			TestEqual(TEXT("And reads as epic_internal"), Asset->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
			TestTrue(TEXT("Which its generator may replace"), Asset->IsAccessEditable());
		}

		const TSharedPtr<FVerseCodeModelField> Counter = Class->AddField(FName("Counter"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(0)).Pin();
		if (TestNotNull(TEXT("An added var"), Counter.Get()))
		{
			TestTrue(TEXT("Made a var"), Counter->SetStorage(EVerseCodeModelFieldStorage::Var));
			TestTrue(TEXT("Its var takes epic_internal"), Counter->SetVarAccess(EVerseCodeModelAccess::EpicInternal));
		}

		const TSharedPtr<FVerseCodeModelField> Pasted = Class->ImportFieldVerseText(TEXT("Pasted<epic_internal>:int = 2")).Pin();
		if (TestNotNull(TEXT("A field whose text states epic_internal is imported"), Pasted.Get()))
		{
			TestEqual(TEXT("As epic_internal"), Pasted->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
			TestTrue(TEXT("Which the text states"), Pasted->GetAccess().IsExplicit());
		}

		const TSharedPtr<FVerseCodeModelFunction> Helper = Class->ImportFunctionVerseText(TEXT("Helper():int = 1")).Pin();
		if (TestNotNull(TEXT("An added function"), Helper.Get()))
		{
			TestTrue(TEXT("The added function takes epic_internal"), Helper->SetAccess(EVerseCodeModelAccess::EpicInternal));
		}

		const TSharedPtr<FVerseCodeModelFunction> Stated = Class->ImportFunctionVerseText(TEXT("Stated<epic_internal>():int = 2")).Pin();
		if (TestNotNull(TEXT("A function whose text states epic_internal is imported"), Stated.Get()))
		{
			TestEqual(TEXT("As epic_internal"), Stated->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
			TestTrue(TEXT("Its text may state another level"), Stated->SetDeclarationText(TEXT("Stated<public>():int = 2")));
			TestTrue(TEXT("And epic_internal again"), Stated->SetDeclarationText(TEXT("Stated<epic_internal>():int = 2")));
			TestEqual(TEXT("Epic_internal as the text states"), Stated->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
		}

		// An override states no level of its own, error 3650: it holds the overridden member's.
		const TSharedPtr<FVerseCodeModelFunction> Hidden = Class->RequestFunctionOverride(FName("Hidden")).Pin();
		if (TestNotNull(TEXT("An epic_internal function is overridden"), Hidden.Get()))
		{
			TestEqual(TEXT("The override reads as epic_internal"), Hidden->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
			TestFalse(TEXT("And states no level of its own"), Hidden->IsAccessEditable());
		}

		const TSharedPtr<FVerseCodeModelField> Secret = Class->RequestFieldOverride(FName("Secret")).Pin();
		if (TestNotNull(TEXT("An epic_internal field is overridden"), Secret.Get()))
		{
			TestEqual(TEXT("The override reads as epic_internal"), Secret->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
		}

		const FVerseCodeModelResult Authored = Class->Author();
		TestFalse(TEXT("A class stating epic_internal is not handed to the user"), Authored.bOk);
		TestTrue(TEXT("With the reason"), Authored.Reason.ToString().Contains(TEXT("only a generated class states")));
		TestTrue(TEXT("Still generated"), Class->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated);

		if (!TestTrue(TEXT("The declaration prints"), CodeModel.Text().BuildClassDeclarationText(ClassPath, DeclarationText)))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(DeclarationText);
	TestTrue(TEXT("The class is printed epic_internal, with its constructor"), Stripped.Contains(TEXT("gc_ei_generated<epic_internal>:=class<epic_internal>(gc_ei_base):"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The added field"), Stripped.Contains(TEXT("Asset<epic_internal>:int=3"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The var"), Stripped.Contains(TEXT("var<epic_internal>Counter<public>:int=0"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The imported field"), Stripped.Contains(TEXT("Pasted<epic_internal>:int=2"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The function given the level"), Stripped.Contains(TEXT("Helper<epic_internal>():int=1"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The function whose text states it"), Stripped.Contains(TEXT("Stated<epic_internal>():int=2"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The function override, with no level"), Stripped.Contains(TEXT("Hidden<override>():void"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The field override, with no level"), Stripped.Contains(TEXT("Secret<override>:int=1"), ESearchCase::CaseSensitive));

	// The host, an asset manifest under an Epic path, compiles what was printed.
	const FVerseCodeModelTestScope Reparsed(FString(EpicInternalBaseSnippet) + TEXT("\n") + DeclarationText + TEXT("\n"), EVerseCodeModelTestRoot::Epic);
	if (!Reparsed.ReportCompiled(*this))
	{
		AddInfo(DeclarationText);
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Compiled = Reparsed.FindSubjectClass(*this, TEXT("gc_ei_generated"));
	if (!Compiled.IsValid())
	{
		return false;
	}

	TestEqual(TEXT("The compiled class is epic_internal"), Compiled->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
	TestEqual(TEXT("With an epic_internal constructor"), Compiled->GetConstructorAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
	const TSharedPtr<const FVerseCodeModelField> CompiledAsset = Compiled->GetField(TEXT("Asset")).Pin();
	if (TestNotNull(TEXT("The compiled class declares the added field"), CompiledAsset.Get()))
	{
		TestEqual(TEXT("As epic_internal"), CompiledAsset->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
	}
	const TSharedPtr<const FVerseCodeModelField> CompiledCounter = Compiled->GetField(TEXT("Counter")).Pin();
	if (TestNotNull(TEXT("The compiled class declares the var"), CompiledCounter.Get()))
	{
		TestEqual(TEXT("Set at epic_internal"), CompiledCounter->GetVarAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
	}
	const TSharedPtr<const FVerseCodeModelFunction> CompiledHelper = Compiled->GetFunction(TEXT("Helper")).Pin();
	if (TestNotNull(TEXT("The compiled class declares the function"), CompiledHelper.Get()))
	{
		TestEqual(TEXT("As epic_internal"), CompiledHelper->GetAccess().GetLevel(), EVerseCodeModelAccess::EpicInternal);
	}

	// Read from source, the class is the user's: what a generator stated is kept, not replaced.
	TestTrue(TEXT("The compiled class is authored"), Compiled->GetAuthorship() == EVerseCodeModelClassAuthorship::Authored);
	TestFalse(TEXT("Whose epic_internal level is not replaced"), Compiled->SetAccess(EVerseCodeModelAccess::Public).bOk);
	TestFalse(TEXT("Nothing is modified"), Compiled->IsModified());
	return true;
}

// -----------------------------------------------------------------------------------------------------
// Authoring is refused whichever declaration states the level, and taken once none does.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelGeneratedClassEpicInternalAuthorTest, "System.VerseCodeModel.GeneratedClass.EpicInternalIsNotAuthored", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelGeneratedClassEpicInternalAuthorTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT("gc_eia_unrelated<public> := class {}\n"), EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.AddGeneratedClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("gc_eia_generated"), EVerseCodeModelTestRoot::Epic)).Pin();
	const TSharedPtr<FVerseCodeModelField> Field = Class.IsValid() ? Class->AddField(FName("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).Pin() : nullptr;
	const TSharedPtr<FVerseCodeModelFunction> Function = Class.IsValid() ? Class->ImportFunctionVerseText(TEXT("Do():void = {}")).Pin() : nullptr;
	if (!TestNotNull(TEXT("Generated"), Class.Get()) || !TestNotNull(TEXT("A field"), Field.Get()) || !TestNotNull(TEXT("A function"), Function.Get()))
	{
		return false;
	}

	const auto IsRefusedForLevel = [&Class](const TCHAR* Stater)
	{
		const FVerseCodeModelResult Authored = Class->Author();
		return !Authored.bOk && Authored.Reason.ToString().Contains(FString::Printf(TEXT("'%s' states an access level only a generated class states"), Stater));
	};

	TestTrue(TEXT("The class takes epic_internal"), Class->SetAccess(EVerseCodeModelAccess::EpicInternal).bOk);
	TestTrue(TEXT("Refused for the class"), IsRefusedForLevel(TEXT("gc_eia_generated")));
	TestTrue(TEXT("The class takes public again"), Class->SetAccess(EVerseCodeModelAccess::Public).bOk);

	TestTrue(TEXT("The constructor takes epic_internal"), Class->SetConstructorAccess(EVerseCodeModelAccess::EpicInternal).bOk);
	TestTrue(TEXT("Refused for the constructor"), IsRefusedForLevel(TEXT("gc_eia_generated")));
	TestTrue(TEXT("The constructor level is cleared"), Class->ClearConstructorAccess().bOk);

	TestTrue(TEXT("The field takes epic_internal"), Field->SetAccess(EVerseCodeModelAccess::EpicInternal));
	TestTrue(TEXT("Refused for the field"), IsRefusedForLevel(TEXT("Count")));
	TestTrue(TEXT("The field takes public again"), Field->SetAccess(EVerseCodeModelAccess::Public));

	TestTrue(TEXT("The field is made a var"), Field->SetStorage(EVerseCodeModelFieldStorage::Var));
	TestTrue(TEXT("Its var takes epic_internal"), Field->SetVarAccess(EVerseCodeModelAccess::EpicInternal));
	TestTrue(TEXT("Refused for the var"), IsRefusedForLevel(TEXT("Count")));
	TestTrue(TEXT("The var level is cleared"), Field->ClearVarAccess());

	TestTrue(TEXT("The function takes epic_internal"), Function->SetAccess(EVerseCodeModelAccess::EpicInternal));
	TestTrue(TEXT("Refused for the function"), IsRefusedForLevel(TEXT("Do")));
	TestTrue(TEXT("The function takes public again"), Function->SetAccess(EVerseCodeModelAccess::Public));

	TestTrue(TEXT("With no level left, the class is authored"), Class->Author().bOk);
	return true;
}

#endif // WITH_AUTOMATION_TESTS
