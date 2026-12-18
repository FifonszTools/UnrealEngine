// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Logging/LogVerbosity.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "UObject/Class.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// Named rather than anonymous, and not shared with the sibling test files: a unity build merges these
// translation units, so a helper named the same in two of them is a redefinition.
namespace VerseCodeModelFailedBuildTestsPrivate
{

using FTestScope = UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

/**
 * Two classes: one the test opens before the failed build, one it only asks for afterwards. The failed build is a real
 * compile of the snippet with a broken declaration added, so the failed program still declares both.
 */
const TCHAR* FailedBuildSnippet = TEXT(R"(
	open_class<public> := class<concrete>:
	    Value<public>:int = 1

	closed_class<public> := class<concrete>:
	    Value<public>:int = 2
)");

TSharedPtr<FVerseCodeModelIntValue> FindValue(FVerseCodeModelClass& Class)
{
	return ResolveMutableValueAs<FVerseCodeModelIntValue>(Class.GetMutableField(TEXT("Value")));
}

} // namespace VerseCodeModelFailedBuildTestsPrivate

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFailedBuildKeepsOpenClassesTest, "System.VerseCodeModel.FailedBuild.KeepsOpenClasses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFailedBuildKeepsOpenClassesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelFailedBuildTestsPrivate;

	const FTestScope Scope(FailedBuildSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("open_class"));
	const TSharedPtr<FVerseCodeModelIntValue> Value = Class.IsValid() ? FindValue(*Class) : nullptr;
	if (!TestNotNull(TEXT("Value is an int"), Value.Get()))
	{
		return false;
	}
	Value->SetValue(5);

	if (!Scope.RecompileBroken(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	TestEqual(TEXT("State"), FString(LexToString(CodeModel.GetState())), FString(LexToString(EVerseCodeModelState::LastBuildFailed)));
	TestTrue(TEXT("The open class is the same instance"),
		CodeModel.FindClass(FTestScope::MakeTestVersePath(TEXT("open_class"))).Pin() == Class);
	TestEqual(TEXT("The unsaved edit survives"), Value->GetValue(), int64(5));
	TestTrue(TEXT("The class still reports the edit"), Class->IsModified());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFailedBuildRefusesChangesTest, "System.VerseCodeModel.FailedBuild.RefusesChanges", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFailedBuildRefusesChangesTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelFailedBuildTestsPrivate;

	const FTestScope Scope(FailedBuildSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	if (!Scope.FindSubjectClass(*this, TEXT("open_class")).IsValid() || !Scope.RecompileBroken(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	TestFalse(TEXT("A class that was not open is not extracted"),
		CodeModel.FindClass(FTestScope::MakeTestVersePath(TEXT("closed_class"))).IsValid());
	TestFalse(TEXT("No class is added"), CodeModel.AddClass(FTestScope::MakeTestVersePath(TEXT("added_class"))).IsValid());

	AddExpectedMessagePlain(TEXT("is not saved while the code model is LastBuildFailed"), ELogVerbosity::Warning);
	TestFalse(TEXT("The open class is not saved"), CodeModel.Save(FTestScope::MakeTestVersePath(TEXT("open_class"))));

	// Degraded rather than empty: path queries still answer from what the failed build left behind.
	TestEqual(TEXT("Path kinds still answer"),
		UEnum::GetValueAsString(CodeModel.Query().GetVersePathKind(FTestScope::MakeTestVersePath(TEXT("closed_class")))),
		UEnum::GetValueAsString(EVersePathKind::Class));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFailedBuildRecoversTest, "System.VerseCodeModel.FailedBuild.RecoversOnSuccess", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFailedBuildRecoversTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelFailedBuildTestsPrivate;

	const FTestScope Scope(FailedBuildSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	if (!Scope.RecompileBroken(*this) || !TestTrue(TEXT("The fixed snippet compiled"), Scope.Recompile()))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();
	TestEqual(TEXT("State"), FString(LexToString(CodeModel.GetState())), FString(LexToString(EVerseCodeModelState::Available)));
	TestTrue(TEXT("A class is extracted again"),
		CodeModel.FindClass(FTestScope::MakeTestVersePath(TEXT("closed_class"))).IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelFailedBuildEmptyBuildTest, "System.VerseCodeModel.FailedBuild.EmptyBuildKeepsState", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelFailedBuildEmptyBuildTest::RunTest(const FString& Parameters)
{
	using namespace VerseCodeModelFailedBuildTestsPrivate;

	const FTestScope Scope(FailedBuildSnippet);
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FVerseCodeModel& CodeModel = Scope.GetCodeModel();

	Scope.SimulateEmptyBuild();
	TestEqual(TEXT("An empty build after a success stays available"),
		FString(LexToString(CodeModel.GetState())), FString(LexToString(EVerseCodeModelState::Available)));

	// What Solaris does when the sources are reverted to the last successful build: it compiles nothing and succeeds,
	// leaving the program the failed build replaced.
	if (!Scope.RecompileBroken(*this))
	{
		return false;
	}
	Scope.SimulateEmptyBuild();
	TestEqual(TEXT("An empty build after a failure stays failed"),
		FString(LexToString(CodeModel.GetState())), FString(LexToString(EVerseCodeModelState::LastBuildFailed)));

	TestTrue(TEXT("The fixed snippet compiled"), Scope.Recompile());
	TestEqual(TEXT("A build that compiles recovers"),
		FString(LexToString(CodeModel.GetState())), FString(LexToString(EVerseCodeModelState::Available)));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
