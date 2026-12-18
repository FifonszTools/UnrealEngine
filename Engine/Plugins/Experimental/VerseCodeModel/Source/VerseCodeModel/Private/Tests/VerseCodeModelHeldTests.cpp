// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Api/VerseCodeModelHeld.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Containers/VersePath.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelHeldFindClassTest, "System.VerseCodeModel.Held.FindClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelHeldFindClassTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	const FVerseCodeModelTestScope Scope(TEXT(
		"held_read<public> := class {}\n"
		"held_removed<public> := class {}\n"));
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const UE::Core::FVersePath ReadPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("held_read"));
	TestFalse(TEXT("A class nobody asked for is not held"), CodeModel.Held().FindClass(ReadPath).IsValid());
	TestFalse(TEXT("Asking Held() extracts nothing"), CodeModel.Held().FindClass(ReadPath).IsValid());

	const TSharedPtr<FVerseCodeModelClass> Extracted = CodeModel.FindClass(ReadPath).Pin();
	if (!TestNotNull(TEXT("FindClass extracts it"), Extracted.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Held once extracted, the same instance"), CodeModel.Held().FindClass(ReadPath).Pin() == Extracted);

	const UE::Core::FVersePath AddedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("held_added"));
	if (!TestTrue(TEXT("Added"), CodeModel.AddClass(AddedPath).IsValid()))
	{
		return false;
	}

	TestTrue(TEXT("An added class is held"), CodeModel.Held().FindClass(AddedPath).IsValid());

	const UE::Core::FVersePath RemovedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("held_removed"));
	if (!TestTrue(TEXT("Removed"), CodeModel.RemoveClass(RemovedPath).bOk))
	{
		return false;
	}

	TestFalse(TEXT("A removed class is gone, as to FindClass"), CodeModel.Held().FindClass(RemovedPath).IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelHeldGeneratedWithoutProgramTest, "System.VerseCodeModel.Held.GeneratedWithoutProgram", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelHeldGeneratedWithoutProgramTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Tests;

	// A compiler that never compiled, as while a build runs: Held() answers from the instances alone.
	FVerseCodeModelBuildInputs Inputs;
	Inputs.PackageMode = EVerseCodeModelPackageMode::ReuseEditorDigests;
	Inputs.VersePath = TEXT("/vcm_tests");
	Inputs.Snippets.Add({ TEXT("held_no_program.verse"), TEXT("held_no_program_unused<public> := class {}\n") });
	FVerseCodeModel CodeModel(FVerseCodeModelCompiler::MakeLocal(MoveTemp(Inputs)));
	if (!TestFalse(TEXT("No program"), CodeModel.IsProgramAvailable()))
	{
		return false;
	}

	const UE::Core::FVersePath GeneratedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("held_generated"));
	if (!TestTrue(TEXT("Generated"), CodeModel.AddGeneratedClass(GeneratedPath).IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Held = CodeModel.Held().FindClass(GeneratedPath).Pin();
	if (!TestNotNull(TEXT("A generated class is held with no program"), Held.Get()))
	{
		return false;
	}

	TestTrue(TEXT("Held as generated"), Held->GetAuthorship() == EVerseCodeModelClassAuthorship::Generated);

	const UE::Core::FVersePath UnusedPath = FVerseCodeModelTestScope::MakeTestVersePath(TEXT("held_no_program_unused"));
	TestFalse(TEXT("A class the program would declare is not held"), CodeModel.Held().FindClass(UnusedPath).IsValid());

	return true;
}

#endif // WITH_AUTOMATION_TESTS
