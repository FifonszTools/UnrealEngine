// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// -----------------------------------------------------------------------------------------------------
// Discarding the edits puts every open class back as the program compiled it, whatever was done to it:
// a member renamed, a class renamed, a class removed, a class added. The handles survive, as they do a
// build of unchanged sources, and the file reads as it did.
// -----------------------------------------------------------------------------------------------------

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelDiscardEditsTest, "System.VerseCodeModel.DiscardEdits", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelDiscardEditsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(R"(
		discard_a<public> := class:
		    Count<public>:int = 1

		discard_b<public> := class:
		    Value<public>:int = 2

		discard_holder<public> := class:
		    A<public>:discard_a = discard_a{}
	)"));

	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath APath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("discard_a"));
	const UE::Core::FVersePath BPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("discard_b"));
	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("discard_added"));

	const TSharedPtr<FVerseCodeModelClass> A = Scope.FindSubjectClass(*this, TEXT("discard_a"));
	const TSharedPtr<FVerseCodeModelClass> B = Scope.FindSubjectClass(*this, TEXT("discard_b"));
	const TSharedPtr<FVerseCodeModelClass> Holder = Scope.FindSubjectClass(*this, TEXT("discard_holder"));
	if (!A.IsValid() || !B.IsValid() || !Holder.IsValid())
	{
		return false;
	}

	FString SourceBefore;
	CodeModel.Source().RegenerateClassSourceText(APath, SourceBefore);
	const uint32 GenerationBefore = CodeModel.GetProgramGeneration();

	const TSharedPtr<FVerseCodeModelField> Count = A->GetMutableField(TEXT("Count")).Pin();
	TestTrue(TEXT("A member renames"), A->RenameField(TEXT("Count"), TEXT("Total")).bOk);
	TestTrue(TEXT("A class renames"), CodeModel.RenameClass(APath, TEXT("discard_renamed")).IsValid());
	TestTrue(TEXT("A class is removed"), CodeModel.RemoveClass(BPath).bOk);
	TestTrue(TEXT("A class is added"), CodeModel.AddClass(AddedPath).IsValid());
	TestTrue(TEXT("The holder followed the rename"), Holder->IsModified());

	TestTrue(TEXT("The edits are discarded"), CodeModel.DiscardEdits().bOk);

	TestTrue(TEXT("The renamed class is back at its path, the same instance"), CodeModel.FindClass(APath).Pin() == A && A->GetVersePath() == APath);
	TestFalse(TEXT("The new name is gone"), CodeModel.FindClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("discard_renamed"))).IsValid());
	if (TestNotNull(TEXT("The member handle survives"), Count.Get()))
	{
		TestEqual(TEXT("Under its compiled name"), Count->GetName(), FName(TEXT("Count")));
	}
	TestTrue(TEXT("The removed class is back"), CodeModel.FindClass(BPath).Pin() == B && !B->IsDeclarationRemoved());
	TestFalse(TEXT("The added class is forgotten"), CodeModel.FindClass(AddedPath).IsValid());
	TestFalse(TEXT("Nothing is modified"), A->IsModified() || B->IsModified() || Holder->IsModified());
	TestTrue(TEXT("The undo records no longer apply"), CodeModel.GetProgramGeneration() != GenerationBefore);

	FString SourceAfter;
	CodeModel.Source().RegenerateClassSourceText(APath, SourceAfter);
	TestEqual(TEXT("The file reads as it did"), SourceAfter, SourceBefore);

	TArray<UE::Core::FVersePath> AllClasses;
	CodeModel.Query().GatherAllClassVersePaths(AllClasses);
	TestTrue(TEXT("The query lists the compiled classes alone"), AllClasses.Contains(APath) && AllClasses.Contains(BPath) && !AllClasses.Contains(AddedPath));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
