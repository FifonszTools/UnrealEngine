// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Optional.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTestScope.h"
#include "VerseRotationText.h"

// Named rather than anonymous: a unity build merges the test files, so a helper named the same in two of them is a redefinition.
namespace VerseRotationTextTestsPrivate
{

using UE::VerseCodeModel::Tests::FVerseCodeModelTestScope;

constexpr double Tolerance = 1.0e-6;

/** The angles, unit and function read, as one string, so that a mismatch reports all of them. */
FString Describe(const TOptional<FVerseRotationAngles>& Angles)
{
	if (!Angles.IsSet())
	{
		return TEXT("<unread>");
	}
	return FString::Printf(TEXT("%.4f %.4f %.4f %s [%s]"), Angles->YawDegrees, Angles->PitchDegrees, Angles->RollDegrees,
		Angles->Unit == EVerseRotationAngleUnit::Degrees ? TEXT("degrees") : TEXT("radians"), *Angles->FunctionText);
}

}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseRotationTextReadTest, "System.VerseCodeModel.RotationText.Read", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVerseRotationTextReadTest::RunTest(const FString& Parameters)
{
	using namespace VerseRotationTextTestsPrivate;

	TestEqual(TEXT("An empty rotation is no turn"), Describe(FVerseRotationText::Read(TEXT("rotation{}"))), FString(TEXT("0.0000 0.0000 0.0000 degrees []")));
	TestEqual(TEXT("The identity is no turn"), Describe(FVerseRotationText::Read(TEXT(" IdentityRotation() "))), FString(TEXT("0.0000 0.0000 0.0000 degrees []")));
	TestEqual(TEXT("Yaw, pitch and roll in degrees are read in that order, with the function as spelled"),
		Describe(FVerseRotationText::Read(TEXT("MakeRotationFromYawPitchRollDegrees(90.0, -20.0, 5.0)"))),
		FString(TEXT("90.0000 -20.0000 5.0000 degrees [MakeRotationFromYawPitchRollDegrees]")));
	TestEqual(TEXT("Angles in radians are read as degrees, and the unit is kept"),
		Describe(FVerseRotationText::Read(TEXT("MakeRotationFromYawPitchRollRadians(1.5707963267948966, 0.0, -0.5)"))),
		FString(TEXT("90.0000 0.0000 -28.6479 radians [MakeRotationFromYawPitchRollRadians]")));
	TestEqual(TEXT("A function qualified by its module's path is read, the qualifier kept"),
		Describe(FVerseRotationText::Read(TEXT("(/Verse.org/SpatialMath:)MakeRotationFromYawPitchRollDegrees(1.0, 2.0, 3.0)"))),
		FString(TEXT("1.0000 2.0000 3.0000 degrees [(/Verse.org/SpatialMath:)MakeRotationFromYawPitchRollDegrees]")));
	TestEqual(TEXT("A function read through its module is read, the module kept"),
		Describe(FVerseRotationText::Read(TEXT("SpatialMath.MakeRotationFromYawPitchRollDegrees(1.0, 2.0, 3.0)"))),
		FString(TEXT("1.0000 2.0000 3.0000 degrees [SpatialMath.MakeRotationFromYawPitchRollDegrees]")));
	TestEqual(TEXT("A literal in an exponent's form is read"),
		Describe(FVerseRotationText::Read(TEXT("MakeRotationFromYawPitchRollDegrees(1.5e1, 0.0, 0.0)"))),
		FString(TEXT("15.0000 0.0000 0.0000 degrees [MakeRotationFromYawPitchRollDegrees]")));

	TestFalse(TEXT("An angle that is a name leaves the rotation unread"), FVerseRotationText::Read(TEXT("MakeRotationFromYawPitchRollDegrees(Yaw, 0.0, 0.0)")).IsSet());
	TestFalse(TEXT("An angle that is an expression leaves the rotation unread"), FVerseRotationText::Read(TEXT("MakeRotationFromYawPitchRollDegrees(45.0 * 2.0, 0.0, 0.0)")).IsSet());
	TestFalse(TEXT("A call with two angles is not read"), FVerseRotationText::Read(TEXT("MakeRotationFromYawPitchRollDegrees(1.0, 2.0)")).IsSet());
	TestFalse(TEXT("Another function is not read"), FVerseRotationText::Read(TEXT("MakeRotationFromEulerDegrees(0.0, 0.0, 0.0)")).IsSet());
	TestFalse(TEXT("A function only named the same at its end is not read"), FVerseRotationText::Read(TEXT("MyMakeRotationFromYawPitchRollDegrees(1.0, 2.0, 3.0)")).IsSet());
	TestFalse(TEXT("A name is not read"), FVerseRotationText::Read(TEXT("StartRotation")).IsSet());
	TestFalse(TEXT("No text is not read"), FVerseRotationText::Read(TEXT("")).IsSet());

	const TOptional<FVerseRotationAngles> Angles = FVerseRotationText::Read(TEXT("MakeRotationFromYawPitchRollDegrees(90.0, -20.0, 5.0)"));
	if (TestTrue(TEXT("The angles are read"), Angles.IsSet()))
	{
		TestTrue(TEXT("As a rotator they are Unreal's pitch, yaw and roll"), Angles->ToRotator().Equals(FRotator(-20.0, 90.0, 5.0), Tolerance));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseRotationTextWriteTest, "System.VerseCodeModel.RotationText.Write", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVerseRotationTextWriteTest::RunTest(const FString& Parameters)
{
	using namespace VerseRotationTextTestsPrivate;

	const TCHAR* const Spelled = TEXT("SpelledDegrees");

	TOptional<FVerseRotationAngles> Degrees = FVerseRotationText::Read(TEXT("MakeRotationFromYawPitchRollDegrees(90.0, -20.0, 5.0)"));
	if (TestTrue(TEXT("A rotation in degrees is read"), Degrees.IsSet()))
	{
		Degrees->YawDegrees = 45.0;
		TestEqual(TEXT("A change is written through the function the text called"), FVerseRotationText::Write(*Degrees, Spelled),
			FString(TEXT("MakeRotationFromYawPitchRollDegrees(45.0, -20.0, 5.0)")));
	}

	TOptional<FVerseRotationAngles> Radians = FVerseRotationText::Read(TEXT("MakeRotationFromYawPitchRollRadians(0.0, 0.0, 0.0)"));
	if (TestTrue(TEXT("A rotation in radians is read"), Radians.IsSet()))
	{
		Radians->YawDegrees = 180.0;
		const FString Written = FVerseRotationText::Write(*Radians, Spelled);
		TestTrue(FString::Printf(TEXT("A change is written in the radians the text used (%s)"), *Written), Written.StartsWith(TEXT("MakeRotationFromYawPitchRollRadians(3.14159"), ESearchCase::CaseSensitive));
		const TOptional<FVerseRotationAngles> ReadBack = FVerseRotationText::Read(Written);
		TestTrue(TEXT("and reads back as the same angle"), ReadBack.IsSet() && FMath::IsNearlyEqual(ReadBack->YawDegrees, 180.0, 1.0e-3));
	}

	TOptional<FVerseRotationAngles> Qualified = FVerseRotationText::Read(TEXT("(/Verse.org/SpatialMath:)MakeRotationFromYawPitchRollDegrees(1.0, 2.0, 3.0)"));
	if (TestTrue(TEXT("A qualified call is read"), Qualified.IsSet()))
	{
		Qualified->RollDegrees = -7.5;
		TestEqual(TEXT("A change keeps the qualifier"), FVerseRotationText::Write(*Qualified, Spelled),
			FString(TEXT("(/Verse.org/SpatialMath:)MakeRotationFromYawPitchRollDegrees(1.0, 2.0, -7.5)")));
	}

	TOptional<FVerseRotationAngles> Empty = FVerseRotationText::Read(TEXT("rotation{}"));
	if (TestTrue(TEXT("An empty rotation is read"), Empty.IsSet()))
	{
		Empty->PitchDegrees = 30.0;
		TestEqual(TEXT("A change of a text with no call is written through the function in degrees as spelled for the class"),
			FVerseRotationText::Write(*Empty, Spelled), FString(TEXT("SpelledDegrees(0.0, 30.0, 0.0)")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseRotationTextSpellTest, "System.VerseCodeModel.RotationText.SpellDegreesFunction", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVerseRotationTextSpellTest::RunTest(const FString& Parameters)
{
	using namespace VerseRotationTextTestsPrivate;

	const auto MakeUsingSnippet = [](const FString& TurnText)
		{
			return FString::Printf(TEXT(R"(
				using {/Verse.org/SpatialMath}

				vrt_using<public> := class:
				    Turn<public>()<transacts>:rotation = %s
			)"), *TurnText);
		};
	TOptional<FString> Spelled;
	{
		const FVerseCodeModelTestScope Scope(MakeUsingSnippet(TEXT("IdentityRotation()")));
		if (!Scope.ReportCompiled(*this))
		{
			return false;
		}
		Spelled = FVerseRotationText::SpellDegreesFunction(Scope.GetCodeModel(), FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vrt_using")));
		TestEqual(TEXT("A class whose file uses the module calls the function by its name"), Spelled.Get(FString()), FString(TEXT("MakeRotationFromYawPitchRollDegrees")));
	}
	if (Spelled.IsSet())
	{
		FVerseRotationAngles Angles;
		Angles.YawDegrees = 90.0;
		const FString Written = FVerseRotationText::Write(Angles, *Spelled);
		const FVerseCodeModelTestScope WrittenScope(MakeUsingSnippet(Written));
		TestTrue(FString::Printf(TEXT("and what is written through that name compiles in the class (%s)"), *Written), WrittenScope.ReportCompiled(*this));
	}

	// The module is in the program, yet `(/Verse.org/SpatialMath:)` does not reach it from a file with no `using` for it.
	const FVerseCodeModelTestScope Scope = FVerseCodeModelTestScope::MakeWithNativePaths(TEXT(R"(
		vrt_bare<public> := class:
		    Count<public>:int = 0
	)"), { TEXT("/Verse.org/SpatialMath") });
	if (!Scope.ReportCompiled(*this))
	{
		return false;
	}
	const TOptional<FString> Unreached = FVerseRotationText::SpellDegreesFunction(Scope.GetCodeModel(), FVerseCodeModelTestScope::MakeTestVersePath(TEXT("vrt_bare")));
	TestFalse(FString::Printf(TEXT("A class whose file does not use the module has no spelling of the function (%s)"), *Unreached.Get(TEXT("<unset>"))), Unreached.IsSet());
	return true;
}

#endif // WITH_AUTOMATION_TESTS
