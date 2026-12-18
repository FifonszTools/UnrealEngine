// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelProgram.h"
#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "HAL/FileManager.h"
#include "ISolarisEditorModule.h"
#include "ISolarisModule.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelEditorTestFile.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTestScope.h"

namespace VerseCodeModelModuleLifecycleTestsPrivate
{
using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/** Files of a test's compile that hold nothing it reads, standing for those a save of something new writes on its own. */
const TCHAR* const FirstPlaceholderText = TEXT("mml_first_placeholder<public> := class {}\n");
const TCHAR* const SecondPlaceholderText = TEXT("mml_second_placeholder<public> := class {}\n");

/** The one text the module's save writes; empty, with a failure, when there is not exactly one. */
FString RegenerateOnlyFile(FAutomationTestBase& Test, const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ModulePath)
{
	TMap<FString, FString> Texts;
	if (!Test.TestTrue(TEXT("The module's file regenerates"), CodeModel.Source().RegenerateModuleSourceTexts(ModulePath, Texts))
		|| !Test.TestEqual(TEXT("One file"), Texts.Num(), 1))
	{
		return FString();
	}

	return Texts.CreateConstIterator().Value();
}
}

// -----------------------------------------------------------------------------------------------------
// AddModule, then AddClass into the new module and members onto it, before any build; what a save writes compiles,
// and the build reads the module back into the same node.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleAddTest, "System.VerseCodeModel.ModuleLifecycle.Add", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleAddTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelModuleLifecycleTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FString MainText = TEXT(R"(
mml_parent<public> := module:
    mml_keep<public>:int = 1
    mml_holder<public> := class {}
)");
	const FTestScope Scope(MainText, { FirstPlaceholderText, SecondPlaceholderText });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ParentPath = FTestScope::MakeTestVersePath(TEXT("mml_parent"));
	const UE::Core::FVersePath NewPath = FTestScope::MakeTestVersePath(TEXT("mml_parent/mml_new"));
	const UE::Core::FVersePath ThingPath = FTestScope::MakeTestVersePath(TEXT("mml_parent/mml_new/mml_thing"));

	// The checks.
	TestTrue(TEXT("A new name in a module is allowed"), CodeModel.CanAddModule(NewPath).bOk);
	TestFalse(TEXT("A path already declared is not"), CodeModel.CanAddModule(FTestScope::MakeTestVersePath(TEXT("mml_parent/mml_holder"))).bOk);
	TestFalse(TEXT("Nor one under a class"), CodeModel.CanAddModule(FTestScope::MakeTestVersePath(TEXT("mml_parent/mml_holder/mml_inside"))).bOk);
	TestFalse(TEXT("Nor one under nothing"), CodeModel.CanAddModule(FTestScope::MakeTestVersePath(TEXT("mml_nowhere/mml_inside"))).bOk);

	const TSharedPtr<FVerseCodeModelVerseModule> Added = CodeModel.AddModule(NewPath).Node.Pin();
	if (!TestNotNull(TEXT("The module is added"), Added.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Added, not built"), Added->IsDeclarationAdded() && Added->IsModified());
	TestTrue(TEXT("Found by path"), CodeModel.FindModule(NewPath).Pin() == Added);
	TestEqual(TEXT("A module, as the model has it"), CodeModel.Query().GetVersePathKind(NewPath), EVersePathKind::Module);
	TestTrue(TEXT("A submodule of its parent"), CodeModel.FindModule(ParentPath).Pin()->GetSubmoduleVersePaths().Contains(NewPath));
	TestFalse(TEXT("A second one there is refused"), CodeModel.AddModule(NewPath).IsValid());

	// Members and a class, before any build.
	TestTrue(TEXT("It takes a constant"), Added->AddField(TEXT("mml_count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).IsValid());
	TestTrue(TEXT("And a function"), Added->ImportFunctionVerseText(TEXT("mml_twice<public>(X:int):int = X + X")).IsValid());
	const TSharedPtr<FVerseCodeModelClass> Thing = CodeModel.AddClass(ThingPath).Node.Pin();
	if (!TestNotNull(TEXT("A class is added into it"), Thing.Get()))
	{
		return false;
	}
	TestTrue(TEXT("Listed as the module's"), Added->GetClassVersePaths().Contains(ThingPath));
	TestTrue(TEXT("And found through it"), Added->GetClass(ThingPath).Pin() == Thing);
	TestTrue(TEXT("Its parent node is the new module"), Thing->GetParentNode() == Added.Get());

	TMap<FString, FString> FileTexts;
	if (!TestTrue(TEXT("The module's file regenerates"), CodeModel.Source().RegenerateModuleSourceTexts(NewPath, FileTexts)) || !TestEqual(TEXT("One file"), FileTexts.Num(), 1))
	{
		return false;
	}
	const FString ModuleFilePath = FileTexts.CreateConstIterator().Key();
	const FString ModuleText = FileTexts.CreateConstIterator().Value();
	const FString ClassFilePath = CodeModel.Source().GetClassSourceFilePath(ThingPath);
	FString ClassText;
	TestTrue(TEXT("The class's file regenerates"), CodeModel.Source().RegenerateClassSourceText(ThingPath, ClassText));
	AddInfo(FString::Printf(TEXT("The module's file, %s:\n%s\nThe class's file, %s:\n%s"), *ModuleFilePath, *ModuleText, *ClassFilePath, *ClassText));

	const FString StrippedModule = StripWhitespace(ModuleText);
	TestTrue(TEXT("The module's file is in a folder named after its parent, which is declared inline"), ModuleFilePath.EndsWith(TEXT("/mml_parent/mml_new.verse")));
	TestTrue(TEXT("The file declares the module, and not its parent, which the folder stands for"), StrippedModule.Contains(TEXT("mml_new<public>:=module")) && !StrippedModule.Contains(TEXT("mml_parent")));
	TestTrue(TEXT("With its constant"), StrippedModule.Contains(TEXT("mml_count<public>:int=3")));
	TestTrue(TEXT("And its function"), StrippedModule.Contains(TEXT("mml_twice<public>(X:int):int=X+X")));
	TestTrue(TEXT("The class's file is in a folder named after the new module"), ClassFilePath.EndsWith(TEXT("/mml_parent/mml_new/mml_thing.verse")));
	TestTrue(TEXT("And declares the class alone, the folder standing for the module"), !StripWhitespace(ClassText).Contains(TEXT("mml_new")) && StripWhitespace(ClassText).Contains(TEXT("mml_thing<public>:=class")));

	FileTexts.Add(ClassFilePath, ClassText);
	if (!TestTrue(TEXT("What the saves write compiles"), Scope.RecompileWithFiles(MainText, FileTexts)))
	{
		return false;
	}

	TestTrue(TEXT("The built module is the node added"), CodeModel.FindModule(NewPath).Pin() == Added);
	TestFalse(TEXT("No longer added"), Added->IsDeclarationAdded());
	TestFalse(TEXT("Nothing left to write"), Added->IsModified());
	TestTrue(TEXT("Its members are read from the build"), Added->GetField(TEXT("mml_count")).IsValid() && Added->GetFunction(TEXT("mml_twice")).IsValid());
	TestTrue(TEXT("And its class"), Added->GetClassVersePaths().Contains(ThingPath));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// RemoveModule refuses a module that declares anything and takes out an empty one; RemoveModuleCascading takes one out
// with what it declares. A save leaves them out of their file, which compiles without them.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleRemoveTest, "System.VerseCodeModel.ModuleLifecycle.Remove", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleRemoveTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelModuleLifecycleTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FTestScope Scope(TEXT(R"(
mmrm_outer<public> := module:
    mmrm_kept<public>:int = 1
    mmrm_empty<public> := module {}
    mmrm_full<public> := module:
        mmrm_value<public>:int = 2
        mmrm_thing<public> := class {}
)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath OuterPath = FTestScope::MakeTestVersePath(TEXT("mmrm_outer"));
	const UE::Core::FVersePath EmptyPath = FTestScope::MakeTestVersePath(TEXT("mmrm_outer/mmrm_empty"));
	const UE::Core::FVersePath FullPath = FTestScope::MakeTestVersePath(TEXT("mmrm_outer/mmrm_full"));

	const FVerseCodeModelResult NotEmpty = CodeModel.CanRemoveModule(FullPath);
	TestFalse(TEXT("A module that declares something is refused"), NotEmpty.bOk);
	TestTrue(*FString::Printf(TEXT("Naming what it declares: %s"), *NotEmpty.Reason.ToString()), NotEmpty.Reason.ToString().Contains(TEXT("mmrm_value")) && NotEmpty.Reason.ToString().Contains(TEXT("mmrm_thing")));
	TestFalse(TEXT("RemoveModule refuses it too"), CodeModel.RemoveModule(FullPath).bOk);
	TestFalse(TEXT("A package's root is not removed"), CodeModel.CanRemoveModule(GetVersePathParent(OuterPath)).bOk);

	TestTrue(TEXT("An empty module is removed"), CodeModel.RemoveModule(EmptyPath).bOk);
	TestFalse(TEXT("And gone to FindModule"), CodeModel.FindModule(EmptyPath).IsValid());
	TestEqual(TEXT("And to the queries"), CodeModel.Query().GetVersePathKind(EmptyPath), EVersePathKind::Unknown);
	TestFalse(TEXT("And to its parent"), CodeModel.FindModule(OuterPath).Pin()->GetSubmoduleVersePaths().Contains(EmptyPath));
	TestTrue(TEXT("It is restored"), CodeModel.RestoreRemovedModule(EmptyPath).IsValid() && CodeModel.FindModule(EmptyPath).IsValid());
	TestTrue(TEXT("And removed again"), CodeModel.RemoveModule(EmptyPath).bOk);

	TestTrue(TEXT("A module is removed with what it declares"), CodeModel.RemoveModuleCascading(FullPath).bOk);
	TestFalse(TEXT("Its class is gone"), CodeModel.FindClass(FTestScope::MakeTestVersePath(TEXT("mmrm_outer/mmrm_full/mmrm_thing"))).IsValid());
	TestEqual(TEXT("Its member too"), CodeModel.Query().GetVersePathKind(FTestScope::MakeTestVersePath(TEXT("mmrm_outer/mmrm_full/mmrm_value"))), EVersePathKind::Unknown);

	TArray<UE::Core::FVersePath> Saved;
	CodeModel.Query().GatherSavedWith(FullPath, Saved);
	TestTrue(TEXT("A save of it writes the other removed module of its file"), Saved.Contains(EmptyPath));

	const FString Text = RegenerateOnlyFile(*this, CodeModel, FullPath);
	AddInfo(FString::Printf(TEXT("The file as a save writes it:\n%s"), *Text));
	const FString Stripped = StripWhitespace(Text);
	TestFalse(TEXT("The empty module is left out"), Stripped.Contains(TEXT("mmrm_empty")));
	TestFalse(TEXT("So is the full one, with what it declared"), Stripped.Contains(TEXT("mmrm_full")) || Stripped.Contains(TEXT("mmrm_thing")));
	TestTrue(TEXT("The rest of the file is kept"), Stripped.Contains(TEXT("mmrm_outer<public>:=module:mmrm_kept<public>:int=1")));

	if (TestTrue(TEXT("The file compiles without them"), Scope.RecompileWithTexts(Text)))
	{
		TestFalse(TEXT("The build has no such module"), CodeModel.FindModule(EmptyPath).IsValid() || CodeModel.FindModule(FullPath).IsValid());
		TestFalse(TEXT("And the restore has nothing to bring back"), CodeModel.RestoreRemovedModule(EmptyPath).IsValid());
	}
	return true;
}

// -----------------------------------------------------------------------------------------------------
// Save of a module AddModule made, on the editor's program: its file of its own is written to disk.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleSaveAddedTest, "System.VerseCodeModel.ModuleLifecycle.SaveAdded", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleSaveAddedTest::RunTest(const FString& Parameters)
{
	using UE::VerseCodeModel::Tests::FVerseCodeModelEditorTestFile;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FVerseCodeModelEditorTestFile File(TEXT("vcm_mml_host"), TEXT("vcm_mml_host<public> := class {}\n"));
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
	const UE::Core::FVersePath ModulePath = MakeChildVersePath(File.GetModulePath(), TEXT("vcm_mml_added"));
	const TSharedPtr<FVerseCodeModelVerseModule> Added = CodeModel.AddModule(ModulePath).Node.Pin();
	if (!TestNotNull(TEXT("The module is added"), Added.Get()))
	{
		return false;
	}

	const FString ExpectedFilePath = FPaths::Combine(FPaths::GetPath(File.GetFilePath()), TEXT("vcm_mml_added.verse"));
	TestTrue(*FString::Printf(TEXT("In a file of its own beside the module's others: %s"), *UE::VerseCodeModel::FModelBuilder::GetModuleNewMemberFilePath(*Added)), FPaths::IsSamePath(UE::VerseCodeModel::FModelBuilder::GetModuleNewMemberFilePath(*Added), ExpectedFilePath));
	TestTrue(TEXT("It takes a constant"), Added->AddField(TEXT("vcm_mml_count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid());

	const bool bSaved = CodeModel.Save(ModulePath);
	TestTrue(TEXT("The module saves"), bSaved);

	FString Written;
	if (TestTrue(TEXT("Its file is on disk"), FFileHelper::LoadFileToString(Written, *ExpectedFilePath)))
	{
		AddInfo(FString::Printf(TEXT("The new file holds:\n%s"), *Written));
		TestTrue(TEXT("Declaring the module"), StripWhitespace(Written).Contains(TEXT("vcm_mml_added<public>:=module")));
		TestTrue(TEXT("With its constant"), StripWhitespace(Written).Contains(TEXT("vcm_mml_count<public>:int=5")));
	}

	// The file is the test's own: it goes before the host file's own clean-up rebuilds the program.
	IFileManager::Get().Delete(*ExpectedFilePath, /*bRequireExists*/ false, /*bEvenReadOnly*/ true);
	CodeModel.DiscardEdits();
	return true;
}

// -----------------------------------------------------------------------------------------------------
// Save of a module RemoveModuleCascading took out, on the editor's program: its part leaves the file on disk.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleSaveRemovedTest, "System.VerseCodeModel.ModuleLifecycle.SaveRemoved", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleSaveRemovedTest::RunTest(const FString& Parameters)
{
	using UE::VerseCodeModel::Tests::FVerseCodeModelEditorTestFile;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FVerseCodeModelEditorTestFile File(TEXT("vcm_mmr_host"), TEXT(R"(vcm_mmr_host<public> := class {}

vcm_mmr_gone<public> := module:
    vcm_mmr_limit<public>:int = 2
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
	const UE::Core::FVersePath ModulePath = MakeChildVersePath(File.GetModulePath(), TEXT("vcm_mmr_gone"));
	TestFalse(TEXT("A module with a member is not removed alone"), CodeModel.CanRemoveModule(ModulePath).bOk);
	if (!TestTrue(TEXT("It is removed with its member"), CodeModel.RemoveModuleCascading(ModulePath).bOk))
	{
		CodeModel.DiscardEdits();
		return false;
	}

	TestTrue(TEXT("The removal saves"), CodeModel.Save(ModulePath));

	FString Written;
	if (TestTrue(TEXT("The file reads"), FFileHelper::LoadFileToString(Written, *File.GetFilePath())))
	{
		AddInfo(FString::Printf(TEXT("After the save the file holds:\n%s"), *Written));
		TestFalse(TEXT("The module's part is gone from it"), Written.Contains(TEXT("vcm_mmr_gone")) || Written.Contains(TEXT("vcm_mmr_limit")));
		TestTrue(TEXT("The file's class is kept"), StripWhitespace(Written).Contains(TEXT("vcm_mmr_host<public>:=class")));
	}

	CodeModel.DiscardEdits();
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A member added to a module declared inline goes to module_name.verse in a folder of the module's name, beside the
// file that declares it, which is left as it was.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleInlineMemberFolderTest, "System.VerseCodeModel.ModuleLifecycle.InlineMemberFolder", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleInlineMemberFolderTest::RunTest(const FString& Parameters)
{
	using UE::VerseCodeModel::Tests::FVerseCodeModelEditorTestFile;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FString HostText = TEXT(R"(vcm_imf_host<public> := class {}

vcm_imf_outer<public> := module:
    vcm_imf_limit<public>:int = 2
)");
	const FVerseCodeModelEditorTestFile File(TEXT("vcm_imf_host"), *HostText);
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
	const UE::Core::FVersePath ModulePath = MakeChildVersePath(File.GetModulePath(), TEXT("vcm_imf_outer"));
	const FString ModuleFolder = FPaths::Combine(FPaths::GetPath(File.GetFilePath()), TEXT("vcm_imf_outer"));
	const FString ExpectedFilePath = FPaths::Combine(ModuleFolder, TEXT("vcm_imf_outer.verse"));

	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath).Pin();
	if (!TestNotNull(TEXT("The inline module is read"), Module.Get())
		|| !TestTrue(TEXT("It takes a constant"), Module->AddField(TEXT("vcm_imf_added"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(5)).IsValid()))
	{
		CodeModel.DiscardEdits();
		return false;
	}

	const FString DerivedFilePath = UE::VerseCodeModel::FModelBuilder::GetModuleNewMemberFilePath(*Module);
	TestTrue(*FString::Printf(TEXT("The new member's file is module_name.verse in a folder named after the module: %s"), *DerivedFilePath), FPaths::IsSamePath(DerivedFilePath, ExpectedFilePath));

	TestTrue(TEXT("The module saves"), CodeModel.Save(ModulePath));

	FString Written;
	bool bBuilt = false;
	if (TestTrue(TEXT("The save made the folder and the file"), FFileHelper::LoadFileToString(Written, *ExpectedFilePath)))
	{
		AddInfo(FString::Printf(TEXT("The new file holds:\n%s"), *Written));
		TestTrue(TEXT("Declaring the constant"), StripWhitespace(Written).Contains(TEXT("vcm_imf_added<public>:int=5")));
		TestFalse(TEXT("With no module spelled around it"), StripWhitespace(Written).Contains(TEXT(":=module")));

		FString HostNow;
		TestTrue(TEXT("The file that declares the module is left as it was"), FFileHelper::LoadFileToString(HostNow, *File.GetFilePath()) && StripWhitespace(HostNow) == StripWhitespace(HostText));

		IAssetRegistry::GetChecked().VerseCreated(ExpectedFilePath);
		ISolarisModule::Get().InvalidateCachedAllVersePackages();
		bBuilt = ISolarisEditorModule::Get().BuildScripts(ISolarisEditorModule::EBuildScriptsInstigator::Unattended);
	}

	if (TestTrue(TEXT("The program builds with the folder beside the declaration"), bBuilt))
	{
		TestTrue(TEXT("The constant is in the inline module"), CodeModel.Program().HasVersePath(MakeChildVersePath(ModulePath, TEXT("vcm_imf_added"))));
		TestTrue(TEXT("Which still has what the file declares in it"), CodeModel.Program().HasVersePath(MakeChildVersePath(ModulePath, TEXT("vcm_imf_limit"))));
		TestFalse(TEXT("And nothing left to write"), Module->IsModified());
	}

	// The file and its folder are the test's own: they go before the host file's own clean-up rebuilds the program.
	IFileManager::Get().Delete(*ExpectedFilePath, /*bRequireExists*/ false, /*bEvenReadOnly*/ true);
	IAssetRegistry::GetChecked().VerseDeleted(ExpectedFilePath);
	IFileManager::Get().DeleteDirectory(*ModuleFolder, /*bRequireExists*/ false, /*bTree*/ false);
	CodeModel.DiscardEdits();
	return true;
}

#endif // WITH_AUTOMATION_TESTS
