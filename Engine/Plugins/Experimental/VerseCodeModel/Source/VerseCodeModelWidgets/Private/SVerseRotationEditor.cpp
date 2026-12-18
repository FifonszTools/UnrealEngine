// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseRotationEditor.h"

#include "Math/IntVector.h"
#include "Widgets/Input/SRotatorInputBox.h"

#define LOCTEXT_NAMESPACE "SVerseRotationEditor"

void SVerseRotationEditor::Construct(const FArguments& InArgs)
{
	Angles = InArgs._Angles;
	OnChanged = InArgs._OnChanged;
	OnCommitted = InArgs._OnCommitted;
	OnEndedWithoutCommit = InArgs._OnEndedWithoutCommit;

	// The rotator box orders roll, pitch, yaw as Unreal's X, Y, Z; the swizzle shows them in the order Verse takes them.
	ChildSlot
	[
		SNew(SNumericRotatorInputBox<double>)
		.Swizzle(FIntVector4(2, 1, 0, 3))
		.bColorAxisLabels(true)
		.YawDisplayName(LOCTEXT("Yaw", "Yaw in degrees"))
		.PitchDisplayName(LOCTEXT("Pitch", "Pitch in degrees"))
		.RollDisplayName(LOCTEXT("Roll", "Roll in degrees"))
		.Yaw(this, &SVerseRotationEditor::GetShownAngle, EAxis::Yaw)
		.Pitch(this, &SVerseRotationEditor::GetShownAngle, EAxis::Pitch)
		.Roll(this, &SVerseRotationEditor::GetShownAngle, EAxis::Roll)
		.OnYawChanged(this, &SVerseRotationEditor::HandleChanged, EAxis::Yaw)
		.OnPitchChanged(this, &SVerseRotationEditor::HandleChanged, EAxis::Pitch)
		.OnRollChanged(this, &SVerseRotationEditor::HandleChanged, EAxis::Roll)
		.OnYawCommitted(this, &SVerseRotationEditor::HandleCommitted, EAxis::Yaw)
		.OnPitchCommitted(this, &SVerseRotationEditor::HandleCommitted, EAxis::Pitch)
		.OnRollCommitted(this, &SVerseRotationEditor::HandleCommitted, EAxis::Roll)
	];
}

FVerseRotationAngles SVerseRotationEditor::WithAngle(EAxis Axis, double Degrees) const
{
	FVerseRotationAngles Result = Changed.Get(Angles.Get());
	(Axis == EAxis::Yaw ? Result.YawDegrees : Axis == EAxis::Pitch ? Result.PitchDegrees : Result.RollDegrees) = Degrees;
	return Result;
}

TOptional<double> SVerseRotationEditor::GetShownAngle(EAxis Axis) const
{
	const FVerseRotationAngles Shown = Changed.Get(Angles.Get());
	return Axis == EAxis::Yaw ? Shown.YawDegrees : Axis == EAxis::Pitch ? Shown.PitchDegrees : Shown.RollDegrees;
}

void SVerseRotationEditor::HandleChanged(double Degrees, EAxis Axis)
{
	const bool bEchoesCommit = JustCommittedDegrees.IsSet() && *JustCommittedDegrees == Degrees && JustCommittedAxis == Axis;
	JustCommittedDegrees.Reset();
	if (bEchoesCommit)
	{
		return;
	}

	Changed = WithAngle(Axis, Degrees);
	OnChanged.ExecuteIfBound(*Changed);
}

void SVerseRotationEditor::HandleCommitted(double Degrees, ETextCommit::Type CommitType, EAxis Axis)
{
	Changed.Reset();
	JustCommittedDegrees = Degrees;
	JustCommittedAxis = Axis;
	const FVerseRotationAngles Committed = WithAngle(Axis, Degrees);
	const FVerseRotationAngles Shown = Angles.Get();
	const bool bIsChange = Committed.YawDegrees != Shown.YawDegrees || Committed.PitchDegrees != Shown.PitchDegrees || Committed.RollDegrees != Shown.RollDegrees;
	if (CommitType != ETextCommit::OnCleared && bIsChange)
	{
		OnCommitted.ExecuteIfBound(Committed);
	}
	else
	{
		OnEndedWithoutCommit.ExecuteIfBound();
	}
}

#undef LOCTEXT_NAMESPACE
