// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRemoveClassRegenerateTest, "System.VerseCodeModel.RemoveClass.Regenerate", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRemoveClassRegenerateTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FString FixtureText = TEXT(
		"rc_kept<public> := class:\n"
		"    Count<public>:int = 1\n"
		"rc_removed<public> := class:\n"
		"    Label<public>:string = \"x\"\n");
	const UE::Core::FVersePath RemovedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rc_removed"));

	FString GeneratedText;
	{
		const FVerseCodeModelTestScope Scope(FixtureText);
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}

		FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
		if (!TestTrue(TEXT("Removed"), CodeModel.RemoveClass(RemovedPath).bOk))
		{
			return false;
		}

		TestFalse(TEXT("Gone to FindClass before its save"), CodeModel.FindClass(RemovedPath).IsValid());

		if (!TestTrue(TEXT("Regenerated"), CodeModel.Source().RegenerateClassSourceText(RemovedPath, GeneratedText)))
		{
			return false;
		}
	}

	const FString Stripped = StripWhitespace(GeneratedText);
	TestFalse(TEXT("The removed class is gone"), Stripped.Contains(TEXT("rc_removed")));
	TestTrue(TEXT("The other class stays"), Stripped.Contains(TEXT("rc_kept<public>:=class")));
	TestTrue(TEXT("The other class keeps its members"), Stripped.Contains(TEXT("Count<public>:int=1")));

	const FVerseCodeModelTestScope Reparsed(GeneratedText);
	if (!Reparsed.ReportCompiled(*this))
	{
		return false;
	}

	TestTrue(TEXT("The kept class resolves"), Reparsed.FindSubjectClass(*this, TEXT("rc_kept")).IsValid());
	TestFalse(TEXT("The removed class no longer resolves"), Reparsed.GetCodeModel().FindClass(RemovedPath).IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRemoveClassAddedTest, "System.VerseCodeModel.RemoveClass.Added", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRemoveClassAddedTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT("rc_added_base<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rc_added_subject"));
	if (!TestTrue(TEXT("Added"), CodeModel.AddClass(AddedPath).IsValid()))
	{
		return false;
	}

	TArray<UE::Core::FVersePath> AddedPaths;
	CodeModel.Query().GatherAllClassVersePaths(AddedPaths);
	TestTrue(TEXT("Listed among the classes before a build"), AddedPaths.Contains(AddedPath));

	TestTrue(TEXT("Removed"), CodeModel.RemoveClass(AddedPath).bOk);

	AddedPaths.Reset();
	CodeModel.Query().GatherAllClassVersePaths(AddedPaths);
	TestFalse(TEXT("Forgotten at once"), AddedPaths.Contains(AddedPath));
	TestFalse(TEXT("Nothing to find"), CodeModel.FindClass(AddedPath).IsValid());

	return true;
}

// -----------------------------------------------------------------------------------------------------
// RestoreRemovedClass undoes a removal before its save: the built class is back to every query and finder, with
// its members, and its file regenerates with it again. A class nothing removed has nothing to restore.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelRemoveClassRestoreTest, "System.VerseCodeModel.RemoveClass.Restore", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelRemoveClassRestoreTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(
		"rc_restore_kept<public> := class:\n"
		"    Count<public>:int = 1\n"
		"rc_restore_subject<public> := class:\n"
		"    Label<public>:string = \"x\"\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath SubjectPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("rc_restore_subject"));
	// Opened first: the source is built for open classes only.
	if (!TestTrue(TEXT("The subject resolves"), CodeModel.FindClass(SubjectPath).IsValid()))
	{
		return false;
	}

	FString BeforeText;
	if (!TestTrue(TEXT("Regenerated before the removal"), CodeModel.Source().RegenerateClassSourceText(SubjectPath, BeforeText)))
	{
		return false;
	}

	TestNull(TEXT("Nothing to restore before a removal"), CodeModel.RestoreRemovedClass(SubjectPath).Pin().Get());

	if (!TestTrue(TEXT("Removed"), CodeModel.RemoveClass(SubjectPath).bOk))
	{
		return false;
	}
	TestFalse(TEXT("Gone to FindClass"), CodeModel.FindClass(SubjectPath).IsValid());
	TestFalse(TEXT("Gone to the queries"), CodeModel.Query().HasVersePath(SubjectPath));
	TestFalse(TEXT("Removing it again finds nothing to remove"), CodeModel.RemoveClass(SubjectPath).bOk);

	const TSharedPtr<FVerseCodeModelClass> Restored = CodeModel.RestoreRemovedClass(SubjectPath).Pin();
	if (!TestNotNull(TEXT("Restored"), Restored.Get()))
	{
		return false;
	}

	TestFalse(TEXT("No longer flagged for removal"), Restored->IsDeclarationRemoved());
	TestTrue(TEXT("FindClass hands out the restored class"), CodeModel.FindClass(SubjectPath).Pin() == Restored);
	TestTrue(TEXT("The queries have it again"), CodeModel.Query().HasVersePath(SubjectPath));
	TestTrue(TEXT("With its member"), Restored->GetField(TEXT("Label")).IsValid());

	FString AfterText;
	if (TestTrue(TEXT("Regenerated after the restore"), CodeModel.Source().RegenerateClassSourceText(SubjectPath, AfterText)))
	{
		TestEqual(TEXT("The file reads as before the removal"), AfterText, BeforeText);
	}

	return true;
}

// What the next save owes a declaration, through its life: kept, added, removed, put back, built.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelClassWriteIntentTest, "System.VerseCodeModel.RemoveClass.WriteIntent", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelClassWriteIntentTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT("wi_declared<public> := class:\n    Value<public>:int = 1\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Declared = Scope.FindSubjectClass(*this, TEXT("wi_declared"));
	if (!Declared.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("A declared class is kept"), Declared->GetWriteIntent() == EVerseCodeModelWriteIntent::Keep);
	TestTrue(TEXT("An edit to it keeps it"), Declared->AddField(TEXT("Other"), FVerseCodeModelValue::Make<FVerseCodeModelIntValue>(2)).IsValid() && Declared->GetWriteIntent() == EVerseCodeModelWriteIntent::Keep);

	if (TestTrue(TEXT("Removed"), CodeModel.RemoveClass(Declared->GetVersePath()).bOk))
	{
		TestTrue(TEXT("A removed declared class is to be removed"), Declared->GetWriteIntent() == EVerseCodeModelWriteIntent::Remove);
		TestTrue(TEXT("Restored"), CodeModel.RestoreRemovedClass(Declared->GetVersePath()).IsValid());
		TestTrue(TEXT("Restored, it is kept again"), Declared->GetWriteIntent() == EVerseCodeModelWriteIntent::Keep);
	}

	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("wi_added"));
	const TSharedPtr<FVerseCodeModelClass> Added = CodeModel.AddClass(AddedPath).Pin();
	if (!TestNotNull(TEXT("A class added"), Added.Get()))
	{
		return false;
	}

	TestTrue(TEXT("An added class is to be inserted"), Added->GetWriteIntent() == EVerseCodeModelWriteIntent::Insert);

	FString Text;
	if (Scope.RegenerateSource(*this, TEXT("wi_declared"), Text) && TestTrue(TEXT("Compiles"), Scope.RecompileWithClassFiles(Text, { AddedPath })))
	{
		TestTrue(TEXT("Built, the added class is kept"), Added->GetWriteIntent() == EVerseCodeModelWriteIntent::Keep);
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
