// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Layout/Children.h"
#include "SVerseRotationEditor.h"
#include "Templates/SharedPointer.h"
#include "VerseRotationText.h"
#include "Widgets/Input/SSpinBox.h"

// Named rather than anonymous: a unity build merges the test files, so a helper named the same in two of them is a redefinition.
namespace VerseRotationEditorTestsPrivate
{

/** The spin boxes under Widget in the order they are laid out. SNew names a spin box made in a template by the template's parameter, so the type is matched by its start. */
void GatherSpinBoxes(const TSharedRef<SWidget>& Widget, TArray<TSharedRef<SSpinBox<double>>>& OutSpinBoxes)
{
	if (Widget->GetTypeAsString().StartsWith(TEXT("SSpinBox"), ESearchCase::CaseSensitive))
	{
		OutSpinBoxes.Add(StaticCastSharedRef<SSpinBox<double>>(Widget));
		return;
	}
	FChildren* Children = Widget->GetChildren();
	for (int32 Index = 0; Children && Index < Children->Num(); ++Index)
	{
		GatherSpinBoxes(Children->GetChildAt(Index), OutSpinBoxes);
	}
}

FString Describe(const FVerseRotationAngles& Angles)
{
	return FString::Printf(TEXT("%g %g %g %s"), Angles.YawDegrees, Angles.PitchDegrees, Angles.RollDegrees, *Angles.FunctionText);
}

}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseRotationEditorTest, "System.VerseCodeModelWidgets.RotationEditor", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVerseRotationEditorTest::RunTest(const FString& Parameters)
{
	using namespace VerseRotationEditorTestsPrivate;

	const TOptional<FVerseRotationAngles> Angles = FVerseRotationText::Read(TEXT("Rotations.MakeRotationFromYawPitchRollRadians(0.0, 0.5, 0.0)"));
	if (!TestTrue(TEXT("The rotation is read"), Angles.IsSet()))
	{
		return false;
	}

	// What the editor tells its caller, in order: `changed`, `committed` with the angles, and `ended`.
	FString Told;
	TOptional<FVerseRotationAngles> LastCommitted;
	const TSharedRef<SVerseRotationEditor> Editor = SNew(SVerseRotationEditor)
		.Angles(*Angles)
		.OnChanged_Lambda([&Told](const FVerseRotationAngles& Changed)
			{
				Told += TEXT("changed ") + Describe(Changed) + TEXT("; ");
			})
		.OnCommitted_Lambda([&Told, &LastCommitted](const FVerseRotationAngles& Committed)
			{
				Told += TEXT("committed ") + Describe(Committed) + TEXT("; ");
				LastCommitted = Committed;
			})
		.OnEndedWithoutCommit_Lambda([&Told]()
			{
				Told += TEXT("ended; ");
			});

	TArray<TSharedRef<SSpinBox<double>>> SpinBoxes;
	GatherSpinBoxes(Editor, SpinBoxes);
	if (!TestEqual(TEXT("There is a box per angle"), SpinBoxes.Num(), 3))
	{
		return false;
	}
	TestEqual(TEXT("The first box is the yaw"), SpinBoxes[0]->GetValue(), 0.0);
	TestTrue(FString::Printf(TEXT("The second box is the pitch, in degrees (%g)"), SpinBoxes[1]->GetValue()), FMath::IsNearlyEqual(SpinBoxes[1]->GetValue(), FMath::RadiansToDegrees(0.5), 1.0e-6));
	TestEqual(TEXT("The third box is the roll"), SpinBoxes[2]->GetValue(), 0.0);

	// A spin box's value set from code is a step of a drag, or with a commit its end; the box keeps that value from then on.
	SpinBoxes[0]->SetValue(30.0, /*bShouldCommit*/ false);
	TestEqual(TEXT("A drag of the yaw reports the angles with the yaw changed, the function kept"), Told,
		FString(TEXT("changed 30 28.6479 0 Rotations.MakeRotationFromYawPitchRollRadians; ")));

	Told.Reset();
	SpinBoxes[0]->SetValue(35.0, /*bShouldCommit*/ true);
	TestEqual(TEXT("The end of the drag commits the yaw once, and its echo as a change is not reported"), Told,
		FString(TEXT("committed 35 28.6479 0 Rotations.MakeRotationFromYawPitchRollRadians; ")));
	if (TestTrue(TEXT("The committed angles are given"), LastCommitted.IsSet()))
	{
		TestTrue(TEXT("in the unit the text used"), LastCommitted->Unit == EVerseRotationAngleUnit::Radians);
	}

	Told.Reset();
	SpinBoxes[2]->SetValue(0.0, /*bShouldCommit*/ true);
	TestEqual(TEXT("A commit of the value shown commits nothing and ends the edit"), Told, FString(TEXT("ended; ")));

	Told.Reset();
	SpinBoxes[2]->SetValue(-10.0, /*bShouldCommit*/ false);
	SpinBoxes[2]->SetValue(-12.0, /*bShouldCommit*/ false);
	TestEqual(TEXT("Each step of a drag of the roll is reported, the yaw as given since nothing read the commit back"), Told,
		FString(TEXT("changed 0 28.6479 -10 Rotations.MakeRotationFromYawPitchRollRadians; changed 0 28.6479 -12 Rotations.MakeRotationFromYawPitchRollRadians; ")));
	return true;
}

#endif // WITH_AUTOMATION_TESTS
