// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NavDrivablePathDubins.h"
#include "Math/UnrealMathUtility.h"
#include "NavDrivablePathModule.h"
#include "NavDrivablePathPlanarGeometry.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

namespace UE::NavDrivablePath::Dubins
{
	namespace
	{
		constexpr EArcPathPrimitive Left = EArcPathPrimitive::TurnRight;
		constexpr EArcPathPrimitive Right = EArcPathPrimitive::TurnLeft;
		constexpr EArcPathPrimitive Straight = EArcPathPrimitive::Straight;

		/** Rows follow EWord. */
		constexpr EArcPathPrimitive WordPrimitives[MaxWords][PrimitivesPerWord] =
		{
			{ Left, Straight, Left },
			{ Right, Straight, Right },
			{ Left, Straight, Right },
			{ Right, Straight, Left },
			{ Right, Left, Right },
			{ Left, Right, Left },
		};

		/** Holds the pair normalized to unit radius: Chord is the chord length, Alpha and Beta the headings relative to the chord. */
		struct FNormalizedPair
		{
			double Chord = 0.;
			double Alpha = 0.;
			double Beta = 0.;
			double SinAlpha = 0.;
			double SinBeta = 0.;
			double CosAlpha = 0.;
			double CosBeta = 0.;
			double CosAlphaMinusBeta = 0.;
			/**
			 * Direction from the From L circle's center to the To L circle's center, relative to the chord: the LSL straight runs
			 * along it and the LRL first arc ends Second / 2 past it.
			 */
			double CenterLineAngleLL = 0.;
			/** The R circles' center line, which the RSR straight runs along and the RLR first arc ends Second / 2 past. */
			double CenterLineAngleRR = 0.;
		};

		FNormalizedPair Normalize(const FDirectedLocation2D& From, const FDirectedLocation2D& To, const double Radius)
		{
			const FVector2D Chord = To.Location - From.Location;
			const double ChordLength = Chord.Size();
			// A zero chord takes the X axis as its direction, so its angle is 0.
			const FVector2D ChordDirection = ChordLength > 0. ? Chord / ChordLength : FVector2D(1., 0.);
			const double ChordAngle = Planar::WrapToTwoPi(FMath::Atan2(ChordDirection.Y, ChordDirection.X));
			const FVector2D& FromDirection = From.GetDirection();
			const FVector2D& ToDirection = To.GetDirection();
			FNormalizedPair Pair;
			Pair.Chord = ChordLength / Radius;
			Pair.Alpha = Planar::WrapToTwoPi(From.GetHeadingInRadians() - ChordAngle);
			Pair.Beta = Planar::WrapToTwoPi(To.GetHeadingInRadians() - ChordAngle);
			// The sine and cosine of a heading relative to the chord are the cross and dot products of the chord's and the state's unit directions.
			Pair.SinAlpha = ChordDirection.X * FromDirection.Y - ChordDirection.Y * FromDirection.X;
			Pair.CosAlpha = ChordDirection.X * FromDirection.X + ChordDirection.Y * FromDirection.Y;
			Pair.SinBeta = ChordDirection.X * ToDirection.Y - ChordDirection.Y * ToDirection.X;
			Pair.CosBeta = ChordDirection.X * ToDirection.X + ChordDirection.Y * ToDirection.Y;
			Pair.CosAlphaMinusBeta = Pair.CosAlpha * Pair.CosBeta + Pair.SinAlpha * Pair.SinBeta;
			Pair.CenterLineAngleLL = FMath::Atan2(Pair.CosBeta - Pair.CosAlpha, Pair.Chord + Pair.SinAlpha - Pair.SinBeta);
			Pair.CenterLineAngleRR = FMath::Atan2(Pair.CosAlpha - Pair.CosBeta, Pair.Chord - Pair.SinAlpha + Pair.SinBeta);
			return Pair;
		}

		/** False when the word does not exist for the pair. */
		bool SolveWord(const EWord Word, const FNormalizedPair& Pair, FNormalizedWord& OutWord)
		{
			using namespace UE::NavDrivablePath::Planar;
			OutWord.Word = Word;
			double& First = OutWord.LengthsInRadii[0];
			double& Second = OutWord.LengthsInRadii[1];
			double& Third = OutWord.LengthsInRadii[2];
			// An exactly tangent configuration rounds a squared straight length or a cosine just past its bound; that is still the word.
			constexpr double ExistenceEpsilon = 1e-12;
			switch (Word)
			{
			case EWord::LSL:
			{
				const double MiddleSquared = 2. + Pair.Chord * Pair.Chord - 2. * Pair.CosAlphaMinusBeta
					+ 2. * Pair.Chord * (Pair.SinAlpha - Pair.SinBeta);
				if (MiddleSquared < -ExistenceEpsilon)
				{
					return false;
				}

				First = WrapToTwoPi(Pair.CenterLineAngleLL - Pair.Alpha);
				Second = FMath::Sqrt(FMath::Max(MiddleSquared, 0.));
				Third = WrapToTwoPi(Pair.Beta - Pair.CenterLineAngleLL);
				return true;
			}
			case EWord::RSR:
			{
				const double MiddleSquared = 2. + Pair.Chord * Pair.Chord - 2. * Pair.CosAlphaMinusBeta
					+ 2. * Pair.Chord * (Pair.SinBeta - Pair.SinAlpha);
				if (MiddleSquared < -ExistenceEpsilon)
				{
					return false;
				}

				First = WrapToTwoPi(Pair.Alpha - Pair.CenterLineAngleRR);
				Second = FMath::Sqrt(FMath::Max(MiddleSquared, 0.));
				Third = WrapToTwoPi(Pair.CenterLineAngleRR - Pair.Beta);
				return true;
			}
			case EWord::LSR:
			{
				const double MiddleSquared = -2. + Pair.Chord * Pair.Chord + 2. * Pair.CosAlphaMinusBeta
					+ 2. * Pair.Chord * (Pair.SinAlpha + Pair.SinBeta);
				if (MiddleSquared < -ExistenceEpsilon)
				{
					return false;
				}

				Second = FMath::Sqrt(FMath::Max(MiddleSquared, 0.));
				const double Angle = FMath::Atan2(-Pair.CosAlpha - Pair.CosBeta, Pair.Chord + Pair.SinAlpha + Pair.SinBeta)
					- FMath::Atan2(-2., Second);
				First = WrapToTwoPi(Angle - Pair.Alpha);
				Third = WrapToTwoPi(Angle - Pair.Beta);
				return true;
			}
			case EWord::RSL:
			{
				const double MiddleSquared = Pair.Chord * Pair.Chord - 2. + 2. * Pair.CosAlphaMinusBeta
					- 2. * Pair.Chord * (Pair.SinAlpha + Pair.SinBeta);
				if (MiddleSquared < -ExistenceEpsilon)
				{
					return false;
				}

				Second = FMath::Sqrt(FMath::Max(MiddleSquared, 0.));
				const double Angle = FMath::Atan2(Pair.CosAlpha + Pair.CosBeta, Pair.Chord - Pair.SinAlpha - Pair.SinBeta) - FMath::Atan2(2., Second);
				First = WrapToTwoPi(Pair.Alpha - Angle);
				Third = WrapToTwoPi(Pair.Beta - Angle);
				return true;
			}
			case EWord::RLR:
			{
				const double CosMiddle = (6. - Pair.Chord * Pair.Chord + 2. * Pair.CosAlphaMinusBeta
					+ 2. * Pair.Chord * (Pair.SinAlpha - Pair.SinBeta)) / 8.;
				if (FMath::Abs(CosMiddle) > 1. + ExistenceEpsilon)
				{
					return false;
				}

				Second = WrapToTwoPi(UE_DOUBLE_TWO_PI - FMath::Acos(FMath::Clamp(CosMiddle, -1., 1.)));
				First = WrapToTwoPi(Pair.Alpha - Pair.CenterLineAngleRR + Second / 2.);
				Third = WrapToTwoPi(Pair.Alpha - Pair.Beta - First + Second);
				return true;
			}
			case EWord::LRL:
			{
				const double CosMiddle = (6. - Pair.Chord * Pair.Chord + 2. * Pair.CosAlphaMinusBeta
					+ 2. * Pair.Chord * (Pair.SinBeta - Pair.SinAlpha)) / 8.;
				if (FMath::Abs(CosMiddle) > 1. + ExistenceEpsilon)
				{
					return false;
				}

				Second = WrapToTwoPi(UE_DOUBLE_TWO_PI - FMath::Acos(FMath::Clamp(CosMiddle, -1., 1.)));
				First = WrapToTwoPi(Pair.CenterLineAngleLL - Pair.Alpha + Second / 2.);
				Third = WrapToTwoPi(Pair.Beta - Pair.Alpha - First + Second);
				return true;
			}
			default:
				return false;
			}
		}
	}

	FWordSet::FWordSet(const FDirectedLocation2D& InFrom, const FDirectedLocation2D& InTo, const double InRadius)
		: From(InFrom)
		, To(InTo)
		, Radius(InRadius)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(NavDrivablePath::DubinsWordSet);
		const FNormalizedPair Pair = Normalize(From, To, Radius);
		// Insertion sort keeps the words ordered by length; equal lengths keep the EWord order.
		for (int32 WordIndex = 0; WordIndex < MaxWords; ++WordIndex)
		{
			FNormalizedWord Word;
			if (!SolveWord(static_cast<EWord>(WordIndex), Pair, Word))
			{
				continue;
			}

			const double Length = Word.GetLength(Radius);
			int32 InsertAt = Num;
			while (InsertAt > 0 && Words[InsertAt - 1].GetLength(Radius) > Length)
			{
				Words[InsertAt] = Words[InsertAt - 1];
				--InsertAt;
			}

			Words[InsertAt] = Word;
			++Num;
		}
	}

	void FWordSet::BuildPath(const int32 Index, FArcPath& OutPath) const
	{
		if (Index < 0 || Index >= Num)
		{
			UE_LOGF(LogNavDrivablePath, Warning, "FWordSet::BuildPath asked for word %d of %d; the path is left empty.", Index, Num);
			OutPath = FArcPath();
			return;
		}

		const FNormalizedWord& Word = Words[Index];
		OutPath.Start = From;
		OutPath.Primitives.Reset();
		const int32 WordIndex = static_cast<int32>(Word.Word);
		for (int32 Primitive = 0; Primitive < PrimitivesPerWord; ++Primitive)
		{
			FArcPath::FPrimitive& Added = OutPath.Primitives.AddDefaulted_GetRef();
			Added.Type = WordPrimitives[WordIndex][Primitive];
			Added.Length = Word.LengthsInRadii[Primitive] * Radius;
			Added.Radius = Added.Type == Straight ? 0. : Radius;
		}
	}

	double FWordSet::GetNetTurn(const int32 Index) const
	{
		checkSlow(Index >= 0 && Index < Num);
		const FNormalizedWord& Word = Words[Index];
		const int32 WordIndex = static_cast<int32>(Word.Word);
		double NetTurn = 0.;
		for (int32 Primitive = 0; Primitive < PrimitivesPerWord; ++Primitive)
		{
			// At unit radius an arc's length is its angle.
			const EArcPathPrimitive Type = WordPrimitives[WordIndex][Primitive];
			NetTurn += Type == Left ? Word.LengthsInRadii[Primitive] : (Type == Right ? -Word.LengthsInRadii[Primitive] : 0.);
		}

		return NetTurn;
	}

	double FWordSet::GetLargestArcTurn(const int32 Index) const
	{
		checkSlow(Index >= 0 && Index < Num);
		const FNormalizedWord& Word = Words[Index];
		const int32 WordIndex = static_cast<int32>(Word.Word);
		double LargestArcTurn = 0.;
		for (int32 Primitive = 0; Primitive < PrimitivesPerWord; ++Primitive)
		{
			if (WordPrimitives[WordIndex][Primitive] != Straight)
			{
				LargestArcTurn = FMath::Max(LargestArcTurn, Word.LengthsInRadii[Primitive]);
			}
		}

		return LargestArcTurn;
	}

	bool FWordSet::IsWithinTurnLimits(const int32 Index, const FWordTurnLimits& Limits) const
	{
		return FMath::Abs(GetNetTurn(Index)) <= Limits.MaxNetTurn && GetLargestArcTurn(Index) <= Limits.MaxArcTurn;
	}

	double FWordSet::GetLeastTurn() const
	{
		return FMath::Abs(FMath::FindDeltaAngleRadians(From.GetHeadingInRadians(), To.GetHeadingInRadians()));
	}
}
