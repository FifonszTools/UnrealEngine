// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelNode.h"
#include "VerseCodeModelTestScope.h"
#include "VerseCodeModelTools.h"
#include "VerseCodeModelToolsetTestUtilities.h"
#include "VerseCodeModelToolsetTypes.h"

// A call as an initializer, `Tilt:rotation = MakeRotationFromYawPitchRollDegrees(45.0, 0.0, 0.0)`: GetValueExpression
// lists its tree, and a value path that goes on into the call reads and writes a literal argument, directly or through
// an archetype passed as an argument.

namespace UE::VerseCodeModel::Toolset::CallInitializerTests
{

using namespace UE::VerseCodeModel::Toolset::TestUtilities;

const TCHAR* CallSnippet = TEXT(R"(
	using { /UnrealEngine.com/Temporary/SpatialMath }

	vci_subject<public> := class:
	    Plain<public>:int = 1
	    Tilt<public>:rotation = MakeRotationFromYawPitchRollDegrees(45.0, 0.0, 0.0)
	    Spin<public>:rotation = MakeRotation(vector3{X := 0.0, Y := 0.0, Z := 1.0}, 3.0)
	    Tilts<public>:[]rotation = array{MakeRotationFromYawPitchRollDegrees(10.0, 20.0, 30.0)}
)");

const FVerseCodeModelExprInfo* FindExprAt(const TArray<FVerseCodeModelExprInfo>& Infos, const TCHAR* Path)
{
	return Infos.FindByPredicate([Path](const FVerseCodeModelExprInfo& Info)
		{
			return Info.Path == Path;
		});
}

} // namespace UE::VerseCodeModel::Toolset::CallInitializerTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelToolsetCallInitializerTest, "System.VerseCodeModelToolset.CallInitializer", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelToolsetCallInitializerTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::Toolset::CallInitializerTests;

	IgnoreCapturedScriptErrors(*this);
	const FToolsetTestScope Scope(CallSnippet, UE::VerseCodeModel::Tests::EVerseCodeModelTestRoot::User,
		{ TEXT("/Verse.org/Verse"), TEXT("/UnrealEngine.com/Temporary/SpatialMath") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const FString Subject = Scope.Path(TEXT("vci_subject"));
	const FString Errors = CaptureRaisedErrors([this, &Scope, &Subject]()
	{
		// The tree of a call: the call first, then its callee and its arguments, each with its path.
		const TArray<FVerseCodeModelExprInfo> Tilt = UVerseCodeModelTools::GetValueExpression(Subject, TEXT("Tilt"));
		if (TestTrue(TEXT("A call initializer has a tree"), !Tilt.IsEmpty()))
		{
			TestTrue(TEXT("Whose first node is the call"), Tilt[0].Kind == EVerseCodeModelNodeKind::Invocation && Tilt[0].Depth == 0);
			const FVerseCodeModelExprInfo* Yaw = FindExprAt(Tilt, TEXT("Tilt.0"));
			TestTrue(TEXT("An argument is a literal at the call's path and its position"), Yaw != nullptr && Yaw->Kind == EVerseCodeModelNodeKind::Literal && Yaw->Depth == 1);
			TestNotNull(TEXT("The last argument is listed too"), FindExprAt(Tilt, TEXT("Tilt.2")));
		}
		TestTrue(TEXT("A value held as a literal has no tree"), UVerseCodeModelTools::GetValueExpression(Subject, TEXT("Plain")).IsEmpty());

		// A literal argument is a value at its path.
		const FVerseCodeModelValueInfo Yaw = UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Tilt.0"));
		TestTrue(*FString::Printf(TEXT("An argument reads as a float: '%s'"), *Yaw.ValueText), Yaw.Kind == EVerseCodeModelNodeKind::Float && Yaw.DisplayText == TEXT("45.0"));

		// An archetype passed as an argument: its members by name, then the argument after it.
		const TArray<FVerseCodeModelExprInfo> Spin = UVerseCodeModelTools::GetValueExpression(Subject, TEXT("Spin"));
		const FVerseCodeModelExprInfo* Axis = FindExprAt(Spin, TEXT("Spin.0"));
		TestTrue(TEXT("An archetype argument is listed with its type"), Axis != nullptr && Axis->Kind == EVerseCodeModelNodeKind::ArchetypeExpr && Axis->Name == TEXT("vector3"));
		TestNotNull(TEXT("And its members by name"), FindExprAt(Spin, TEXT("Spin.0.Z")));
		TestEqual(TEXT("A member of an archetype argument reads"), UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Spin.0.Z")).DisplayText, FString(TEXT("1.0")));
		TestEqual(TEXT("The argument after it reads"), UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Spin.1")).DisplayText, FString(TEXT("3.0")));

		// A call that is an element of an array.
		TestEqual(TEXT("An argument of a call in an array reads"), UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Tilts.0.1")).DisplayText, FString(TEXT("20.0")));

		// Writes go through the same paths.
		UVerseCodeModelTools::SetValue(Subject, TEXT("Tilt.0"), TEXT("90.0"));
		UVerseCodeModelTools::SetValue(Subject, TEXT("Spin.0.Z"), TEXT("0.5"));
		TestEqual(TEXT("An argument is set"), UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Tilt.0")).DisplayText, FString(TEXT("90.0")));
		TestTrue(TEXT("Which the initializer reports as an edit"), UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Tilt")).bIsModified);

		FString Source;
		if (Scope.RegenerateAndRecompile(*this, TEXT("vci_subject"), Source))
		{
			const FString Stripped = RemoveWhitespace(Source);
			TestTrue(*FString::Printf(TEXT("The source spells the call with the new argument:\n%s"), *Source),
				Stripped.Contains(TEXT("Tilt<public>:rotation=MakeRotationFromYawPitchRollDegrees(90.0,0.0,0.0)")));
			TestTrue(TEXT("And the archetype argument with the new member"), Stripped.Contains(TEXT("Z:=0.5")));
		}
	});
	TestEqual(TEXT("Nothing was raised"), Errors, FString());

	// A path that stops on the call's archetype argument, or names no argument, names no value.
	const FString Refusals = CaptureRaisedErrors([&Subject]()
	{
		UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Spin.0"));
		UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Tilt.7"));
		UVerseCodeModelTools::GetValueInfo(Subject, TEXT("Plain.0"));
	});
	TestTrue(*FString::Printf(TEXT("Each is refused:\n%s"), *Refusals),
		Refusals.Contains(TEXT("'Spin.0'")) && Refusals.Contains(TEXT("'Tilt.7'")) && Refusals.Contains(TEXT("'Plain.0'")));

	return true;
}

#endif // WITH_AUTOMATION_TESTS
