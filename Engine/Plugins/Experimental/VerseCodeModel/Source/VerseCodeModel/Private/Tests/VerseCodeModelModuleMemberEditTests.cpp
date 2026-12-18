// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelEvent.h"
#include "Api/VerseCodeModelHeld.h"
#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelAccess.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelEditorTestFile.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTestScope.h"

namespace VerseCodeModelModuleMemberEditTestsPrivate
{
using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/** The text a save of the module writes for its one file; empty, with a failure, when there is not exactly one. */
FString RegenerateOnlyFile(FAutomationTestBase& Test, const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ModulePath)
{
	TMap<FString, FString> Texts;
	if (!Test.TestTrue(TEXT("The module's files regenerate"), CodeModel.Source().RegenerateModuleSourceTexts(ModulePath, Texts))
		|| !Test.TestEqual(TEXT("One file holds the edits"), Texts.Num(), 1))
	{
		return FString();
	}

	return Texts.CreateConstIterator().Value();
}
}

// -----------------------------------------------------------------------------------------------------
// An existing module member is edited as a class member is, and the edit is written to its file: a constant's value,
// its type, a member's access level and name, a function's body. The file compiles and the same nodes read it back.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleMemberEditTest, "System.VerseCodeModel.ModuleMember.Edit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleMemberEditTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelModuleMemberEditTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FTestScope Scope(TEXT(R"(
		mme_module<public> := module:
		    mme_limit<public>:int = 5
		    mme_label<public>:string = "a"
		    mme_count<public>:int = 1
		    mme_twice<public>(X:int):int = X + X
		    mme_holder<public> := class:
		        Count<public>:int = 1
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ModulePath = FTestScope::MakeTestVersePath(TEXT("mme_module"));
	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath).Pin();
	if (!TestNotNull(TEXT("The module"), Module.Get()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelField> Limit = Module->GetMutableField(TEXT("mme_limit")).Pin();
	const TSharedPtr<FVerseCodeModelField> Label = Module->GetMutableField(TEXT("mme_label")).Pin();
	const TSharedPtr<FVerseCodeModelField> Count = Module->GetMutableField(TEXT("mme_count")).Pin();
	const TSharedPtr<FVerseCodeModelFunction> Twice = Module->GetMutableFunction(TEXT("mme_twice")).Pin();
	const TSharedPtr<FVerseCodeModelIntValue> LimitValue = Limit.IsValid() ? CastNode<FVerseCodeModelIntValue>(Limit->GetMutableValue().Pin()) : nullptr;
	if (!TestNotNull(TEXT("mme_limit"), LimitValue.Get()) || !TestNotNull(TEXT("mme_label"), Label.Get())
		|| !TestNotNull(TEXT("mme_count"), Count.Get()) || !TestNotNull(TEXT("mme_twice"), Twice.Get()))
	{
		return false;
	}

	// The checks, as the compiler has them for a definition of a module.
	TestTrue(TEXT("internal is allowed"), Label->CanSetAccess(FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Internal)).bOk);
	const FVerseCodeModelResult Private = Label->CanSetAccess(FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Private));
	TestFalse(TEXT("private is not: only inside classes and interfaces"), Private.bOk);
	TestTrue(TEXT("And says why"), Private.Reason.ToString().Contains(TEXT("module")));
	TestFalse(TEXT("Nor is protected"), Label->CanSetAccess(FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Protected)).bOk);
	TestTrue(TEXT("A constant stays a constant"), Limit->CanSetStorage(EVerseCodeModelFieldStorage::Value).bOk);
	const FVerseCodeModelResult Var = Limit->CanSetStorage(EVerseCodeModelFieldStorage::Var);
	TestFalse(TEXT("A constant of a module is not made a var: a module var takes a weak_map type"), Var.bOk);
	TestTrue(TEXT("And says why"), Var.Reason.ToString().Contains(TEXT("weak_map")));
	TestFalse(TEXT("SetStorage refuses it too"), Limit->SetStorage(EVerseCodeModelFieldStorage::Var));

	// The edits.
	TestTrue(TEXT("The value"), LimitValue->SetValue(7).bOk);
	TestTrue(TEXT("The access level"), Label->SetAccess(FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Internal)));
	TestTrue(TEXT("The type, with its value"), Count->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelStringValue>(TEXT("one"))));
	TestTrue(TEXT("The name"), Module->RenameField(TEXT("mme_label"), TEXT("mme_title")).bOk);
	TestTrue(TEXT("The body"), Twice->SetBodyText(TEXT("X * 2")));
	TestTrue(TEXT("The module is modified"), Module->IsModified());
	TestEqual(TEXT("The renamed member answers at its new path"), CodeModel.Query().GetVersePathKind(FTestScope::MakeTestVersePath(TEXT("mme_module/mme_title"))), EVersePathKind::Data);
	TestEqual(TEXT("And no longer at its old one"), CodeModel.Query().GetVersePathKind(FTestScope::MakeTestVersePath(TEXT("mme_module/mme_label"))), EVersePathKind::Unknown);

	TArray<UE::Core::FVersePath> Saved;
	CodeModel.Query().GatherSavedWith(ModulePath, Saved);
	TestTrue(TEXT("A save of the module writes the module"), Saved.Num() == 1 && Saved[0] == ModulePath);

	const FString Text = RegenerateOnlyFile(*this, CodeModel, ModulePath);
	const FString Stripped = StripWhitespace(Text);
	AddInfo(FString::Printf(TEXT("The module's file as a save writes it:\n%s"), *Text));
	TestTrue(TEXT("The new value is written"), Stripped.Contains(TEXT("mme_limit<public>:int=7")));
	TestTrue(TEXT("The new name and level"), Stripped.Contains(TEXT("mme_title<internal>:string=\"a\"")));
	TestTrue(TEXT("The new type and value"), Stripped.Contains(TEXT("mme_count<public>:string=\"one\"")));
	TestTrue(TEXT("The new body"), Stripped.Contains(TEXT("X*2")));
	TestTrue(TEXT("The class beside them is kept"), Stripped.Contains(TEXT("mme_holder<public>:=class:Count<public>:int=1")));

	if (!TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Text)))
	{
		return false;
	}

	TestTrue(TEXT("The same module node"), CodeModel.FindModule(ModulePath).Pin() == Module);
	TestFalse(TEXT("Nothing is left to write"), Module->IsModified());
	TestTrue(TEXT("The same value node holds the new value"), Limit == Module->GetMutableField(TEXT("mme_limit")).Pin() && CastNode<FVerseCodeModelIntValue>(Limit->GetValue().Pin()).IsValid()
		&& CastNode<FVerseCodeModelIntValue>(Limit->GetValue().Pin())->GetValue() == 7);
	const TSharedPtr<const FVerseCodeModelField> Title = Module->GetField(TEXT("mme_title")).Pin();
	TestTrue(TEXT("The renamed node is read under its new name, internal"), Title == Label && Title->GetAccess().GetLevel() == EVerseCodeModelAccess::Internal);
	TestTrue(TEXT("The retyped one reads a string"), Count->GetType() == FVerseCodeModelType::String());
	TestTrue(TEXT("The function reads its new body"), Twice->GetBodyText().Contains(TEXT("X * 2")) && Twice->GetOwningScope() == Module.Get());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// A var of a module is read, renamed and removed only: its weak_map type is no declared type the model writes.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleMemberVarEditTest, "System.VerseCodeModel.ModuleMember.VarEdit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleMemberVarEditTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelModuleMemberEditTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FTestScope Scope = FTestScope::MakeWithNativePaths(TEXT(R"(
		using { /Verse.org/Simulation }
		mmve_module<public> := module:
		    var mmve_scores<public>:weak_map(session, int) = map{}
	)"), { TEXT("/Verse.org/Simulation") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ModulePath = FTestScope::MakeTestVersePath(TEXT("mmve_module"));
	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath).Pin();
	const TSharedPtr<FVerseCodeModelField> Scores = Module.IsValid() ? Module->GetMutableField(TEXT("mmve_scores")).Pin() : nullptr;
	if (!TestNotNull(TEXT("The module var"), Scores.Get()))
	{
		return false;
	}

	TestFalse(TEXT("It is not made a constant"), Scores->CanSetStorage(EVerseCodeModelFieldStorage::Value).bOk);
	TestFalse(TEXT("Its type is not changed"), Scores->SetType(FVerseCodeModelType::Int()));
	TestFalse(TEXT("Nor through a value"), Scores->ChangeType(FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(1)));
	TestFalse(TEXT("Nor the level its var is set at"), Scores->SetVarAccess(FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess::Internal)));

	TestTrue(TEXT("It is renamed"), Module->RenameField(TEXT("mmve_scores"), TEXT("mmve_points")).bOk);
	const FString Text = RegenerateOnlyFile(*this, CodeModel, ModulePath);
	TestTrue(TEXT("Under its new name, as a var of its type"), StripWhitespace(Text).Contains(TEXT("varmmve_points<public>:weak_map(session,int)")));
	TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Text));
	return true;
}

// -----------------------------------------------------------------------------------------------------
// The attributes a module's data member may carry are the compiler's for data: one scoped to data members goes on, one
// scoped to classes alone does not. An added one is written and read back.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleMemberAttributeTest, "System.VerseCodeModel.ModuleMember.Attribute", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleMemberAttributeTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelModuleMemberEditTestsPrivate;
	using UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FTestScope Scope(TEXT(R"(
		@attribscope_data
		mma_data_tag<public> := class<computes>(attribute) {}

		@attribscope_class
		mma_class_tag<public> := class<computes>(attribute) {}

		mma_module<public> := module:
		    mma_limit<public>:int = 5
	)"), EVerseCodeModelTestRoot::Epic);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ModulePath = FTestScope::MakeTestVersePath(TEXT("mma_module"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath DataTagPath = FTestScope::MakeTestVersePath(TEXT("mma_data_tag"), EVerseCodeModelTestRoot::Epic);
	const UE::Core::FVersePath ClassTagPath = FTestScope::MakeTestVersePath(TEXT("mma_class_tag"), EVerseCodeModelTestRoot::Epic);
	const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModulePath).Pin();
	const TSharedPtr<FVerseCodeModelField> Limit = Module.IsValid() ? Module->GetMutableField(TEXT("mma_limit")).Pin() : nullptr;
	if (!TestNotNull(TEXT("mma_limit"), Limit.Get()))
	{
		return false;
	}

	const FVerseCodeModelResult DataTag = Limit->CanAddAttribute(DataTagPath);
	TestTrue(*FString::Printf(TEXT("An attribute scoped to data members goes on a module's data: %s"), *DataTag.Reason.ToString()), DataTag.bOk);
	TestFalse(TEXT("One scoped to classes alone does not"), Limit->CanAddAttribute(ClassTagPath).bOk);

	TestTrue(TEXT("It is added"), Limit->AddAttribute(DataTagPath).bOk);
	const FString Text = RegenerateOnlyFile(*this, CodeModel, ModulePath);
	TestTrue(TEXT("And written before the declaration"), StripWhitespace(Text).Contains(TEXT("@mma_data_tagmma_limit<public>:int=5")));
	if (TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(Text)))
	{
		TestTrue(TEXT("And reads back with the attribute"), Limit->GetAttributes().ContainsByPredicate([&DataTagPath](const FVerseCodeModelAttribute& Attribute) { return Attribute.ClassVersePath == DataTagPath; }));
	}
	return true;
}

// -----------------------------------------------------------------------------------------------------
// A class and a module member in one file: a save of either writes both, the file being regenerated as one text.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleMemberSharedFileTest, "System.VerseCodeModel.ModuleMember.SharedFile", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleMemberSharedFileTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelModuleMemberEditTestsPrivate;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FTestScope Scope(TEXT(R"(
		mms_module<public> := module:
		    mms_limit<public>:int = 5
		    mms_holder<public> := class:
		        Count<public>:int = 1
	)"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ModulePath = FTestScope::MakeTestVersePath(TEXT("mms_module"));
	const UE::Core::FVersePath HolderPath = FTestScope::MakeTestVersePath(TEXT("mms_module/mms_holder"));
	const TSharedPtr<FVerseCodeModelField> Limit = CodeModel.FindField(FTestScope::MakeTestVersePath(TEXT("mms_module/mms_limit"))).Pin();
	const TSharedPtr<FVerseCodeModelClass> Holder = CodeModel.FindClass(HolderPath).Pin();
	const TSharedPtr<FVerseCodeModelField> HolderCount = Holder.IsValid() ? Holder->GetMutableField(TEXT("Count")).Pin() : nullptr;
	if (!TestNotNull(TEXT("mms_limit"), Limit.Get()) || !TestNotNull(TEXT("The class's Count"), HolderCount.Get()))
	{
		return false;
	}

	TArray<UE::Core::FVersePath> SavedWithUntouchedClass;
	CodeModel.Query().GatherSavedWith(HolderPath, SavedWithUntouchedClass);
	TestTrue(TEXT("With nothing edited, a save of the class writes the class alone"), SavedWithUntouchedClass.Num() == 1 && SavedWithUntouchedClass[0] == HolderPath);

	TArray<UE::Core::FVersePath> Modified;
	CodeModel.Held().GatherModifiedVersePaths(Modified);
	TestTrue(TEXT("And the model holds nothing modified"), Modified.IsEmpty());
	TestEqual(TEXT("The model holds the module"), CodeModel.Held().GetVersePathKind(ModulePath), EVersePathKind::Module);
	TestEqual(TEXT("And the class"), CodeModel.Held().GetVersePathKind(HolderPath), EVersePathKind::Class);
	TestEqual(TEXT("A member is not something it holds by itself"), CodeModel.Held().GetVersePathKind(FTestScope::MakeTestVersePath(TEXT("mms_module/mms_limit"))), EVersePathKind::Unknown);

	TestTrue(TEXT("The module member is edited"), CastNode<FVerseCodeModelIntValue>(Limit->GetMutableValue().Pin())->SetValue(6).bOk);

	CodeModel.Held().GatherModifiedVersePaths(Modified);
	TestTrue(TEXT("The module is then the one thing the model holds modified"), Modified.Num() == 1 && Modified[0] == ModulePath);

	TArray<UE::Core::FVersePath> SavedWithClass;
	CodeModel.Query().GatherSavedWith(HolderPath, SavedWithClass);
	TestFalse(TEXT("The class itself has no edit"), Holder->IsModified());
	TestTrue(TEXT("A save of the class writes the module whose modified member its file declares"), SavedWithClass.Num() == 2 && SavedWithClass[0] == HolderPath && SavedWithClass[1] == ModulePath);

	TestTrue(TEXT("The class too"), CastNode<FVerseCodeModelIntValue>(HolderCount->GetMutableValue().Pin())->SetValue(2).bOk);

	Modified.Reset();
	CodeModel.Held().GatherModifiedVersePaths(Modified);
	TestTrue(TEXT("The class is then held modified, listed before the module"), Modified.Num() == 2 && Modified[0] == HolderPath && Modified[1] == ModulePath);

	TArray<UE::Core::FVersePath> Saved;
	CodeModel.Query().GatherSavedWith(ModulePath, Saved);
	TestTrue(TEXT("A save of the module writes the class of its file"), Saved.Num() == 2 && Saved[0] == ModulePath && Saved.Contains(HolderPath));

	FString ClassText;
	if (TestTrue(TEXT("The class's file regenerates"), CodeModel.Source().RegenerateClassSourceText(HolderPath, ClassText)))
	{
		const FString Stripped = StripWhitespace(ClassText);
		TestTrue(TEXT("With the class's edit"), Stripped.Contains(TEXT("Count<public>:int=2")));
		TestTrue(TEXT("And the module member's, which shares the file"), Stripped.Contains(TEXT("mms_limit<public>:int=6")));
	}

	const FString ModuleText = RegenerateOnlyFile(*this, CodeModel, ModulePath);
	TestEqual(TEXT("Either way the file is the same"), ModuleText, ClassText);
	if (TestTrue(TEXT("The regenerated file compiles"), Scope.RecompileWithTexts(ModuleText)))
	{
		TestFalse(TEXT("The module has nothing left to write"), CodeModel.FindModule(ModulePath).Pin()->IsModified());
		TestFalse(TEXT("Nor the class"), Holder->IsModified());
	}
	return true;
}

// -----------------------------------------------------------------------------------------------------
// SaveModule on the editor's own program: the member's file on disk is written, and the listeners hear of it.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelModuleMemberSaveTest, "System.VerseCodeModel.ModuleMember.Save", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelModuleMemberSaveTest::RunTest(const FString& Parameters)
{
	using UE::VerseCodeModel::Tests::FVerseCodeModelEditorTestFile;
	using UE::VerseCodeModel::Tests::StripWhitespace;

	const FVerseCodeModelEditorTestFile File(TEXT("vcm_mm_save"), TEXT(R"(vcm_mm_save_limit<public>:int = 3

vcm_mm_save<public> := class:
    Count<public>:int = vcm_mm_save_limit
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
	const TSharedPtr<FVerseCodeModelField> Limit = CodeModel.FindField(MakeChildVersePath(File.GetModulePath(), TEXT("vcm_mm_save_limit"))).Pin();
	const TSharedPtr<FVerseCodeModelIntValue> LimitValue = Limit.IsValid() ? CastNode<FVerseCodeModelIntValue>(Limit->GetMutableValue().Pin()) : nullptr;
	if (!TestNotNull(TEXT("The module's constant"), LimitValue.Get()))
	{
		return false;
	}

	TestTrue(TEXT("The constant is declared in the file"), FPaths::IsSamePath(Limit->GetCodeModel()->Source().GetSourceFilePath(Limit->GetVersePath()), File.GetFilePath()));
	TestTrue(TEXT("It is set"), LimitValue->SetValue(4).bOk);

	TArray<UE::Core::FVersePath> Heard;
	const FDelegateHandle Handle = CodeModel.Event().OnModuleSaved().AddLambda([&Heard](const UE::Core::FVersePath& VersePath) { Heard.Add(VersePath); });
	const bool bSaved = CodeModel.Save(File.GetModulePath());
	CodeModel.Event().OnModuleSaved().Remove(Handle);

	TestTrue(TEXT("The module saves"), bSaved);
	TestTrue(TEXT("Its listeners hear of it"), Heard.Contains(File.GetModulePath()));

	FString Written;
	if (TestTrue(TEXT("The file reads"), FFileHelper::LoadFileToString(Written, *File.GetFilePath())))
	{
		AddInfo(FString::Printf(TEXT("After the save the file holds:\n%s"), *Written));
		TestTrue(TEXT("The new value is on disk"), StripWhitespace(Written).Contains(TEXT("vcm_mm_save_limit<public>:int=4")));
		TestTrue(TEXT("The class of the file is kept"), StripWhitespace(Written).Contains(TEXT("Count<public>:int=vcm_mm_save_limit")));
	}

	// Edits are dropped so that the next test finds the file's module as it built.
	CodeModel.DiscardEdits();
	return true;
}

#endif // WITH_AUTOMATION_TESTS
