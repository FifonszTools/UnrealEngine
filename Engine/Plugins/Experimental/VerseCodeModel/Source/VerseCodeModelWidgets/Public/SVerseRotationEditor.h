// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "Misc/Attribute.h"
#include "Types/SlateEnums.h"
#include "VerseRotationText.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

DECLARE_DELEGATE_OneParam(FOnVerseRotationAngles, const FVerseRotationAngles& /*Angles*/);

/**
 * Yaw, pitch and roll of a Verse `rotation`, in degrees and in the order Verse takes them, each typed or dragged.
 *
 * The angles are edited as the text gave them, never through a quaternion, so what is written back is what was
 * typed. Every change it reports keeps the unit and function of the angles it was given: FVerseRotationText::Write
 * turns one into text. A change can be shown ahead of its commit: OnChanged says which, and OnEndedWithoutCommit says
 * to give it up.
 */
class VERSECODEMODELWIDGETS_API SVerseRotationEditor : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseRotationEditor) {}
		/** The rotation shown, as FVerseRotationText::Read gives it. */
		SLATE_ATTRIBUTE(FVerseRotationAngles, Angles)

		/** An angle changed while being dragged or typed, before any commit. */
		SLATE_EVENT(FOnVerseRotationAngles, OnChanged)

		/** An angle was committed with a value other than the one shown. */
		SLATE_EVENT(FOnVerseRotationAngles, OnCommitted)

		/** A drag or a typed edit ended with nothing to commit, as on the value shown or by Escape. */
		SLATE_EVENT(FSimpleDelegate, OnEndedWithoutCommit)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

private:
	enum class EAxis : uint8
	{
		Yaw,
		Pitch,
		Roll
	};

	/** The angles shown with one of them at Degrees. */
	FVerseRotationAngles WithAngle(EAxis Axis, double Degrees) const;

	TOptional<double> GetShownAngle(EAxis Axis) const;

	void HandleChanged(double Degrees, EAxis Axis);

	void HandleCommitted(double Degrees, ETextCommit::Type CommitType, EAxis Axis);

	TAttribute<FVerseRotationAngles> Angles;

	FOnVerseRotationAngles OnChanged;

	FOnVerseRotationAngles OnCommitted;

	FSimpleDelegate OnEndedWithoutCommit;

	/** The angles of a change not committed yet, shown in place of Angles so that a drag does not snap back each frame. */
	TOptional<FVerseRotationAngles> Changed;

	/** The angle last committed: the spin box reports it as changed right after the commit, which is no change. */
	TOptional<double> JustCommittedDegrees;

	EAxis JustCommittedAxis = EAxis::Yaw;
};
