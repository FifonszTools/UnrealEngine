// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Misc/AssertionMacros.h"
#include "NavDrivablePathArcPath.h"
#include "NavDrivablePathTypes.h"

#define UE_API NAVDRIVABLEPATH_API

namespace UE::NavDrivablePath
{
	/**
	 * The six forward-only Dubins words between two planar states, after Shkel and Lumelsky (2001). The solvers fail
	 * when no word exists at the radius instead of shrinking it. Nothing here allocates on its own; FindFirstWordInside
	 * and SolveShortestPathInside allocate only where FreeSpaceType::IsArcPathInside does.
	 */
	namespace Dubins
	{
		/**
		 * Word letters follow the Dubins literature: L increases the heading angle, R decreases it, S is straight.
		 * In world space (Z up) an increasing heading angle is a right turn, so L maps to EArcPathPrimitive::TurnRight.
		 */
		enum class EWord : uint8
		{
			LSL,
			RSR,
			LSR,
			RSL,
			RLR,
			LRL,
		};

		constexpr int32 MaxWords = 6;

		constexpr int32 PrimitivesPerWord = 3;

		/** Holds one word with its primitive lengths in radius units. */
		struct FNormalizedWord
		{
			EWord Word = EWord::LSL;
			double LengthsInRadii[PrimitivesPerWord] = { 0., 0., 0. };

			/**
			 * Each primitive length scaled, summed in primitive order, as the built path's GetLength() does: equal bit for bit under
			 * /fp:precise, within an ulp under /fp:fast, which may fuse the products.
			 */
			double GetLength(const double Radius) const
			{
				return LengthsInRadii[0] * Radius + LengthsInRadii[1] * Radius + LengthsInRadii[2] * Radius;
			}
		};

		/**
		 * The words that exist between a pair at a radius, shortest first, held as lengths, since a path is three
		 * primitives and a caller builds only the words it tests or returns.
		 */
		struct FWordSet
		{
			/** Normalizes the pair and solves the six words without building a path; NumWords() is 0 when none exists. InRadius must be positive. */
			UE_API FWordSet(const FDirectedLocation2D& InFrom, const FDirectedLocation2D& InTo, double InRadius);

			int32 NumWords() const
			{
				return Num;
			}

			/** Length of word Index in world units: the built path's GetLength(), with FNormalizedWord::GetLength's rounding condition. */
			double GetLength(const int32 Index) const
			{
				checkSlow(Index >= 0 && Index < Num);
				return Words[Index].GetLength(Radius);
			}

			/**
			 * Replaces OutPath with word Index, PrimitivesPerWord primitives at Radius from From to To. An Index at or above NumWords() logs
			 * a warning and leaves OutPath empty.
			 */
			UE_API void BuildPath(int32 Index, FArcPath& OutPath) const;

			/**
			 * Signed heading change of word Index in radians, positive where the heading increases (L): a right turn in world space, as the built
			 * path's EArcPathPrimitive::TurnRight and TStationLatticePlanner::GetLoopWordTurn count it.
			 */
			UE_API double GetNetTurn(int32 Index) const;

			/** Sweep of word Index's largest arc, in radians. */
			UE_API double GetLargestArcTurn(int32 Index) const;

			/** False when word Index turns past either of Limits: net, or in any one arc. */
			UE_API bool IsWithinTurnLimits(int32 Index, const FWordTurnLimits& Limits) const;

			const FDirectedLocation2D& GetFrom() const
			{
				return From;
			}

			const FDirectedLocation2D& GetTo() const
			{
				return To;
			}

			double GetRadius() const
			{
				return Radius;
			}

			/** The least heading change from From to To, from 0 to pi radians: what a word's net turn is measured against. */
			UE_API double GetLeastTurn() const;

		private:
			FNormalizedWord Words[MaxWords];
			int32 Num = 0;
			FDirectedLocation2D From;
			FDirectedLocation2D To;
			double Radius = 0.;
		};

		/**
		 * Builds the words in order into OutPath until FreeSpace.IsArcPathInside accepts one, skipping a word past TurnLimits; false when none
		 * does, OutPath then scratch.
		 */
		template <typename FreeSpaceType>
		bool FindFirstWordInside(const FWordSet& Words, const FreeSpaceType& FreeSpace, FArcPath& OutPath, const FWordTurnLimits& TurnLimits = FWordTurnLimits())
		{
			const bool bBounded = TurnLimits.IsBounded();
			for (int32 Index = 0; Index < Words.NumWords(); ++Index)
			{
				if (bBounded && !Words.IsWithinTurnLimits(Index, TurnLimits))
				{
					continue;
				}

				Words.BuildPath(Index, OutPath);
				if (FreeSpace.IsArcPathInside(OutPath))
				{
					return true;
				}
			}

			return false;
		}

		/**
		 * Shortest word within TurnLimits that FreeSpace.IsArcPathInside accepts, words tried shortest first; false when none does, OutPath then
		 * scratch.
		 */
		template <typename FreeSpaceType>
		bool SolveShortestPathInside(const FDirectedLocation2D& From
			, const FDirectedLocation2D& To
			, const double Radius
			, const FreeSpaceType& FreeSpace
			, FArcPath& OutPath
			, const FWordTurnLimits& TurnLimits = FWordTurnLimits())
		{
			return FindFirstWordInside(FWordSet(From, To, Radius), FreeSpace, OutPath, TurnLimits);
		}
	}
}

#undef UE_API
