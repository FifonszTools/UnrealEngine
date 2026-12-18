// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelSource.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "HAL/FileManager.h"
#include "Misc/Guid.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Tests/VerseCodeModelEditorTestFile.h"
#include "Types/VerseCodeModelPath.h"
#include "UObject/NameTypes.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelAuthorClassTestsPrivate
{

/** A class path and file beside the host file that no earlier run has used. */
void MakeUniqueSibling(const UE::VerseCodeModel::Tests::FVerseCodeModelEditorTestFile& Host, UE::Core::FVersePath& OutClassPath, FString& OutFilePath)
{
	const FString Name = FString::Printf(TEXT("vcm_author_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits).ToLower());
	OutClassPath = MakeChildVersePath(Host.GetModulePath(), Name);
	OutFilePath = FPaths::Combine(FPaths::GetPath(Host.GetFilePath()), Name + TEXT(".verse"));
}

} // namespace VerseCodeModelAuthorClassTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAuthorClassRefusalsTest, "System.VerseCodeModel.AuthorClass.Refusals", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAuthorClassRefusalsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT("ac_authored<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath GeneratedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ac_generated"));
	if (!TestTrue(TEXT("Generated"), CodeModel.AddGeneratedClass(GeneratedPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Generated = CodeModel.FindClass(GeneratedPath).Pin();
	const TSharedPtr<FVerseCodeModelClass> Authored = Scope.FindSubjectClass(*this, TEXT("ac_authored"));
	if (!TestNotNull(TEXT("The generated class opens"), Generated.Get()) || !Authored.IsValid())
	{
		return false;
	}

	TestFalse(TEXT("A compiled class is already the user's"), Authored->Author().bOk);
	TestTrue(TEXT("Still generated after the refusal"), Generated->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated);
	TestTrue(TEXT("A generated class is authored, into a file of its own"), Generated->Author().bOk);
	TestFalse(TEXT("And is no longer generated"), Generated->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated);
	return true;
}

/** The editor's own program, where the content module has a folder: placement, the class's state, and the text, with nothing written. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAuthorClassEditorProgramTest, "System.VerseCodeModel.AuthorClass.EditorProgram", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAuthorClassEditorProgramTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelAuthorClassTestsPrivate;

	// A file of the tests' own in the editor's program, whose folder spells the module an authored class can land in.
	const FVerseCodeModelEditorTestFile Host(TEXT("vcm_author_host_a"), TEXT("vcm_author_host_a<public> := class {}\n"));
	if (!Host.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel* CodeModel = &UVerseCodeModelSubsystem::Get()->GetMutableCodeModel();
	UE::Core::FVersePath ClassPath;
	FString FilePath;
	MakeUniqueSibling(Host, ClassPath, FilePath);
	if (!TestTrue(TEXT("Generated"), CodeModel->AddGeneratedClass(ClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel->FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("The generated class opens"), Class.Get()))
	{
		return false;
	}
	TestTrue(TEXT("Concrete"), Class->AddSpecifier(EVerseCodeModelClassSpecifier::Concrete).bOk);
	TestTrue(TEXT("A field"), Class->AddField(FName("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).IsValid());

	if (!TestTrue(TEXT("Authored beside the host file"), Class->Author().bOk))
	{
		return false;
	}

	TestTrue(TEXT("The same instance"), CodeModel->FindClass(ClassPath).Pin() == Class);
	TestTrue(TEXT("Authored"), Class->GetAuthorship() == EVerseCodeModelClassAuthorship::Authored);
	TestTrue(TEXT("Added"), Class->IsDeclarationAdded());
	TestTrue(TEXT("Pending for a save"), Class->IsModified());
	TestEqual(TEXT("Placed in the file"), FPaths::ConvertRelativePathToFull(Class->GetCodeModel()->Source().GetSourceFilePath(Class->GetVersePath())), FPaths::ConvertRelativePathToFull(FilePath));
	TestTrue(TEXT("Source text editable now"), CodeModel->Source().IsSourceTextEditable(ClassPath));
	TestTrue(TEXT("Keeps its specifier"), Class->HasSpecifier(EVerseCodeModelClassSpecifier::Concrete));
	TestEqual(TEXT("Keeps its field"), Class->GetFields().Num(), 1);
	TestFalse(TEXT("Not generated over again"), CodeModel->AddGeneratedClass(ClassPath).IsValid());
	TestFalse(TEXT("Not authored twice"), Class->Author().bOk);

	FString SourceText;
	if (TestTrue(TEXT("Regenerates"), CodeModel->Source().RegenerateClassSourceText(ClassPath, SourceText)))
	{
		const FString Stripped = UE::VerseCodeModel::Tests::StripWhitespace(SourceText);
		TestTrue(TEXT("Declares the class"), Stripped.Contains(GetVersePathLeaf(ClassPath) + TEXT("<public>:=class<concrete>"), ESearchCase::CaseSensitive));
		TestTrue(TEXT("Declares the field"), Stripped.Contains(TEXT("Count<public>:int=3"), ESearchCase::CaseSensitive));
		// The folders spell the module path down to the file, so the file declares no module part.
		TestFalse(TEXT("No module wrapper"), Stripped.Contains(TEXT(":=module"), ESearchCase::CaseSensitive));
	}

	TestTrue(TEXT("Forgotten"), CodeModel->RemoveClass(ClassPath).bOk);
	TestFalse(TEXT("Nothing was written"), IFileManager::Get().FileExists(*FilePath));
	return true;
}

/** An authored class saves again while its file exists, since the file is its own. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelAuthorClassSavesTwiceTest, "System.VerseCodeModel.AuthorClass.SavesTwice", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelAuthorClassSavesTwiceTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;
	using namespace VerseCodeModelAuthorClassTestsPrivate;

	const FVerseCodeModelEditorTestFile Host(TEXT("vcm_author_host_b"), TEXT("vcm_author_host_b<public> := class {}\n"));
	if (!Host.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel* CodeModel = &UVerseCodeModelSubsystem::Get()->GetMutableCodeModel();
	UE::Core::FVersePath ClassPath;
	FString FilePath;
	MakeUniqueSibling(Host, ClassPath, FilePath);
	if (!TestTrue(TEXT("Generated"), CodeModel->AddGeneratedClass(ClassPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = CodeModel->FindClass(ClassPath).Pin();
	if (!TestNotNull(TEXT("The generated class opens"), Class.Get()) || !TestTrue(TEXT("Authored"), Class->Author().bOk))
	{
		return false;
	}

	const bool bSaved = TestTrue(TEXT("Saved once"), CodeModel->Save(ClassPath)) && TestTrue(TEXT("The file exists"), IFileManager::Get().FileExists(*FilePath));
	if (bSaved)
	{
		TestTrue(TEXT("Edited after the save"), Class->AddField(FName("Count"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(3)).IsValid());
		TestTrue(TEXT("Saved again over its own file"), CodeModel->Save(ClassPath));

		FString Written;
		TestTrue(TEXT("The file reads"), FFileHelper::LoadFileToString(Written, *FilePath));
		TestTrue(TEXT("The second save is in the file"), UE::VerseCodeModel::Tests::StripWhitespace(Written).Contains(TEXT("Count<public>:int=3"), ESearchCase::CaseSensitive));
	}

	// The file of a forgotten class stays, so it is taken away here: an added class the next build would otherwise see.
	TestTrue(TEXT("Forgotten"), CodeModel->RemoveClass(ClassPath).bOk);
	IFileManager::Get().Delete(*FilePath, /*RequireExists*/ false, /*EvenReadOnly*/ true);
	TestFalse(TEXT("The file is gone"), IFileManager::Get().FileExists(*FilePath));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
