// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Math/Rotator.h"
#include "Misc/Optional.h"

#define UE_API VERSECODEMODELUTILITIES_API

class FVerseCodeModel;

/** The unit of the angles a `/Verse.org/SpatialMath` rotation function takes. */
enum class EVerseRotationAngleUnit : uint8
{
	Degrees,
	Radians
};

/** A `rotation` as its Verse text gives it: yaw, pitch and roll, and how the text spells them, so a change keeps it. */
struct FVerseRotationAngles
{
	double YawDegrees = 0.0;

	double PitchDegrees = 0.0;

	double RollDegrees = 0.0;

	/** The unit the text's function takes its angles in, which a written change keeps; Degrees for a text with no such call. */
	EVerseRotationAngleUnit Unit = EVerseRotationAngleUnit::Degrees;

	/**
	 * The function the text calls as it spells it, qualified or not, which a written change keeps: empty for
	 * `rotation{}` and `IdentityRotation()`.
	 */
	FString FunctionText;

	/** The same rotation as Unreal's rotator: Verse's yaw, pitch and roll are Unreal's own. */
	FRotator ToRotator() const { return FRotator(PitchDegrees, YawDegrees, RollDegrees); }
};

/**
 * Reads and writes the Verse text of a `rotation` as three angles, for an editor that changes the angles without a
 * build or any program execution. Only literal angles are read: a rotation the text computes otherwise is left to its text.
 */
class FVerseRotationText
{
public:
	/**
	 * The angles of `rotation{}` and `IdentityRotation()`, which are zero, and of `MakeRotationFromYawPitchRollDegrees`
	 * or `MakeRotationFromYawPitchRollRadians` called with three number literals, the function qualified or not. Unset
	 * for any other text, an angle that is a name or an expression included.
	 */
	UE_API static TOptional<FVerseRotationAngles> Read(FStringView Text);

	/**
	 * How code in the class at ClassVersePath spells `MakeRotationFromYawPitchRollDegrees`, as
	 * FVerseCodeModelText::SpellReference gives it. Unset where no name in the class's scope reaches it, as in a file with
	 * no `using` for `/Verse.org/SpatialMath`: the compiler does not resolve the module's path as a qualifier there either.
	 */
	UE_API static TOptional<FString> SpellDegreesFunction(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath);

	/**
	 * The text of a call that gives Angles: through Angles.FunctionText in Angles.Unit when the text it was read from
	 * had a call, and through DegreesFunctionText, as SpellDegreesFunction gives it, otherwise.
	 */
	UE_API static FString Write(const FVerseRotationAngles& Angles, FStringView DegreesFunctionText);
};

#undef UE_API
