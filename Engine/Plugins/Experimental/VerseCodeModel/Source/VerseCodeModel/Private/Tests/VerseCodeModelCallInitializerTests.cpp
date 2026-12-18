// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelValue.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"

// A call as an initializer: `Turn:rotation = IdentityRotation()`. Read with its callee and its arguments, each argument
// edited through its own value where the catalog covers it. A field initializer may only call a function that converges,
// which only native functions declare, so the calls here are the engine's.

namespace UE::VerseCodeModel::CallInitializerTests
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;
using UE::VerseCodeModel::Tests::StripWhitespace;

static const TCHAR* const CallSnippet = TEXT(R"(
	using { /UnrealEngine.com/Temporary/SpatialMath }

	ci_thing<public> := class:
	    Weight<public>:int = 1

	ci_subject<public> := class:
	    Turn<public>:rotation = IdentityRotation()
	    Tilt<public>:rotation = MakeRotationFromYawPitchRollDegrees(45.0, 0.0, 0.0)
	    Weighed<public>:int = Abs(ci_thing{}.Weight)
	    Turns<public>:[]rotation = array{IdentityRotation()}
)");

static FVerseCodeModelTestScope MakeScope()
{
	return FVerseCodeModelTestScope::MakeWithNativePaths(CallSnippet, { TEXT("/Verse.org/Verse"), TEXT("/UnrealEngine.com/Temporary/SpatialMath") });
}

static TSharedPtr<FVerseCodeModelInvocationExpr> FindCall(FAutomationTestBase& Test, FVerseCodeModelClass& Class, const TCHAR* FieldName)
{
	const TSharedPtr<FVerseCodeModelExpressionValue> Value = ResolveMutableValueAs<FVerseCodeModelExpressionValue>(Class.GetMutableField(FieldName));
	const TSharedPtr<FVerseCodeModelInvocationExpr> Call = Value.IsValid() ? CastNode<FVerseCodeModelInvocationExpr>(Value->GetMutableExpression().Pin()) : nullptr;
	Test.TestNotNull(*FString::Printf(TEXT("'%s' holds a call"), FieldName), Call.Get());
	return Call;
}

static TSharedPtr<FVerseCodeModelFloatValue> FindFloatArgument(FAutomationTestBase& Test, FVerseCodeModelInvocationExpr& Call, int32 Index)
{
	const TSharedPtr<FVerseCodeModelLiteralExpr> Literal = CastNode<FVerseCodeModelLiteralExpr>(Call.GetMutableArgument(Index).Pin());
	const TSharedPtr<FVerseCodeModelFloatValue> Float = Literal.IsValid() ? CastNode<FVerseCodeModelFloatValue>(Literal->GetMutableValue().Pin()) : nullptr;
	Test.TestNotNull(*FString::Printf(TEXT("Argument %d is a float literal"), Index), Float.Get());
	return Float;
}

} // namespace UE::VerseCodeModel::CallInitializerTests

/** The callee by name and Verse path, the arguments one by one, the bracketing; a message and MakeAsset read as before. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelCallInitializerReadTest, "System.VerseCodeModel.CallInitializer.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelCallInitializerReadTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::CallInitializerTests;

	const FVerseCodeModelTestScope Scope = MakeScope();
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ci_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	if (const TSharedPtr<FVerseCodeModelInvocationExpr> Turn = FindCall(*this, *Class, TEXT("Turn")))
	{
		TestEqual(TEXT("The callee's path"), Turn->GetCalleeVersePath().ToString(), FString(TEXT("/UnrealEngine.com/Temporary/SpatialMath/IdentityRotation")));
		const TSharedPtr<const FVerseCodeModelIdentifierExpr> Callee = CastNode<FVerseCodeModelIdentifierExpr>(Turn->GetCallee().Pin());
		TestTrue(TEXT("The callee's name, a function"), Callee.IsValid() && Callee->GetName() == TEXT("IdentityRotation") && Callee->GetReferentKind() == EVerseCodeModelReferentKind::Function);
		TestEqual(TEXT("No argument"), Turn->GetArguments().Num(), 0);
		TestTrue(TEXT("A call that cannot fail"), Turn->GetBracketing() == EVerseCodeModelBracketing::Round);
	}

	if (const TSharedPtr<FVerseCodeModelInvocationExpr> Tilt = FindCall(*this, *Class, TEXT("Tilt")))
	{
		TestEqual(TEXT("Three arguments"), Tilt->GetArguments().Num(), 3);
		if (const TSharedPtr<FVerseCodeModelFloatValue> Yaw = FindFloatArgument(*this, *Tilt, 0))
		{
			TestEqual(TEXT("Each a value of its own"), Yaw->GetValue(), 45.0);
		}
	}

	if (const TSharedPtr<FVerseCodeModelInvocationExpr> Weighed = FindCall(*this, *Class, TEXT("Weighed")))
	{
		const TSharedPtr<const FVerseCodeModelIdentifierExpr> Argument = Weighed->GetArguments().Num() == 1 ? CastNode<FVerseCodeModelIdentifierExpr>(Weighed->GetArguments()[0].Pin()) : nullptr;
		const TSharedPtr<const FVerseCodeModelArchetypeExpr> Archetype = Argument.IsValid() ? CastNode<FVerseCodeModelArchetypeExpr>(Argument->GetContext().Pin()) : nullptr;
		TestTrue(TEXT("An argument that is an expression of its own names the class it builds"),
			Archetype.IsValid() && Archetype->GetTypeVersePath() == FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ci_thing")));
	}

	// A call that may fail is told apart, as a tree read from text has it: no field initializer compiles with one, since a
	// failable call does not converge.
	const TSharedPtr<FVerseCodeModelExpr> Failable = FVerseCodeModelExpr::ParseExprText(TEXT("Floor[1.5]"));
	const TSharedPtr<const FVerseCodeModelInvocationExpr> FailableCall = CastNode<FVerseCodeModelInvocationExpr>(Failable);
	TestTrue(TEXT("F[x] reads as a call in square brackets"), FailableCall.IsValid() && FailableCall->GetBracketing() == EVerseCodeModelBracketing::Square);

	return true;
}

/** The arguments edited one by one through their values, then a build of what the save wrote. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelCallInitializerEditArgumentsTest, "System.VerseCodeModel.CallInitializer.EditArguments", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelCallInitializerEditArgumentsTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::CallInitializerTests;

	const FVerseCodeModelTestScope Scope = MakeScope();
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ci_subject"));
	const TSharedPtr<FVerseCodeModelInvocationExpr> Tilt = Class.IsValid() ? FindCall(*this, *Class, TEXT("Tilt")) : nullptr;
	const TSharedPtr<FVerseCodeModelFloatValue> Yaw = Tilt.IsValid() ? FindFloatArgument(*this, *Tilt, 0) : nullptr;
	const TSharedPtr<FVerseCodeModelFloatValue> Roll = Tilt.IsValid() ? FindFloatArgument(*this, *Tilt, 2) : nullptr;
	if (!Yaw.IsValid() || !Roll.IsValid())
	{
		return false;
	}

	TestTrue(TEXT("The yaw is set"), Yaw->SetValue(90.0).bOk);
	TestTrue(TEXT("The roll is set"), Roll->SetValue(-10.0).bOk);
	TestTrue(TEXT("The field reports modified"), Class->GetField(TEXT("Tilt")).Pin()->IsModified());

	// The call in the array is left alone, so the array is too.
	const TSharedPtr<FVerseCodeModelArrayValue> Turns = ResolveMutableValueAs<FVerseCodeModelArrayValue>(Class->GetMutableField(TEXT("Turns")));
	TestTrue(TEXT("An array of calls is an array"), Turns.IsValid() && Turns->GetElementNum() == 1 && Turns->GetElementValue(0).Pin()->IsA<FVerseCodeModelExpressionValue>());

	FString Source;
	if (!Scope.RegenerateSource(*this, TEXT("ci_subject"), Source))
	{
		return false;
	}

	TestTrue(TEXT("The source spells the edited arguments"), StripWhitespace(Source).Contains(TEXT("MakeRotationFromYawPitchRollDegrees(90.0,0.0,-10.0)")));
	TestTrue(TEXT("And keeps the calls beside"), StripWhitespace(Source).Contains(TEXT("Turn<public>:rotation=IdentityRotation()")));
	if (TestTrue(TEXT("The regenerated source compiles"), Scope.RecompileWithTexts(Source)))
	{
		const TSharedPtr<FVerseCodeModelInvocationExpr> Reread = FindCall(*this, *Class, TEXT("Tilt"));
		const TSharedPtr<FVerseCodeModelFloatValue> RereadYaw = Reread.IsValid() ? FindFloatArgument(*this, *Reread, 0) : nullptr;
		TestTrue(TEXT("Read back as edited"), RereadYaw.IsValid() && RereadYaw->GetValue() == 90.0);
		TestFalse(TEXT("Nothing is left to write"), Class->IsModified());
	}

	return true;
}

/** A class named in an argument is renamed: the call follows and the file still compiles. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseCodeModelCallInitializerRenameTest, "System.VerseCodeModel.CallInitializer.RenameArgumentClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVerseCodeModelCallInitializerRenameTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseCodeModel::CallInitializerTests;

	const FVerseCodeModelTestScope Scope = MakeScope();
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}

	FVerseCodeModel& CodeModel = Scope.GetMutableCodeModel();
	const TSharedPtr<FVerseCodeModelClass> Class = Scope.FindSubjectClass(*this, TEXT("ci_subject"));
	if (!Class.IsValid())
	{
		return false;
	}

	const UE::Core::FVersePath Renamed = CodeModel.RenameClass(FVerseCodeModelTestScope::MakeTestVersePath(TEXT("ci_thing")), TEXT("ci_renamed"));
	if (!TestTrue(TEXT("Renamed"), Renamed.IsValid()))
	{
		return false;
	}

	const TSharedPtr<FVerseCodeModelExpressionValue> Weighed = ResolveMutableValueAs<FVerseCodeModelExpressionValue>(Class->GetMutableField(TEXT("Weighed")));
	TestTrue(TEXT("The model shows the new name"), Weighed.IsValid() && StripWhitespace(Weighed->ToDisplayString()) == TEXT("Abs(ci_renamed{}.Weight)"));
	TestFalse(TEXT("A rename is no edit of the value"), Weighed.IsValid() && Weighed->IsModified());

	FString Source;
	if (TestTrue(TEXT("The file regenerates"), CodeModel.Source().RegenerateClassSourceText(Renamed, Source)))
	{
		TestTrue(TEXT("The call spells the new name"), StripWhitespace(Source).Contains(TEXT("Abs(ci_renamed{}.Weight)")));
		TestTrue(TEXT("And the file compiles"), Scope.RecompileWithTexts(Source));
	}

	return true;
}

#endif // WITH_AUTOMATION_TESTS
