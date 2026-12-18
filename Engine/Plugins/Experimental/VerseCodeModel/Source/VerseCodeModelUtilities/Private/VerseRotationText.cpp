// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseRotationText.h"

#include "Api/VerseCodeModelText.h"
#include "Containers/Array.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/Char.h"
#include "Misc/CString.h"
#include "Nodes/VerseCodeModelExpression.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"

namespace UE::VerseRotationText::Private
{
	static const TCHAR* const SpatialMathVersePathText = TEXT("/Verse.org/SpatialMath");
	static const TCHAR* const RotationTypeName = TEXT("rotation");
	static const TCHAR* const IdentityFunctionName = TEXT("IdentityRotation");
	static const TCHAR* const DegreesFunctionName = TEXT("MakeRotationFromYawPitchRollDegrees");
	static const TCHAR* const RadiansFunctionName = TEXT("MakeRotationFromYawPitchRollRadians");

	static int32 SkipDigits(FStringView Text, int32 Index)
	{
		while (Index < Text.Len() && FChar::IsDigit(Text[Index]))
		{
			++Index;
		}
		return Index;
	}

	/** A Verse number literal, signed or not: `12`, `-0.5`, `1.0e-3`. */
	static TOptional<double> ReadNumber(const FString& Text)
	{
		const FString Trimmed = Text.TrimStartAndEnd();
		int32 Index = Trimmed.StartsWith(TEXT("-")) || Trimmed.StartsWith(TEXT("+")) ? 1 : 0;

		const int32 WholeEnd = SkipDigits(Trimmed, Index);
		if (WholeEnd == Index)
		{
			return {};
		}
		Index = WholeEnd;

		if (Index < Trimmed.Len() && Trimmed[Index] == TEXT('.'))
		{
			const int32 FractionEnd = SkipDigits(Trimmed, Index + 1);
			if (FractionEnd == Index + 1)
			{
				return {};
			}
			Index = FractionEnd;
		}

		if (Index < Trimmed.Len() && (Trimmed[Index] == TEXT('e') || Trimmed[Index] == TEXT('E')))
		{
			int32 ExponentStart = Index + 1;
			if (ExponentStart < Trimmed.Len() && (Trimmed[ExponentStart] == TEXT('-') || Trimmed[ExponentStart] == TEXT('+')))
			{
				++ExponentStart;
			}
			const int32 ExponentEnd = SkipDigits(Trimmed, ExponentStart);
			if (ExponentEnd == ExponentStart)
			{
				return {};
			}
			Index = ExponentEnd;
		}

		return Index == Trimmed.Len() ? TOptional<double>(FCString::Atod(*Trimmed)) : TOptional<double>();
	}

	/** Whether a spelled name is Name, bare or qualified: `rotation`, `SpatialMath.rotation`, `(/Verse.org/SpatialMath:)rotation`. */
	static bool IsSpelledName(const FString& Spelled, const TCHAR* Name)
	{
		const FString Trimmed = Spelled.TrimStartAndEnd();
		return Trimmed.Equals(Name, ESearchCase::CaseSensitive)
			|| Trimmed.EndsWith(FString(TEXT(".")) + Name, ESearchCase::CaseSensitive)
			|| Trimmed.EndsWith(FString(TEXT(":)")) + Name, ESearchCase::CaseSensitive);
	}
}

TOptional<FVerseRotationAngles> FVerseRotationText::Read(FStringView Text)
{
	using namespace UE::VerseRotationText::Private;

	// Only text that may be a rotation is parsed: the parser logs every text it refuses.
	const FString Trimmed = FString(Text).TrimStartAndEnd();
	const bool bMayBeRotation = Trimmed.Contains(RotationTypeName, ESearchCase::CaseSensitive)
		|| Trimmed.Contains(TEXT("Rotation"), ESearchCase::CaseSensitive);
	const TSharedPtr<FVerseCodeModelExpr> Parsed = bMayBeRotation ? FVerseCodeModelExpr::ParseExprText(Trimmed) : nullptr;

	if (const FVerseCodeModelArchetypeExpr* Archetype = CastNode<FVerseCodeModelArchetypeExpr>(Parsed.Get()))
	{
		const bool bIsEmptyRotation = IsSpelledName(Archetype->GetTypeText(), RotationTypeName) && Archetype->GetArgumentNum() == 0;
		return bIsEmptyRotation ? TOptional<FVerseRotationAngles>(FVerseRotationAngles()) : TOptional<FVerseRotationAngles>();
	}

	const FVerseCodeModelInvocationExpr* Invocation = CastNode<FVerseCodeModelInvocationExpr>(Parsed.Get());
	const TSharedPtr<const FVerseCodeModelExpr> Callee = Invocation ? Invocation->GetCallee().Pin() : nullptr;
	if (Invocation == nullptr || !CastNode<FVerseCodeModelIdentifierExpr>(Callee.Get()))
	{
		return {};
	}

	const FString CalleeText = Callee->ToVerseText();
	const TArray<TWeakPtr<const FVerseCodeModelExpr>> Arguments = Invocation->GetArguments();
	if (IsSpelledName(CalleeText, IdentityFunctionName))
	{
		return Arguments.IsEmpty() ? TOptional<FVerseRotationAngles>(FVerseRotationAngles()) : TOptional<FVerseRotationAngles>();
	}

	const bool bInDegrees = IsSpelledName(CalleeText, DegreesFunctionName);
	if ((!bInDegrees && !IsSpelledName(CalleeText, RadiansFunctionName)) || Arguments.Num() != 3)
	{
		return {};
	}

	double Angles[3];
	for (int32 Index = 0; Index < 3; ++Index)
	{
		const TSharedPtr<const FVerseCodeModelExpr> Argument = Arguments[Index].Pin();
		const TOptional<double> Angle = Argument ? ReadNumber(Argument->ToVerseText()) : TOptional<double>();
		if (!Angle.IsSet())
		{
			return {};
		}
		Angles[Index] = bInDegrees ? *Angle : FMath::RadiansToDegrees(*Angle);
	}

	FVerseRotationAngles Result;
	Result.YawDegrees = Angles[0];
	Result.PitchDegrees = Angles[1];
	Result.RollDegrees = Angles[2];
	Result.Unit = bInDegrees ? EVerseRotationAngleUnit::Degrees : EVerseRotationAngleUnit::Radians;
	Result.FunctionText = CalleeText;
	return Result;
}

TOptional<FString> FVerseRotationText::SpellDegreesFunction(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath)
{
	using namespace UE::VerseRotationText::Private;

	const UE::Core::FVersePath FunctionVersePath = MakeChildVersePath(MakeVersePath(SpatialMathVersePathText), DegreesFunctionName);
	return CodeModel.Text().SpellReference(FunctionVersePath, ClassVersePath);
}

FString FVerseRotationText::Write(const FVerseRotationAngles& Angles, FStringView DegreesFunctionText)
{
	const bool bKeepsCall = !Angles.FunctionText.IsEmpty();
	const bool bInRadians = bKeepsCall && Angles.Unit == EVerseRotationAngleUnit::Radians;
	const auto WriteAngle = [bInRadians](double Degrees)
		{
			return FString::SanitizeFloat(bInRadians ? FMath::DegreesToRadians(Degrees) : Degrees);
		};
	return FString::Printf(TEXT("%s(%s, %s, %s)"),
		bKeepsCall ? *Angles.FunctionText : *FString(DegreesFunctionText),
		*WriteAngle(Angles.YawDegrees), *WriteAngle(Angles.PitchDegrees), *WriteAngle(Angles.RollDegrees));
}
