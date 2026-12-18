// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelProgram.h"
#include "Api/VerseCodeModelSource.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "HAL/FileManager.h"
#include "ISolarisEditorModule.h"
#include "ISolarisModule.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelEditorTestFile.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTestScope.h"

namespace VerseCodeModelAddClassTestsPrivate
{
/** Builds the scope on what a save of the added modules and classes writes, each in the file the model places it in. */
static bool RecompileWithAdded(FAutomationTestBase& Test, const UE::VerseCodeModel::Tests::FVerseCodeModelTestScope& Scope, const FString& SnippetText,
	TConstArrayView<UE::Core::FVersePath> ModuleVersePaths, TConstArrayView<UE::Core::FVersePath> ClassVersePaths)
{
	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	TMap<FString, FString> FileTexts;
	for (const UE::Core::FVersePath& ModuleVersePath : ModuleVersePaths)
	{
		TMap<FString, FString> ModuleFileTexts;
		if (!Test.TestTrue(*FString::Printf(TEXT("The file of '%s' regenerates"), *ModuleVersePath.ToString()), CodeModel.Source().RegenerateModuleSourceTexts(ModuleVersePath, ModuleFileTexts)))
		{
			return false;
		}
		FileTexts.Append(ModuleFileTexts);
	}

	for (const UE::Core::FVersePath& ClassVersePath : ClassVersePaths)
	{
		FString ClassText;
		if (!Test.TestTrue(*FString::Printf(TEXT("The file of '%s' regenerates"), *ClassVersePath.ToString()), CodeModel.Source().RegenerateClassSourceText(ClassVersePath, ClassText)))
		{
			return false;
		}
		FileTexts.Add(CodeModel.Source().GetClassSourceFilePath(ClassVersePath), MoveTemp(ClassText));
	}

	FString Listing;
	for (const TPair<FString, FString>& FileText : FileTexts)
	{
		Listing += FString::Printf(TEXT("\n# ---- %s ----\n%s"), *FileText.Key, *FileText.Value);
	}
	return Test.TestTrue(*FString::Printf(TEXT("What the saves write compiles:%s"), *Listing), Scope.RecompileWithFiles(SnippetText, FileTexts));
}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassModelTest, "System.VerseCodeModel.AddClass.Model", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassModelTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT("add_class_model_existing<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_model_subject"));

	if (!TestTrue(TEXT("Added"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("Added class resolves"), Class.Get()))
	{
		return false;
	}

	TestEqual(TEXT("Verse path"), Class->GetVersePath().ToString(), ClassPath.ToString());
	TestEqual(TEXT("Field count"), Class->GetFields().Num(), 0);
	TestEqual(TEXT("Supertype count"), Class->GetSupertypes().Num(), 0);
	TestTrue(TEXT("Kind is class"), Class->GetClassKind() == EVerseCodeModelClassKind::Class);
	TestTrue(TEXT("An unsaved class is modified"), Class->IsModified());
	TestTrue(TEXT("It gets a file of its own name"), Class->GetCodeModel()->Source().GetSourceFilePath(Class->GetVersePath()).EndsWith(TEXT("/add_class_model_subject.verse")));

	TestTrue(TEXT("Field added"),
		Class->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).IsValid());

	TestTrue(TEXT("Saved to its file"), CodeModel.Save(ClassPath));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassRefusalsTest, "System.VerseCodeModel.AddClass.Refusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT("add_class_refusals_existing<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();

	TestFalse(TEXT("Empty path"), CodeModel.AddClass(UE::Core::FVersePath()).IsValid());
	TestFalse(TEXT("Not an identifier"), CodeModel.AddClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("1bad"))).IsValid());
	TestFalse(TEXT("Already a class in source"),
		CodeModel.AddClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_refusals_existing"))).IsValid());
	TestFalse(TEXT("Parent is a class"),
		CodeModel.AddClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_refusals_existing/nested"))).IsValid());
	TestFalse(TEXT("Missing module"), CodeModel.AddClass(UE::VerseCodeModel::Private::MakeVersePath(TEXT("/vcm_tests_missing/add_class_refusals_subject"))).IsValid());
	TestFalse(TEXT("External module"), CodeModel.AddClass(UE::VerseCodeModel::Private::MakeVersePath(TEXT("/Verse.org/add_class_refusals_subject"))).IsValid());
	TestFalse(TEXT("Missing folder in an external module"),
		CodeModel.AddClass(UE::VerseCodeModel::Private::MakeVersePath(TEXT("/Verse.org/add_class_missing_folder/add_class_refusals_subject"))).IsValid());

	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_refusals_subject"));
	TestTrue(TEXT("First add"), CodeModel.AddClass(ClassPath).IsValid());
	TestFalse(TEXT("Second add"), CodeModel.AddClass(ClassPath).IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassRegenerateTest, "System.VerseCodeModel.AddClass.Regenerate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassRegenerateTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT("add_class_regenerate_base<public> := class {}\n");
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_regenerate_subject"));

	FString GeneratedText;
	{
		const FVerseCodeModelTestScope Scope(FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		if (!TestTrue(TEXT("Added"), CodeModel.AddClass(ClassPath).IsValid()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
		if (!TestNotNull(TEXT("Added class resolves"), Class.Get()))
		{
			return false;
		}

		TestTrue(TEXT("Int field added"),
			Class->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).IsValid());
		TestTrue(TEXT("String field added"),
			Class->AddField(TEXT("Label"), FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(TEXT("hi"))).IsValid());
		TestTrue(TEXT("Supertype added"),
			Class->AddSupertype(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_regenerate_base"))).bOk);

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(ClassPath, GeneratedText)))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(GeneratedText);
	TestTrue(TEXT("The class is declared"),
		Stripped.Contains(TEXT("add_class_regenerate_subject<public>:=class(add_class_regenerate_base)")));
	TestTrue(TEXT("The int field is declared"), GeneratedText.Contains(TEXT("Count<public>:int = 3")));
	TestTrue(TEXT("The string field is declared"), Stripped.Contains(TEXT("Label<public>:string=\"hi\"")));
	TestFalse(TEXT("A supertype in the same module needs no using"), GeneratedText.Contains(TEXT("using")));

	const FVerseCodeModelTestScope Reparsed(FixtureText + GeneratedText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.GetCodeModel().FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("Generated class resolves"), Class.Get()))
	{
		return false;
	}

	TestFalse(TEXT("An extracted class is not modified"), Class->IsModified());

	const TSharedPtr<const FVerseCodeModelField> CountField = Class->GetField(TEXT("Count")).Pin();
	if (TestNotNull(TEXT("Count field"), CountField.Get()))
	{
		const TSharedPtr<const FVerseCodeModelIntValue> Count = CastNode<FVerseCodeModelIntValue>(CountField->GetValue().Pin());
		if (TestNotNull(TEXT("Count is an int"), Count.Get()))
		{
			TestEqual(TEXT("Count"), Count->GetValue(), int64(3));
		}
	}

	const TSharedPtr<const FVerseCodeModelField> LabelField = Class->GetField(TEXT("Label")).Pin();
	if (TestNotNull(TEXT("Label field"), LabelField.Get()))
	{
		const TSharedPtr<const FVerseCodeModelStringValue> Label = CastNode<FVerseCodeModelStringValue>(LabelField->GetValue().Pin());
		if (TestNotNull(TEXT("Label is a string"), Label.Get()))
		{
			TestEqual(TEXT("Label"), Label->GetValue(), FString(TEXT("hi")));
		}
	}

	if (TestEqual(TEXT("Supertype count"), Class->GetSupertypes().Num(), 1))
	{
		TestEqual(TEXT("Supertype"), Class->GetSupertypes()[0].GetVersePath().ToString(),
			FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_regenerate_base")).ToString());
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassRegenerateUsingTest, "System.VerseCodeModel.AddClass.RegenerateUsing", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassRegenerateUsingTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT("add_class_using_existing<public> := class {}\n");
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_using_subject"));

	FString GeneratedText;
	{
		const FVerseCodeModelTestScope Scope(FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		if (!TestTrue(TEXT("Added"), CodeModel.AddClass(ClassPath).IsValid()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
		if (!TestNotNull(TEXT("Added class resolves"), Class.Get()))
		{
			return false;
		}

		TestTrue(TEXT("Supertype added"), Class->AddSupertype(UE::VerseCodeModel::Private::MakeVersePath(TEXT("/Verse.org/SceneGraph/mesh_component"))).bOk);

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(ClassPath, GeneratedText)))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(GeneratedText);
	TestTrue(TEXT("The supertype's module is brought into scope"), Stripped.Contains(TEXT("using{/Verse.org/SceneGraph}"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The supertype is written by its simple name"),
		Stripped.Contains(TEXT("add_class_using_subject<public>:=class(mesh_component)")));

	const FVerseCodeModelTestScope Reparsed(GeneratedText + FixtureText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.GetCodeModel().FindClass(ClassPath).Pin();
	if (TestNotNull(TEXT("Generated class resolves"), Class.Get())
		&& TestEqual(TEXT("Supertype count"), Class->GetSupertypes().Num(), 1))
	{
		TestEqual(TEXT("Supertype"), Class->GetSupertypes()[0].GetVersePath().ToString(),
			FString(TEXT("/Verse.org/SceneGraph/mesh_component")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassInheritedMembersTest, "System.VerseCodeModel.AddClass.InheritedMembers", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassInheritedMembersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT("add_class_inherited_base<public> := class:\n    Size<public>:float = 1.0\n");
	const UE::Core::FVersePath BasePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_inherited_base"));
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_inherited_subject"));

	FString GeneratedText;
	{
		const FVerseCodeModelTestScope Scope(FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		if (!TestTrue(TEXT("Added"), CodeModel.AddClass(ClassPath).IsValid()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
		const TSharedPtr<FVerseCodeModelClass> Base = CodeModel.FindClass(BasePath).Pin();
		if (!TestNotNull(TEXT("Added class resolves"), Class.Get()) || !TestNotNull(TEXT("Base resolves"), Base.Get()))
		{
			return false;
		}

		TestFalse(TEXT("No inherited member before a supertype"), Class->GetField(TEXT("Size")).IsValid());

		if (!TestTrue(TEXT("Supertype added"), Class->AddSupertype(BasePath).bOk))
		{
			return false;
		}

		const TArray<TSharedRef<const FVerseCodeModelField>> Members = Class->GetFields(EVerseCodeModelFieldFilter::All);
		if (TestEqual(TEXT("One member, inherited"), Members.Num(), 1))
		{
			TestTrue(TEXT("Size is inherited"), Class->IsFieldInherited(TEXT("Size")));
			TestEqual(TEXT("Size is the base's own field"), Members[0]->GetVersePath().ToString(),
				UE::VerseCodeModel::Private::MakeChildVersePath(BasePath, TEXT("Size")).ToString());
		}
		TestEqual(TEXT("The class declares nothing yet"), Class->GetFields().Num(), 0);

		TestTrue(TEXT("Removing the supertype hides its members"), Class->RemoveSupertype(BasePath).bOk);
		TestFalse(TEXT("No inherited member after removal"), Class->GetField(TEXT("Size")).IsValid());

		TestTrue(TEXT("Supertype added back"), Class->AddSupertype(BasePath).bOk);

		const TSharedPtr<FVerseCodeModelFloatValue> Size =
			ResolveMutableValueAs<FVerseCodeModelFloatValue>(Class->RequestFieldOverride(TEXT("Size")).Node);
		if (!TestNotNull(TEXT("Overrides the inherited float"), Size.Get()))
		{
			return false;
		}

		Size->SetValue(7.5);

		const TSharedPtr<const FVerseCodeModelField> BaseSize = Base->GetField(TEXT("Size")).Pin();
		const TSharedPtr<const FVerseCodeModelFloatValue> BaseValue =
			BaseSize.IsValid() ? CastNode<FVerseCodeModelFloatValue>(BaseSize->GetValue().Pin()) : nullptr;
		if (TestNotNull(TEXT("Base Size is a float"), BaseValue.Get()))
		{
			TestEqual(TEXT("Editing the override leaves the base alone"), BaseValue->GetValue(), 1.0);
		}

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(ClassPath, GeneratedText)))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(GeneratedText);
	TestTrue(TEXT("The class names its supertype"),
		Stripped.Contains(TEXT("add_class_inherited_subject<public>:=class(add_class_inherited_base)")));
	TestTrue(TEXT("The override is declared"), Stripped.Contains(TEXT("Size<override>:float=7.5")));

	const FVerseCodeModelTestScope Reparsed(FixtureText + GeneratedText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.GetCodeModel().FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("Generated class resolves"), Class.Get()))
	{
		return false;
	}

	const TSharedPtr<const FVerseCodeModelField> Size = Class->GetField(TEXT("Size")).Pin();
	if (TestNotNull(TEXT("Size field"), Size.Get()))
	{
		TestTrue(TEXT("Size is an override"), Size->GetOrigin() == EVerseCodeModelMemberOrigin::Override);
		const TSharedPtr<const FVerseCodeModelFloatValue> Float = CastNode<FVerseCodeModelFloatValue>(Size->GetValue().Pin());
		if (TestNotNull(TEXT("Size is a float"), Float.Get()))
		{
			TestEqual(TEXT("Size"), Float->GetValue(), 7.5);
		}
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassInheritedEpicInternalMembersTest, "System.VerseCodeModel.AddClass.InheritedEpicInternalMembers", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassInheritedEpicInternalMembersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT("add_class_epic_internal_existing<public> := class {}\n"), { TEXT("/Verse.org/SceneGraph/mesh_component") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_epic_internal_subject"));
	if (!TestTrue(TEXT("Added"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("Added class resolves"), Class.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Supertype added"), Class->AddSupertype(UE::VerseCodeModel::Private::MakeVersePath(TEXT("/Verse.org/SceneGraph/mesh_component"))).bOk);

	for (const TCHAR* FieldName : { TEXT("Mesh"), TEXT("HiddenInGame"), TEXT("CastShadow") })
	{
		TestTrue(*FString::Printf(TEXT("%s is inherited from mesh_component"), FieldName), Class->GetField(FieldName).IsValid());
	}

	TestTrue(TEXT("An epic_internal member can be overridden"), Class->RequestFieldOverride(TEXT("Mesh")).IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassRegenerateEmptyTest, "System.VerseCodeModel.AddClass.RegenerateEmpty", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassRegenerateEmptyTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT("add_class_regenerate_empty_existing<public> := class {}\n");
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_regenerate_empty_subject"));

	FString GeneratedText;
	{
		const FVerseCodeModelTestScope Scope(FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		if (!TestTrue(TEXT("Added"), CodeModel.AddClass(ClassPath).IsValid()))
		{
			return false;
		}

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(ClassPath, GeneratedText)))
		{
			return false;
		}
	}

	TestTrue(TEXT("The class is declared empty"),
		StripWhitespace(GeneratedText).Contains(TEXT("add_class_regenerate_empty_subject<public>:=class{}")));

	const FVerseCodeModelTestScope Reparsed(FixtureText + GeneratedText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Reparsed.GetCodeModel().FindClass(ClassPath).Pin();
	if (TestNotNull(TEXT("Generated class resolves"), Class.Get()))
	{
		TestEqual(TEXT("Field count"), Class->GetFields().Num(), 0);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassReferenceAddedClassTest, "System.VerseCodeModel.AddClass.ReferenceAddedClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassReferenceAddedClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT("add_class_ref_existing<public> := class {}\n");
	const UE::Core::FVersePath TargetPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_ref_target"));
	const UE::Core::FVersePath HolderPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_ref_holder"));

	FString GeneratedText;
	{
		const FVerseCodeModelTestScope Scope(FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		if (!TestTrue(TEXT("Target added"), CodeModel.AddClass(TargetPath).IsValid())
			|| !TestTrue(TEXT("Holder added"), CodeModel.AddClass(HolderPath).IsValid()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Target = CodeModel.FindClass(TargetPath).Pin();
		const TSharedPtr<FVerseCodeModelClass> Holder = CodeModel.FindClass(HolderPath).Pin();
		if (!TestNotNull(TEXT("Target resolves"), Target.Get()) || !TestNotNull(TEXT("Holder resolves"), Holder.Get()))
		{
			return false;
		}

		TestTrue(TEXT("Target field added"),
			Target->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).IsValid());
		TestTrue(TEXT("An added class can be instantiated"), Target->CanInstantiate());

		const TSharedPtr<FVerseCodeModelValue> TargetValue = CodeModel.MakeValueForClass(TargetPath);
		if (!TestNotNull(TEXT("An added class makes a value"), TargetValue.Get()))
		{
			return false;
		}

		TestTrue(TEXT("Holder field added"), Holder->AddField(TEXT("Target"), TargetValue.ToSharedRef()).IsValid());

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(HolderPath, GeneratedText)))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(GeneratedText);
	TestTrue(TEXT("The added class is declared and instantiated by its simple name"),
		Stripped.Contains(TEXT("Target<public>:add_class_ref_target=add_class_ref_target{}")));
	TestFalse(TEXT("A member equal to the added class's own value is left out"), GeneratedText.Contains(TEXT("Count")));
	TestFalse(TEXT("An added class in the same module needs no using"), GeneratedText.Contains(TEXT("using")));

	const FString TargetText = TEXT("add_class_ref_target<public> := class:\n    Count<public>:int = 3\n");
	const FVerseCodeModelTestScope Reparsed(FixtureText + TargetText + GeneratedText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassReferenceAddedClassOtherModuleTest, "System.VerseCodeModel.AddClass.ReferenceAddedClassOtherModule", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassReferenceAddedClassOtherModuleTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT(
		"add_class_ref_sub<public> := module:\n"
		"    add_class_ref_anchor<public> := class {}\n");
	const UE::Core::FVersePath HolderPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_ref_other_holder"));
	const TArray<TPair<FName, TSharedRef<FVerseCodeModelValue>>> NoMembers;

	FString GeneratedText;
	{
		const FVerseCodeModelTestScope Scope(FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		if (!TestTrue(TEXT("Holder added"), CodeModel.AddClass(HolderPath).IsValid()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Holder = CodeModel.FindClass(HolderPath).Pin();
		if (!TestNotNull(TEXT("Holder resolves"), Holder.Get()))
		{
			return false;
		}

		// Built by hand: AddClass only adds into source modules, not an inline one, and the writer only
		// needs a class path whose module resolves.
		TestTrue(TEXT("Holder field added"),
			Holder->AddField(TEXT("Other"), FVerseCodeModelValue::Make<FVerseCodeModelArchetypeValue>(
				FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_ref_sub/add_class_ref_other")), NoMembers,
				/*bInCanInstantiate*/ true)).IsValid());

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(HolderPath, GeneratedText)))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(GeneratedText);
	TestFalse(TEXT("A sibling module needs no using"), Stripped.Contains(TEXT("using")));
	TestTrue(TEXT("The added class is named through its module"),
		Stripped.Contains(TEXT("Other<public>:add_class_ref_sub.add_class_ref_other=add_class_ref_sub.add_class_ref_other{}")));

	const FString ModuleText = TEXT(
		"add_class_ref_sub<public> := module:\n"
		"    add_class_ref_other<public> := class {}\n");
	const FVerseCodeModelTestScope Reparsed(ModuleText + GeneratedText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassCanInstantiateRefusalsTest, "System.VerseCodeModel.AddClass.CanInstantiateRefusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassCanInstantiateRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT(
		"add_class_gate_base<public> := class:\n"
		"    Value<public>:int\n");
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_gate_subject"));

	const FVerseCodeModelTestScope Scope(FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	if (!TestTrue(TEXT("Added"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("Added class resolves"), Class.Get()))
	{
		return false;
	}

	TestTrue(TEXT("With no supertype it can be instantiated"), Class->CanInstantiate());

	TestTrue(TEXT("Supertype added"), Class->AddSupertype(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_gate_base"))).bOk);
	TestFalse(TEXT("An inherited member with no default refuses it"), Class->CanInstantiate());
	TestNull(TEXT("And no value is made for it"), CodeModel.MakeValueForClass(ClassPath).Get());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassReferenceSiblingSameNameTest, "System.VerseCodeModel.AddClass.ReferenceSiblingSameName", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassReferenceSiblingSameNameTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	// A material and its texture imported under one name, each in its own asset-type folder.
	const FString FixtureText = TEXT(
		"ref_same_textures<public> := module:\n"
		"    ref_same<public> := class {}\n");
	const UE::Core::FVersePath TargetPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ref_same_textures/ref_same"));
	const UE::Core::FVersePath HolderModulePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ref_same_materials"));
	const UE::Core::FVersePath HolderPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ref_same_materials/ref_same"));

	FString GeneratedText;
	{
		const FVerseCodeModelTestScope Scope(FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		if (!TestTrue(TEXT("The holder's module added"), CodeModel.AddModule(HolderModulePath).IsValid())
			|| !TestTrue(TEXT("Holder added"), CodeModel.AddClass(HolderPath).IsValid()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Holder = CodeModel.FindClass(HolderPath).Pin();
		const TSharedPtr<FVerseCodeModelValue> TargetValue = CodeModel.MakeValueForClass(TargetPath);
		if (!TestNotNull(TEXT("Holder resolves"), Holder.Get()) || !TestNotNull(TEXT("Target makes a value"), TargetValue.Get()))
		{
			return false;
		}

		TestTrue(TEXT("Field added"), Holder->AddField(TEXT("Texture"), TargetValue.ToSharedRef()).IsValid());

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(HolderPath, GeneratedText))
			|| !VerseCodeModelAddClassTestsPrivate::RecompileWithAdded(*this, Scope, FixtureText, { HolderModulePath }, { HolderPath }))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(GeneratedText);
	TestFalse(TEXT("The sibling module is not brought into scope"), Stripped.Contains(TEXT("using")));
	TestTrue(TEXT("The same-named class is named through its module"),
		Stripped.Contains(TEXT("Texture<public>:ref_same_textures.ref_same=ref_same_textures.ref_same{}")));
	TestFalse(TEXT("The file declares no module: its folder stands for it"), Stripped.Contains(TEXT(":=module")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassIntoMissingFolderTest, "System.VerseCodeModel.AddClass.IntoMissingFolder", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassIntoMissingFolderTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT("add_class_missing_folder_existing<public> := class {}\n");
	const UE::Core::FVersePath ModulePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_new_folder"));
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_new_folder/add_class_new_folder_subject"));

	FString GeneratedText;
	{
		const FVerseCodeModelTestScope Scope(FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		TestFalse(TEXT("A class in a module that does not exist is refused"), CodeModel.AddClass(ClassPath).IsValid());
		if (!TestTrue(TEXT("The module added"), CodeModel.AddModule(ModulePath).IsValid())
			|| !TestTrue(TEXT("Added into a module no build has seen"), CodeModel.AddClass(ClassPath).IsValid()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
		if (!TestNotNull(TEXT("Added class resolves"), Class.Get()))
		{
			return false;
		}

		TestTrue(TEXT("Supertype added"), Class->AddSupertype(UE::VerseCodeModel::Private::MakeVersePath(TEXT("/Verse.org/SceneGraph/mesh_component"))).bOk);

		const FString FilePath = CodeModel.Source().GetClassSourceFilePath(ClassPath);
		TestTrue(*FString::Printf(TEXT("Its file is in a folder named after the module: %s"), *FilePath),
			FilePath.EndsWith(TEXT("/add_class_new_folder/add_class_new_folder_subject.verse")));

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(ClassPath, GeneratedText))
			|| !VerseCodeModelAddClassTestsPrivate::RecompileWithAdded(*this, Scope, FixtureText, { ModulePath }, { ClassPath }))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Built = CodeModel.FindClass(ClassPath).Pin();
		if (TestNotNull(TEXT("The class resolves after the build"), Built.Get()))
		{
			TestEqual(TEXT("Supertype count"), Built->GetSupertypes().Num(), 1);
		}
	}

	const FString Stripped = StripWhitespace(GeneratedText);
	TestTrue(TEXT("The supertype's module is brought into scope"), Stripped.Contains(TEXT("using{/Verse.org/SceneGraph}"), ESearchCase::CaseSensitive));
	TestTrue(TEXT("The class is declared"), Stripped.Contains(TEXT("add_class_new_folder_subject<public>:=class(mesh_component)")));
	TestFalse(TEXT("The file declares no module: its folder stands for it"), Stripped.Contains(TEXT(":=module")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassIntoInlineModuleTest, "System.VerseCodeModel.AddClass.IntoInlineModule", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassIntoInlineModuleTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT(
		"add_class_inline_host<public> := module:\n"
		"    add_class_inline_existing<public> := class {}\n");
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_inline_host/add_class_inline_subject"));

	const FVerseCodeModelTestScope Scope(FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	if (!TestTrue(TEXT("Added into an inline module"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("Added class resolves"), Class.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Field added"),
		Class->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).IsValid());

	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(ClassPath);
	TestTrue(*FString::Printf(TEXT("Its file is in a folder named after the inline module: %s"), *FilePath),
		FilePath.EndsWith(TEXT("/add_class_inline_host/add_class_inline_subject.verse")));

	FString GeneratedText;
	if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(ClassPath, GeneratedText)))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(GeneratedText);
	TestFalse(TEXT("The folder stands for the module: the file does not declare it again"), Stripped.Contains(TEXT(":=module")));
	TestTrue(TEXT("The class is declared"), Stripped.Contains(TEXT("add_class_inline_subject<public>:=class")));
	TestTrue(TEXT("The field is written"), Stripped.Contains(TEXT("Count<public>:int=3")));

	// Both parts of the host module in one program: the fixture's declaration and the folder's file.
	if (!TestTrue(TEXT("The two parts compile"), Scope.RecompileWithClassFiles(FixtureText, { ClassPath })))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Generated = CodeModel.FindClass(ClassPath).Pin();
	const TSharedPtr<FVerseCodeModelClass> Existing = CodeModel.FindClass(
		FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_inline_host/add_class_inline_existing"))).Pin();
	TestNotNull(TEXT("Generated class resolves"), Generated.Get());
	TestNotNull(TEXT("The part merged: the host's existing class still resolves"), Existing.Get());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassReferenceAcrossMissingFoldersTest, "System.VerseCodeModel.AddClass.ReferenceAcrossMissingFolders", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassReferenceAcrossMissingFoldersTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT("add_class_across_existing<public> := class {}\n");
	const UE::Core::FVersePath HolderModulePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_new_a"));
	const UE::Core::FVersePath TargetModulePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_new_b"));
	const UE::Core::FVersePath HolderPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_new_a/add_class_across_holder"));
	const UE::Core::FVersePath PeerPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_new_a/add_class_across_peer"));
	const UE::Core::FVersePath TargetPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_class_new_b/add_class_across_target"));

	FString GeneratedText;
	{
		const FVerseCodeModelTestScope Scope(FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		if (!TestTrue(TEXT("The holder's module added"), CodeModel.AddModule(HolderModulePath).IsValid())
			|| !TestTrue(TEXT("The target's module added"), CodeModel.AddModule(TargetModulePath).IsValid())
			|| !TestTrue(TEXT("Holder added"), CodeModel.AddClass(HolderPath).IsValid())
			|| !TestTrue(TEXT("Peer added"), CodeModel.AddClass(PeerPath).IsValid())
			|| !TestTrue(TEXT("Target added"), CodeModel.AddClass(TargetPath).IsValid()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Holder = CodeModel.FindClass(HolderPath).Pin();
		const TSharedPtr<FVerseCodeModelValue> PeerValue = CodeModel.MakeValueForClass(PeerPath);
		const TSharedPtr<FVerseCodeModelValue> TargetValue = CodeModel.MakeValueForClass(TargetPath);
		if (!TestNotNull(TEXT("Holder resolves"), Holder.Get())
			|| !TestNotNull(TEXT("Peer makes a value"), PeerValue.Get())
			|| !TestNotNull(TEXT("Target makes a value"), TargetValue.Get()))
		{
			return false;
		}

		TestTrue(TEXT("Peer field added"), Holder->AddField(TEXT("Peer"), PeerValue.ToSharedRef()).IsValid());
		TestTrue(TEXT("Target field added"), Holder->AddField(TEXT("Target"), TargetValue.ToSharedRef()).IsValid());

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(HolderPath, GeneratedText))
			|| !VerseCodeModelAddClassTestsPrivate::RecompileWithAdded(*this, Scope, FixtureText, { HolderModulePath, TargetModulePath }, { HolderPath, PeerPath, TargetPath }))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(GeneratedText);
	TestFalse(TEXT("Neither missing folder needs a using"), Stripped.Contains(TEXT("using")));
	TestTrue(TEXT("The peer is written by its simple name"),
		Stripped.Contains(TEXT("Peer<public>:add_class_across_peer=add_class_across_peer{}")));
	TestTrue(TEXT("The target is named through its missing folder"),
		Stripped.Contains(TEXT("Target<public>:add_class_new_b.add_class_across_target=add_class_new_b.add_class_across_target{}")));
	TestFalse(TEXT("The file declares no module: its folder stands for it"), Stripped.Contains(TEXT(":=module")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassReferenceDeclaredAsSupertypeTest, "System.VerseCodeModel.AddClass.ReferenceDeclaredAsSupertype", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassReferenceDeclaredAsSupertypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT(
		"decl_mod<public> := module:\n"
		"    decl_base<public> := class {}\n");
	const UE::Core::FVersePath BasePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("decl_mod/decl_base"));
	const UE::Core::FVersePath SubPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("decl_sub"));
	const UE::Core::FVersePath HolderPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("decl_holder"));

	FString GeneratedText;
	{
		const FVerseCodeModelTestScope Scope(FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		if (!TestTrue(TEXT("Sub added"), CodeModel.AddClass(SubPath).IsValid())
			|| !TestTrue(TEXT("Holder added"), CodeModel.AddClass(HolderPath).IsValid()))
		{
			return false;
		}

		const TSharedPtr<FVerseCodeModelClass> Sub = CodeModel.FindClass(SubPath).Pin();
		const TSharedPtr<FVerseCodeModelClass> Holder = CodeModel.FindClass(HolderPath).Pin();
		if (!TestNotNull(TEXT("Sub resolves"), Sub.Get()) || !TestNotNull(TEXT("Holder resolves"), Holder.Get()))
		{
			return false;
		}

		TestTrue(TEXT("Supertype added"), Sub->AddSupertype(BasePath).bOk);
		TestTrue(TEXT("The added class is a subtype of its supertype"), Sub->IsSubtypeOf(BasePath));

		const TSharedPtr<FVerseCodeModelValue> SubValue = CodeModel.MakeValueForClass(SubPath, BasePath);
		const FVerseCodeModelArchetypeValue* SubArchetype = CastNode<FVerseCodeModelArchetypeValue>(SubValue.Get());
		if (!TestNotNull(TEXT("A value declared as the supertype is made"), SubArchetype))
		{
			return false;
		}

		TestEqual(TEXT("It instantiates the class"), SubArchetype->GetTypeVersePath().ToString(), SubPath.ToString());
		TestEqual(TEXT("It declares the supertype's path"), SubArchetype->GetDeclaredType().GetVersePath().ToString(), BasePath.ToString());
		TestEqual(TEXT("It declares the supertype's name"), SubArchetype->GetDeclaredType().ToDisplayText(), FString(TEXT("decl_base")));

		TestTrue(TEXT("Holder field added"), Holder->AddField(TEXT("Part"), SubValue.ToSharedRef()).IsValid());

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(HolderPath, GeneratedText)))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(GeneratedText);
	TestTrue(TEXT("Declared as the supertype, instantiated as the class"), Stripped.Contains(TEXT("Part<public>:decl_mod.decl_base=decl_sub{}")));
	TestFalse(TEXT("The supertype's sibling module needs no using"), Stripped.Contains(TEXT("using")));

	const FString SubText = TEXT("decl_sub<public> := class(decl_mod.decl_base) {}\n");
	const FVerseCodeModelTestScope Reparsed(FixtureText + SubText + GeneratedText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassDeclaredTypeRefusalsTest, "System.VerseCodeModel.AddClass.DeclaredTypeRefusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassDeclaredTypeRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(
		"decl_refusal_base<public> := class {}\n"
		"decl_refusal_unrelated<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const UE::Core::FVersePath BasePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("decl_refusal_base"));
	const UE::Core::FVersePath UnrelatedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("decl_refusal_unrelated"));
	const UE::Core::FVersePath SubPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("decl_refusal_sub"));

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	if (!TestTrue(TEXT("Sub added"), CodeModel.AddClass(SubPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Sub = CodeModel.FindClass(SubPath).Pin();
	if (!TestNotNull(TEXT("Sub resolves"), Sub.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Supertype added"), Sub->AddSupertype(BasePath).bOk);

	TestNull(TEXT("A class it does not inherit is refused"), CodeModel.MakeValueForClass(SubPath, UnrelatedPath).Get());
	TestNull(TEXT("A compiled class declared as an unrelated one is refused"), CodeModel.MakeValueForClass(BasePath, UnrelatedPath).Get());
	TestTrue(TEXT("Supertype removed"), Sub->RemoveSupertype(BasePath).bOk);
	TestFalse(TEXT("A removed supertype no longer counts"), Sub->IsSubtypeOf(BasePath));

	const TSharedPtr<FVerseCodeModelValue> SelfDeclared = CodeModel.MakeValueForClass(SubPath, SubPath);
	if (TestNotNull(TEXT("The class itself can be the declared type"), SelfDeclared.Get()))
	{
		TestEqual(TEXT("And is declared by its own name"), SelfDeclared->GetDeclaredType().ToDisplayText(), FString(TEXT("decl_refusal_sub")));
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassReAddAfterRemoveTest, "System.VerseCodeModel.AddClass.ReAddAfterRemove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassReAddAfterRemoveTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	// Added, taken out, added again before any build: the second add has to go through, and its file has to end up
	// with one declaration of it, not the removal of one plus another.
	const FVerseCodeModelTestScope Scope(TEXT("readd_host<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath HostPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("readd_host"));
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("readd_subject"));

	if (!TestTrue(TEXT("Added"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> First = CodeModel.FindClass(ClassPath).Pin();
	TestTrue(TEXT("The first add refuses a second while the class stands"), First.IsValid() && !CodeModel.AddClass(ClassPath).IsValid());
	TestTrue(TEXT("Taken out"), CodeModel.RemoveClass(ClassPath).bOk);
	TestFalse(TEXT("Which the path query reads as no class"), CodeModel.Query().HasVersePath(ClassPath));

	if (!TestTrue(TEXT("Added again"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Second = CodeModel.FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("The second add resolves"), Second.Get()))
	{
		return false;
	}

	TestTrue(TEXT("A fresh instance, not the removed one revived"), Second != First);
	TestTrue(TEXT("Added, not removed"), Second->IsDeclarationAdded() && !Second->IsDeclarationRemoved());
	TestTrue(TEXT("Takes a field"), Second->AddField(TEXT("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(int64(3))).IsValid());

	// Opened first: a file is regenerated for an open class only.
	if (!TestTrue(TEXT("The host resolves"), CodeModel.FindClass(HostPath).IsValid()))
	{
		return false;
	}

	FString Generated;
	if (!TestTrue(TEXT("The class's file regenerates"), CodeModel.Source().RegenerateClassSourceText(ClassPath, Generated)))
	{
		return false;
	}

	const FString Stripped = StripWhitespace(Generated);
	int32 Declarations = 0;
	for (int32 Index = Stripped.Find(TEXT("readd_subject<public>:=class")); Index != INDEX_NONE; Index = Stripped.Find(TEXT("readd_subject<public>:=class"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + 1))
	{
		++Declarations;
	}
	TestEqual(TEXT("Declared once"), Declarations, 1);
	TestTrue(TEXT("With the second add's field"), Stripped.Contains(TEXT("Count<public>:int=3")));

	// A class the build declares is not re-added over its removal: its declaration is in source until the save takes it out.
	TestTrue(TEXT("The host is taken out"), CodeModel.RemoveClass(HostPath).bOk);
	TestFalse(TEXT("A compiled class flagged removed refuses an add until its save"), CodeModel.AddClass(HostPath).IsValid());
	TestFalse(TEXT("Though queries read it as gone"), CodeModel.Query().HasVersePath(HostPath));

	return true;
}

// An interface and a struct are added as a class is, with their kind fixed from the start: alone and into an
// inline module, each written and compiled.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassKindsTest, "System.VerseCodeModel.AddClass.Kinds", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassKindsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT(
		"add_kind_host<public> := class:\n"
		"    Value<public>:int = 1\n"
		"add_kind_module<public> := module:\n"
		"    add_kind_existing<public> := class {}\n");

	struct FCase
	{
		const TCHAR* Name;
		EVerseCodeModelClassKind Kind;
		const TCHAR* Keyword;
	};
	const FCase Cases[] =
	{
		{ TEXT("add_kind_interface"), EVerseCodeModelClassKind::Interface, TEXT("interface") },
		{ TEXT("add_kind_struct"), EVerseCodeModelClassKind::Struct, TEXT("struct") },
		{ TEXT("add_kind_module/add_kind_interface_inline"), EVerseCodeModelClassKind::Interface, TEXT("interface") },
		{ TEXT("add_kind_module/add_kind_struct_inline"), EVerseCodeModelClassKind::Struct, TEXT("struct") },
		{ TEXT("add_kind_class"), EVerseCodeModelClassKind::Class, TEXT("class") },
	};

	for (const FCase& Case : Cases)
	{
		const FVerseCodeModelTestScope Scope(FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(Case.Name);
		TSharedPtr<FVerseCodeModelClass> Added;
		switch (Case.Kind)
		{
		case EVerseCodeModelClassKind::Class:
			Added = CodeModel.AddClass(ClassPath).Pin();
			break;
		case EVerseCodeModelClassKind::Interface:
			Added = CodeModel.AddInterface(ClassPath).Pin();
			break;
		case EVerseCodeModelClassKind::Struct:
			Added = CodeModel.AddStruct(ClassPath).Pin();
			break;
		}

		if (!TestNotNull(*FString::Printf(TEXT("%s: added"), Case.Name), Added.Get()))
		{
			continue;
		}

		TestTrue(*FString::Printf(TEXT("%s: the kind it was added as"), Case.Name), Added->GetClassKind() == Case.Kind);
		TestTrue(*FString::Printf(TEXT("%s: empty"), Case.Name), Added->GetFields().IsEmpty() && Added->GetSupertypes().IsEmpty() && Added->GetSpecifiers().IsEmpty());
		TestTrue(*FString::Printf(TEXT("%s: public"), Case.Name), Added->GetAccess().GetLevel() == EVerseCodeModelAccess::Public);
		TestEqual(*FString::Printf(TEXT("%s: instantiable unless an interface"), Case.Name), Added->CanInstantiate(), Case.Kind != EVerseCodeModelClassKind::Interface);
		TestTrue(*FString::Printf(TEXT("%s: takes a field"), Case.Name), Added->AddField(TEXT("Size"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(2)).IsValid());

		FString Text;
		if (!TestTrue(*FString::Printf(TEXT("%s: regenerated"), Case.Name), CodeModel.Source().RegenerateClassSourceText(ClassPath, Text)))
		{
			continue;
		}

		TestTrue(*FString::Printf(TEXT("%s: declared with its keyword in %s"), Case.Name, *Text),
			StripWhitespace(Text).Contains(FString::Printf(TEXT("%s<public>:=%s:"), *GetVersePathLeaf(ClassPath), Case.Keyword)));

		TestTrue(*FString::Printf(TEXT("%s: compiles"), Case.Name), FVerseCodeModelTestScope(FixtureText + Text).IsValid());
	}

	return true;
}

// The kind's rules hold from the moment it is added.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassKindRulesTest, "System.VerseCodeModel.AddClass.KindRules", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassKindRulesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(
		"add_rule_class<public> := class:\n"
		"    Value<public>:int = 1\n"
		"add_rule_interface<public> := interface {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_rule_class"));
	const UE::Core::FVersePath InterfacePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_rule_interface"));
	const TSharedPtr<FVerseCodeModelClass> Struct = CodeModel.AddStruct(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_rule_struct"))).Pin();
	const TSharedPtr<FVerseCodeModelClass> Interface = CodeModel.AddInterface(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_rule_added_interface"))).Pin();
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("add_rule_class"));
	if (!TestNotNull(TEXT("A struct added"), Struct.Get()) || !TestNotNull(TEXT("An interface added"), Interface.Get()) || !Class.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("A struct takes no supertype"), Struct->CanAddSupertype(InterfacePath).bOk);
	TestFalse(TEXT("A struct takes no block clause"), Struct->CanAddBlockClause().bOk || Struct->AddBlockClause(TEXT("X := 1")).IsValid());
	TestFalse(TEXT("An added interface takes no block clause"), Interface->CanAddBlockClause().bOk);
	TestFalse(TEXT("An added interface inherits no class"), Interface->CanAddSupertype(ClassPath).bOk);
	TestTrue(TEXT("An added interface inherits an interface"), Interface->AddSupertype(InterfacePath).bOk);
	TestTrue(TEXT("A class implements the added interface"), Class->AddSupertype(Interface->GetVersePath()).bOk);
	TestFalse(TEXT("A class does not inherit the added struct"), Class->CanAddSupertype(Struct->GetVersePath()).bOk);

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassInlineModuleFolderTest, "System.VerseCodeModel.AddClass.InlineModuleFolder", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassInlineModuleFolderTest::RunTest(const FString& Parameters)
{
	using UE::VerseCodeModel::Tests::FVerseCodeModelEditorTestFile;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FVerseCodeModelEditorTestFile File(TEXT("vcm_acf_host"), TEXT(R"(vcm_acf_host<public> := class {}

vcm_acf_outer<public> := module:
    vcm_acf_inner<public> := module:
        vcm_acf_limit<public>:int = 2
)"));
	if (!File.ReportCompiled(*this))
	{
		return false;
	}

	UVerseCodeModelSubsystem* Subsystem = UVerseCodeModelSubsystem::Get();
	if (!TestNotNull(TEXT("The editor has a code model"), Subsystem))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Subsystem->GetMutableCodeModel();
	const UE::Core::FVersePath OuterPath = MakeChildVersePath(File.GetModulePath(), TEXT("vcm_acf_outer"));
	const UE::Core::FVersePath InnerPath = MakeChildVersePath(OuterPath, TEXT("vcm_acf_inner"));
	const UE::Core::FVersePath ClassPath = MakeChildVersePath(InnerPath, TEXT("vcm_acf_added"));
	const FString OuterFolder = FPaths::Combine(FPaths::GetPath(File.GetFilePath()), TEXT("vcm_acf_outer"));
	const FString InnerFolder = FPaths::Combine(OuterFolder, TEXT("vcm_acf_inner"));
	const FString ExpectedFilePath = FPaths::Combine(InnerFolder, TEXT("vcm_acf_added.verse"));

	if (!TestTrue(TEXT("A class is added to the inline module"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return false;
	}

	const FString DerivedFilePath = CodeModel.Source().GetClassSourceFilePath(ClassPath);
	TestTrue(*FString::Printf(TEXT("Its file is in a folder named after each inline module: %s"), *DerivedFilePath), FPaths::IsSamePath(DerivedFilePath, ExpectedFilePath));

	TestTrue(TEXT("The class saves"), CodeModel.Save(ClassPath));

	FString Written;
	bool bBuilt = false;
	if (TestTrue(TEXT("The save made the folders and the file"), FFileHelper::LoadFileToString(Written, *ExpectedFilePath)))
	{
		AddInfo(FString::Printf(TEXT("The new file holds:\n%s"), *Written));
		TestTrue(TEXT("Declaring the class"), StripWhitespace(Written).Contains(TEXT("vcm_acf_added")));
		TestFalse(TEXT("With no module spelled around it"), StripWhitespace(Written).Contains(TEXT(":=module")));

		IAssetRegistry::GetChecked().VerseCreated(ExpectedFilePath);
		ISolarisModule::Get().InvalidateCachedAllVersePackages();
		bBuilt = ISolarisEditorModule::Get().BuildScripts(ISolarisEditorModule::EBuildScriptsInstigator::Unattended);
	}

	if (TestTrue(TEXT("The program builds with the folder beside the declaration"), bBuilt))
	{
		TestTrue(TEXT("The class is in the inline module"), CodeModel.Program().HasVersePath(ClassPath));
		TestTrue(TEXT("Which still has what the file declares in it"), CodeModel.Program().HasVersePath(MakeChildVersePath(InnerPath, TEXT("vcm_acf_limit"))));
	}

	// The file and its folders are the test's own: they go before the host file's own clean-up rebuilds the program.
	IFileManager::Get().Delete(*ExpectedFilePath, /*bRequireExists*/ false, /*bEvenReadOnly*/ true);
	IAssetRegistry::GetChecked().VerseDeleted(ExpectedFilePath);
	IFileManager::Get().DeleteDirectory(*InnerFolder, /*bRequireExists*/ false, /*bTree*/ false);
	IFileManager::Get().DeleteDirectory(*OuterFolder, /*bRequireExists*/ false, /*bTree*/ false);
	CodeModel.DiscardEdits();
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class added to a module that AddModule made, saved alone: the folder that holds the class's file does not state the
// module's access, so the module's own file has to be on disk too.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassIntoAddedModuleSavedAloneTest, "System.VerseCodeModel.AddClass.IntoAddedModuleSavedAlone", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassIntoAddedModuleSavedAloneTest::RunTest(const FString& Parameters)
{
	using UE::VerseCodeModel::Tests::FVerseCodeModelEditorTestFile;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FVerseCodeModelEditorTestFile File(TEXT("vcm_acm_host"), TEXT("vcm_acm_host<public> := class {}\n"));
	if (!File.ReportCompiled(*this))
	{
		return false;
	}

	UVerseCodeModelSubsystem* Subsystem = UVerseCodeModelSubsystem::Get();
	if (!TestNotNull(TEXT("The editor has a code model"), Subsystem))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Subsystem->GetMutableCodeModel();
	const UE::Core::FVersePath ModulePath = MakeChildVersePath(File.GetModulePath(), TEXT("vcm_acm_new"));
	const UE::Core::FVersePath ClassPath = MakeChildVersePath(ModulePath, TEXT("vcm_acm_thing"));
	const FString ModuleFilePath = FPaths::Combine(FPaths::GetPath(File.GetFilePath()), TEXT("vcm_acm_new.verse"));
	const FString ModuleFolder = FPaths::Combine(FPaths::GetPath(File.GetFilePath()), TEXT("vcm_acm_new"));
	const FString ClassFilePath = FPaths::Combine(ModuleFolder, TEXT("vcm_acm_thing.verse"));

	if (!TestTrue(TEXT("A module is added"), CodeModel.AddModule(ModulePath).IsValid())
		|| !TestTrue(TEXT("A class is added to it"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		CodeModel.DiscardEdits();
		return false;
	}

	const FString DerivedFilePath = CodeModel.Source().GetClassSourceFilePath(ClassPath);
	TestTrue(*FString::Printf(TEXT("The class's file is in a folder named after the module: %s"), *DerivedFilePath), FPaths::IsSamePath(DerivedFilePath, ClassFilePath));

	TestTrue(TEXT("The class saves, alone"), CodeModel.Save(ClassPath));

	FString WrittenClass;
	bool bBuilt = false;
	if (TestTrue(TEXT("The save made the folder and the class's file"), FFileHelper::LoadFileToString(WrittenClass, *ClassFilePath)))
	{
		AddInfo(FString::Printf(TEXT("The class's file holds:\n%s"), *WrittenClass));
		TestFalse(TEXT("With no module spelled around the class"), StripWhitespace(WrittenClass).Contains(TEXT(":=module")));

		FString WrittenModule;
		if (TestTrue(TEXT("The save wrote the module's own file too"), FFileHelper::LoadFileToString(WrittenModule, *ModuleFilePath)))
		{
			AddInfo(FString::Printf(TEXT("The module's file holds:\n%s"), *WrittenModule));
			TestTrue(TEXT("Which declares the module public"), StripWhitespace(WrittenModule).Contains(TEXT("vcm_acm_new<public>:=module")));
			IAssetRegistry::GetChecked().VerseCreated(ModuleFilePath);
		}

		IAssetRegistry::GetChecked().VerseCreated(ClassFilePath);
		ISolarisModule::Get().InvalidateCachedAllVersePackages();
		bBuilt = ISolarisEditorModule::Get().BuildScripts(ISolarisEditorModule::EBuildScriptsInstigator::Unattended);
	}

	if (TestTrue(TEXT("The program builds"), bBuilt))
	{
		TestTrue(TEXT("The class is in the module"), CodeModel.Program().HasVersePath(ClassPath));
		const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath).Pin();
		TestTrue(TEXT("The module is the build's, with nothing left to write"), Module.IsValid() && !Module->IsDeclarationAdded() && !Module->IsModified());
	}

	// The files and the folder are the test's own: they go before the host file's own clean-up rebuilds the program.
	IFileManager::Get().Delete(*ClassFilePath, /*bRequireExists*/ false, /*bEvenReadOnly*/ true);
	IAssetRegistry::GetChecked().VerseDeleted(ClassFilePath);
	IFileManager::Get().Delete(*ModuleFilePath, /*bRequireExists*/ false, /*bEvenReadOnly*/ true);
	IAssetRegistry::GetChecked().VerseDeleted(ModuleFilePath);
	IFileManager::Get().DeleteDirectory(*ModuleFolder, /*bRequireExists*/ false, /*bTree*/ false);
	CodeModel.DiscardEdits();
	return true;
}

// -----------------------------------------------------------------------------------------------------
// An interface and a struct are placed as a class is: a file of their own name in their module's folder, at the package's
// root, in an inline module and in a module AddModule made.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassKindsPlacementTest, "System.VerseCodeModel.AddClass.KindsPlacement", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassKindsPlacementTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT(
		"add_place_existing<public> := class {}\n"
		"add_place_inline<public> := module:\n"
		"    add_place_inline_existing<public> := class {}\n");

	const FVerseCodeModelTestScope Scope(FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath AddedModulePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_place_new"));
	if (!TestTrue(TEXT("The module is added"), CodeModel.AddModule(AddedModulePath).IsValid()))
	{
		return false;
	}

	const FString RootFolder = FPaths::GetPath(CodeModel.Source().GetClassSourceFilePath(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_place_existing"))));

	struct FCase
	{
		const TCHAR* Name;
		EVerseCodeModelClassKind Kind;
		const TCHAR* RelativeFilePath;
	};
	const FCase Cases[] =
	{
		{ TEXT("add_place_struct"), EVerseCodeModelClassKind::Struct, TEXT("add_place_struct.verse") },
		{ TEXT("add_place_interface"), EVerseCodeModelClassKind::Interface, TEXT("add_place_interface.verse") },
		{ TEXT("add_place_inline/add_place_inline_struct"), EVerseCodeModelClassKind::Struct, TEXT("add_place_inline/add_place_inline_struct.verse") },
		{ TEXT("add_place_inline/add_place_inline_interface"), EVerseCodeModelClassKind::Interface, TEXT("add_place_inline/add_place_inline_interface.verse") },
		{ TEXT("add_place_new/add_place_new_struct"), EVerseCodeModelClassKind::Struct, TEXT("add_place_new/add_place_new_struct.verse") },
		{ TEXT("add_place_new/add_place_new_interface"), EVerseCodeModelClassKind::Interface, TEXT("add_place_new/add_place_new_interface.verse") },
	};

	TArray<UE::Core::FVersePath> AddedPaths;
	for (const FCase& Case : Cases)
	{
		const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(Case.Name);
		const TSharedPtr<FVerseCodeModelClass> Added = Case.Kind == EVerseCodeModelClassKind::Struct ? CodeModel.AddStruct(ClassPath).Pin() : CodeModel.AddInterface(ClassPath).Pin();
		if (!TestNotNull(*FString::Printf(TEXT("%s: added"), Case.Name), Added.Get()))
		{
			continue;
		}

		AddedPaths.Add(ClassPath);
		TestTrue(*FString::Printf(TEXT("%s: takes a field"), Case.Name), Added->AddField(TEXT("Size"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(2)).IsValid());

		const FString FilePath = CodeModel.Source().GetClassSourceFilePath(ClassPath);
		const FString ExpectedFilePath = FPaths::Combine(RootFolder, Case.RelativeFilePath);
		TestTrue(*FString::Printf(TEXT("%s: a file of its own name in its module's folder: '%s', expected '%s'"), Case.Name, *FilePath, *ExpectedFilePath), FPaths::IsSamePath(FilePath, ExpectedFilePath));

		FString Text;
		if (TestTrue(*FString::Printf(TEXT("%s: regenerated"), Case.Name), CodeModel.Source().RegenerateClassSourceText(ClassPath, Text)))
		{
			TestFalse(*FString::Printf(TEXT("%s: no module spelled around it: %s"), Case.Name, *Text), StripWhitespace(Text).Contains(TEXT(":=module")));
		}
	}

	if (!VerseCodeModelAddClassTestsPrivate::RecompileWithAdded(*this, Scope, FixtureText, { AddedModulePath }, AddedPaths))
	{
		return false;
	}

	for (const FCase& Case : Cases)
	{
		const TSharedPtr<FVerseCodeModelClass> Built = CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(Case.Name)).Pin();
		if (TestNotNull(*FString::Printf(TEXT("%s: built"), Case.Name), Built.Get()))
		{
			TestTrue(*FString::Printf(TEXT("%s: read back as what it was added as"), Case.Name), Built->GetClassKind() == Case.Kind);
			TestFalse(*FString::Printf(TEXT("%s: nothing left to write"), Case.Name), Built->IsModified());
		}
	}

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A module is added under a module that is itself added and not built, each in a file in its parent's folder, and a
// class under the last one: what the saves write builds as one chain. A step whose parent is missing is refused.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassIntoAddedModuleChainTest, "System.VerseCodeModel.AddClass.IntoAddedModuleChain", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassIntoAddedModuleChainTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT("add_chain_existing<public> := class {}\n");
	const FVerseCodeModelTestScope Scope(FixtureText);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OuterPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_chain_outer"));
	const UE::Core::FVersePath MiddlePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_chain_outer/add_chain_middle"));
	const UE::Core::FVersePath InnerPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_chain_outer/add_chain_middle/add_chain_inner"));
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_chain_outer/add_chain_middle/add_chain_inner/add_chain_thing"));

	TestFalse(TEXT("The last module is refused while the two above it are missing"), CodeModel.AddModule(InnerPath).IsValid());
	TestFalse(TEXT("The middle one is refused while its parent is missing"), CodeModel.AddModule(MiddlePath).IsValid());
	if (!TestTrue(TEXT("The outer module is added"), CodeModel.AddModule(OuterPath).IsValid())
		|| !TestTrue(TEXT("The middle one, under a module no build has seen"), CodeModel.AddModule(MiddlePath).IsValid())
		|| !TestTrue(TEXT("The inner one"), CodeModel.AddModule(InnerPath).IsValid())
		|| !TestTrue(TEXT("A class under the last"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return false;
	}

	const FString RootFolder = FPaths::GetPath(CodeModel.Source().GetClassSourceFilePath(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_chain_existing"))));

	struct FModuleCase
	{
		const UE::Core::FVersePath& Path;
		const TCHAR* RelativeFilePath;
		const TCHAR* Declaration;
	};
	const FModuleCase ModuleCases[] =
	{
		{ OuterPath, TEXT("add_chain_outer.verse"), TEXT("add_chain_outer<public>:=module") },
		{ MiddlePath, TEXT("add_chain_outer/add_chain_middle.verse"), TEXT("add_chain_middle<public>:=module") },
		{ InnerPath, TEXT("add_chain_outer/add_chain_middle/add_chain_inner.verse"), TEXT("add_chain_inner<public>:=module") },
	};
	for (const FModuleCase& ModuleCase : ModuleCases)
	{
		TMap<FString, FString> Texts;
		if (!TestTrue(*FString::Printf(TEXT("%s: regenerated"), ModuleCase.RelativeFilePath), CodeModel.Source().RegenerateModuleSourceTexts(ModuleCase.Path, Texts)))
		{
			continue;
		}

		const FString ExpectedFilePath = FPaths::Combine(RootFolder, ModuleCase.RelativeFilePath);
		FString Listing;
		const FString* OwnText = nullptr;
		for (const TPair<FString, FString>& Text : Texts)
		{
			Listing += FString::Printf(TEXT("\n# ---- %s ----\n%s"), *Text.Key, *Text.Value);
			if (FPaths::IsSamePath(Text.Key, ExpectedFilePath))
			{
				OwnText = &Text.Value;
			}
		}

		if (TestNotNull(*FString::Printf(TEXT("%s: the module's file is in its parent's folder; the save writes:%s"), ModuleCase.RelativeFilePath, *Listing), OwnText))
		{
			const FString Stripped = StripWhitespace(*OwnText);
			TestTrue(*FString::Printf(TEXT("%s: declares the module"), ModuleCase.RelativeFilePath), Stripped.Contains(ModuleCase.Declaration));
			TestEqual(*FString::Printf(TEXT("%s: and no other module, the folders standing for those above"), ModuleCase.RelativeFilePath), Stripped.Find(TEXT(":=module")), Stripped.Find(TEXT(":=module"), ESearchCase::CaseSensitive, ESearchDir::FromEnd));
		}
	}

	const FString ClassFilePath = CodeModel.Source().GetClassSourceFilePath(ClassPath);
	const FString ExpectedClassFilePath = FPaths::Combine(RootFolder, TEXT("add_chain_outer/add_chain_middle/add_chain_inner/add_chain_thing.verse"));
	TestTrue(*FString::Printf(TEXT("The class's file is in a folder per module: '%s', expected '%s'"), *ClassFilePath, *ExpectedClassFilePath), FPaths::IsSamePath(ClassFilePath, ExpectedClassFilePath));

	if (!VerseCodeModelAddClassTestsPrivate::RecompileWithAdded(*this, Scope, FixtureText, { OuterPath, MiddlePath, InnerPath }, { ClassPath }))
	{
		return false;
	}

	for (const FModuleCase& ModuleCase : ModuleCases)
	{
		const TSharedPtr<FVerseCodeModelVerseModule> Built = CodeModel.FindModule(ModuleCase.Path).Pin();
		if (TestNotNull(*FString::Printf(TEXT("%s: built"), ModuleCase.RelativeFilePath), Built.Get()))
		{
			TestFalse(*FString::Printf(TEXT("%s: no longer added, nothing left to write"), ModuleCase.RelativeFilePath), Built->IsDeclarationAdded() || Built->IsModified());
		}
	}

	TestTrue(TEXT("The class is built under the last module"), CodeModel.Program().HasVersePath(ClassPath));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A module's own members are written to module_name.verse in the module's folder, where a class or a module of that
// name would go: the name is refused to an added class, to a renamed one and to an added module.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassNamedAsModuleTest, "System.VerseCodeModel.AddClass.NamedAsModule", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassNamedAsModuleTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(
		"add_nam_tools<public> := module:\n"
		"    add_nam_existing<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OtherPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_nam_tools/add_nam_other"));
	const UE::Core::FVersePath AddedModulePath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_nam_new"));

	TestFalse(TEXT("A class named as its module is refused"), CodeModel.AddClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_nam_tools/add_nam_tools"))).IsValid());
	TestFalse(TEXT("Whatever the case of its letters"), CodeModel.AddStruct(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_nam_tools/Add_Nam_Tools"))).IsValid());

	if (!TestTrue(TEXT("A class of another name is added"), CodeModel.AddClass(OtherPath).IsValid())
		|| !TestTrue(TEXT("A module is added"), CodeModel.AddModule(AddedModulePath).IsValid()))
	{
		return false;
	}

	TestFalse(TEXT("It is not renamed to its module's name"), CodeModel.RenameClass(OtherPath, TEXT("add_nam_tools")).IsValid());
	TestTrue(TEXT("And is still at its path"), CodeModel.FindClass(OtherPath).IsValid());
	TestFalse(TEXT("A module named as its parent is refused"), CodeModel.AddModule(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_nam_new/add_nam_new"))).IsValid());
	TestFalse(TEXT("As is a class named as a module no build has seen"), CodeModel.AddClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_nam_new/add_nam_new"))).IsValid());
	TestTrue(TEXT("A module of another name is added under it"), CodeModel.AddModule(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_nam_new/add_nam_inner"))).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A save of a class, or of a module, writes the modules above it that no build has seen first: they are among what is
// saved with it, and each answers with the one file that declares it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassSavedWithAddedModulesTest, "System.VerseCodeModel.AddClass.SavedWithAddedModules", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassSavedWithAddedModulesTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT("add_sw_existing<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OuterPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_sw_outer"));
	const UE::Core::FVersePath InnerPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_sw_outer/add_sw_inner"));
	const UE::Core::FVersePath ClassPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_sw_outer/add_sw_inner/add_sw_thing"));
	if (!TestTrue(TEXT("The outer module is added"), CodeModel.AddModule(OuterPath).IsValid())
		|| !TestTrue(TEXT("The inner one"), CodeModel.AddModule(InnerPath).IsValid())
		|| !TestTrue(TEXT("A class under it"), CodeModel.AddClass(ClassPath).IsValid()))
	{
		return false;
	}

	TArray<UE::Core::FVersePath> SavedWithClass;
	CodeModel.Query().GatherSavedWith(ClassPath, SavedWithClass);
	TestTrue(TEXT("The class is saved with the module it is in"), SavedWithClass.Contains(InnerPath));
	TestTrue(TEXT("And with the module above that one"), SavedWithClass.Contains(OuterPath));

	TArray<UE::Core::FVersePath> SavedWithInner;
	CodeModel.Query().GatherSavedWith(InnerPath, SavedWithInner);
	TestTrue(TEXT("The inner module is saved with its parent"), SavedWithInner.Contains(OuterPath));

	TArray<UE::Core::FVersePath> SavedWithOuter;
	CodeModel.Query().GatherSavedWith(OuterPath, SavedWithOuter);
	TestFalse(TEXT("The outer one is not saved with what is under it"), SavedWithOuter.Contains(InnerPath) || SavedWithOuter.Contains(ClassPath));

	const FString RootFolder = FPaths::GetPath(CodeModel.Source().GetClassSourceFilePath(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("add_sw_existing"))));
	const FString InnerFilePath = CodeModel.Source().GetSourceFilePath(InnerPath);
	const FString ExpectedInnerFilePath = FPaths::Combine(RootFolder, TEXT("add_sw_outer/add_sw_inner.verse"));
	TestTrue(*FString::Printf(TEXT("A module no build has seen answers with the file that declares it: '%s', expected '%s'"), *InnerFilePath, *ExpectedInnerFilePath),
		FPaths::IsSamePath(InnerFilePath, ExpectedInnerFilePath));

	return true;
}

// -----------------------------------------------------------------------------------------------------
// The file of a class no build has seen follows its name. Once a save has written it, a rename would leave that file
// behind, still declaring the class, so the rename waits for a build; and a class is not renamed onto a file that
// exists. A module no build has seen, saved alone, writes the added module above it first.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAddClassSavedNotBuiltTest, "System.VerseCodeModel.AddClass.SavedNotBuilt", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAddClassSavedNotBuiltTest::RunTest(const FString& Parameters)
{
	using UE::VerseCodeModel::Tests::FVerseCodeModelEditorTestFile;

	const FVerseCodeModelEditorTestFile File(TEXT("vcm_snb_host"), TEXT("vcm_snb_host<public> := class {}\n"));
	if (!File.ReportCompiled(*this))
	{
		return false;
	}

	UVerseCodeModelSubsystem* Subsystem = UVerseCodeModelSubsystem::Get();
	if (!TestNotNull(TEXT("The editor has a code model"), Subsystem))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Subsystem->GetMutableCodeModel();
	const FString Folder = FPaths::GetPath(File.GetFilePath());
	const UE::Core::FVersePath SavedPath = MakeChildVersePath(File.GetModulePath(), TEXT("vcm_snb_saved"));
	const UE::Core::FVersePath UnsavedPath = MakeChildVersePath(File.GetModulePath(), TEXT("vcm_snb_unsaved"));
	const UE::Core::FVersePath OuterPath = MakeChildVersePath(File.GetModulePath(), TEXT("vcm_snb_outer"));
	const UE::Core::FVersePath InnerPath = MakeChildVersePath(OuterPath, TEXT("vcm_snb_inner"));
	const FString SavedFilePath = FPaths::Combine(Folder, TEXT("vcm_snb_saved.verse"));
	const FString RenamedFilePath = FPaths::Combine(Folder, TEXT("vcm_snb_renamed.verse"));
	const FString OuterFilePath = FPaths::Combine(Folder, TEXT("vcm_snb_outer.verse"));
	const FString OuterFolder = FPaths::Combine(Folder, TEXT("vcm_snb_outer"));
	const FString InnerFilePath = FPaths::Combine(OuterFolder, TEXT("vcm_snb_inner.verse"));

	if (TestTrue(TEXT("A class is added"), CodeModel.AddClass(SavedPath).IsValid())
		&& TestTrue(TEXT("And saved"), CodeModel.Save(SavedPath))
		&& TestTrue(TEXT("Which wrote its file"), FPaths::FileExists(SavedFilePath)))
	{
		TestFalse(TEXT("Saved and not built, it is not renamed"), CodeModel.RenameClass(SavedPath, TEXT("vcm_snb_renamed")).IsValid());
		TestTrue(TEXT("And is still at its path"), CodeModel.FindClass(SavedPath).IsValid());

		// Forgotten by the model, its file stays on disk: the name is taken for a rename as it is for an add.
		TestTrue(TEXT("The saved class is taken out of the model"), CodeModel.RemoveClass(SavedPath).bOk);
		if (TestTrue(TEXT("Another class is added"), CodeModel.AddClass(UnsavedPath).IsValid()))
		{
			TestFalse(TEXT("It is not renamed onto the file that exists"), CodeModel.RenameClass(UnsavedPath, TEXT("vcm_snb_saved")).IsValid());
			TestTrue(TEXT("It is renamed to a name no file has"), CodeModel.RenameClass(UnsavedPath, TEXT("vcm_snb_renamed")).IsValid());
		}
	}

	if (TestTrue(TEXT("A module is added"), CodeModel.AddModule(OuterPath).IsValid())
		&& TestTrue(TEXT("And one under it"), CodeModel.AddModule(InnerPath).IsValid())
		&& TestTrue(TEXT("The inner one saves, alone"), CodeModel.Save(InnerPath)))
	{
		TestTrue(TEXT("The save wrote the inner module's file"), FPaths::FileExists(InnerFilePath));
		TestTrue(TEXT("And the file of the module above it, which states its access"), FPaths::FileExists(OuterFilePath));
	}

	// The files and the folder are the test's own; no build has seen them.
	for (const FString& FilePath : { SavedFilePath, RenamedFilePath, InnerFilePath, OuterFilePath })
	{
		IFileManager::Get().Delete(*FilePath, /*bRequireExists*/ false, /*bEvenReadOnly*/ true);
	}
	IFileManager::Get().DeleteDirectory(*OuterFolder, /*bRequireExists*/ false, /*bTree*/ false);
	CodeModel.DiscardEdits();
	return true;
}

#endif // WITH_AUTOMATION_TESTS
