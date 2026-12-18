// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * Records the particle states of a simulation run step by step and compares two recorded runs,
 * either by largest error or for bit equality.
 */

#pragma once

#include "HeadlessChaosTestUtility.h"
#include "Chaos/ParticleHandle.h"
#include "Chaos/PBDRigidsSOAs.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"

namespace ChaosTest
{
	using namespace Chaos;

	/** The first scalar that differs between two recorded runs, and how much of the compared range differs. */
	struct FSimDifference
	{
		int32 Frame = INDEX_NONE;
		int32 Particle = INDEX_NONE;
		const TCHAR* Component = TEXT("");
		FReal ValueA = 0;
		FReal ValueB = 0;
		int32 NumDifferentScalars = 0;
		int32 NumComparedScalars = 0;
		FReal MaxAbsDifference = 0;
		const TCHAR* MaxAbsDifferenceComponent = TEXT("");

		FString ToString() const
		{
			return FString::Printf(TEXT("first difference at frame %d, particle %d, %s: %.17g vs %.17g (delta %.3e); %d of %d scalars differ, largest delta %.3e in %s"),
				Frame, Particle, Component, ValueA, ValueB, ValueA - ValueB, NumDifferentScalars, NumComparedScalars, MaxAbsDifference, MaxAbsDifferenceComponent);
		}
	};

	//Helps compare multiple runs for determinism
	//Also helps comparing runs across different compilers and delta times
	class FSimComparisonHelper
	{
	public:

		void SaveFrame(const TParticleView<TPBDRigidParticles<FReal, 3>>& NonDisabledDyanmic)
		{
			FEntry Frame;
			Frame.X.Reserve(NonDisabledDyanmic.Num());
			Frame.R.Reserve(NonDisabledDyanmic.Num());
			Frame.V.Reserve(NonDisabledDyanmic.Num());
			Frame.W.Reserve(NonDisabledDyanmic.Num());

			for (const auto& Dynamic : NonDisabledDyanmic)
			{
				Frame.X.Add(Dynamic.GetX());
				Frame.R.Add(Dynamic.GetR());
				Frame.V.Add(Dynamic.GetV());
				Frame.W.Add(Dynamic.GetW());
			}
			History.Add(MoveTemp(Frame));
		}

		/** Records the physics thread state of the given rigid bodies in the given order, which a particle view does not keep stable across a rewind. */
		void SaveFrame(TConstArrayView<FSingleParticlePhysicsProxy*> RigidProxies)
		{
			FEntry Frame;
			Frame.X.Reserve(RigidProxies.Num());
			Frame.R.Reserve(RigidProxies.Num());
			Frame.V.Reserve(RigidProxies.Num());
			Frame.W.Reserve(RigidProxies.Num());

			for (const FSingleParticlePhysicsProxy* Proxy : RigidProxies)
			{
				const FPBDRigidParticleHandle* Rigid = Proxy->GetHandle_LowLevel()->CastToRigidParticle();
				check(Rigid != nullptr);
				Frame.X.Add(Rigid->GetX());
				Frame.R.Add(Rigid->GetR());
				Frame.V.Add(Rigid->GetV());
				Frame.W.Add(Rigid->GetW());
			}
			History.Add(MoveTemp(Frame));
		}

		int32 NumFrames() const
		{
			return History.Num();
		}

		static void ComputeMaxErrors(const FSimComparisonHelper& A, const FSimComparisonHelper& B, FReal& OutMaxLinearError,
			FReal& OutMaxAngularError, int32 HistoryMultiple = 1, const TArray<int32>* BMapping = nullptr)
		{
			ensure(B.History.Num() == (A.History.Num() * HistoryMultiple));

			FReal MaxLinearError2 = 0;
			FReal MaxAngularError2 = 0;

			for (int32 Idx = 0; Idx < A.History.Num(); ++Idx)
			{
				const int32 OtherIdx = Idx * HistoryMultiple + (HistoryMultiple - 1);
				const FEntry& Entry = A.History[Idx];
				const FEntry& OtherEntry = B.History[OtherIdx];

				FReal MaxLinearError, MaxAngularError;
				FEntry::CompareEntry(Entry, OtherEntry, MaxLinearError, MaxAngularError, BMapping);

				MaxLinearError2 = FMath::Max(MaxLinearError2, MaxLinearError * MaxLinearError);
				MaxAngularError2 = FMath::Max(MaxAngularError2, MaxAngularError * MaxAngularError);
			}

			OutMaxLinearError = FMath::Sqrt(MaxLinearError2);
			OutMaxAngularError = FMath::Sqrt(MaxAngularError2);
		}

		/** Compares X, R, V and W of NumFrames frames of A from AFirstFrame with those of B from BFirstFrame bit for bit; false when all are equal. Frame in OutDifference counts from the first compared frame. */
		[[nodiscard]] static bool FindFirstDifference(const FSimComparisonHelper& A, int32 AFirstFrame, const FSimComparisonHelper& B, int32 BFirstFrame, int32 NumFrames, FSimDifference& OutDifference)
		{
			OutDifference = FSimDifference();

			const bool bValidRange = NumFrames > 0 && AFirstFrame >= 0 && BFirstFrame >= 0
				&& AFirstFrame + NumFrames <= A.History.Num() && BFirstFrame + NumFrames <= B.History.Num();
			if (!bValidRange)
			{
				ADD_FAILURE() << "FindFirstDifference: " << NumFrames << " frames from " << AFirstFrame << " of " << A.History.Num() << " and from " << BFirstFrame << " of " << B.History.Num() << " is not a recorded range";
				return true;
			}

			for (int32 Frame = 0; Frame < NumFrames; ++Frame)
			{
				const FEntry& EntryA = A.History[AFirstFrame + Frame];
				const FEntry& EntryB = B.History[BFirstFrame + Frame];
				if (EntryA.X.Num() != EntryB.X.Num() || EntryA.X.Num() == 0)
				{
					ADD_FAILURE() << "FindFirstDifference: frame " << Frame << " holds " << EntryA.X.Num() << " and " << EntryB.X.Num() << " particles";
					return true;
				}

				for (int32 Particle = 0; Particle < EntryA.X.Num(); ++Particle)
				{
					FReal ScalarsA[FEntry::NumScalars];
					FReal ScalarsB[FEntry::NumScalars];
					EntryA.GetScalars(Particle, ScalarsA);
					EntryB.GetScalars(Particle, ScalarsB);

					for (int32 Scalar = 0; Scalar < FEntry::NumScalars; ++Scalar)
					{
						++OutDifference.NumComparedScalars;
						if (FMemory::Memcmp(&ScalarsA[Scalar], &ScalarsB[Scalar], sizeof(FReal)) == 0)
						{
							continue;
						}

						if (OutDifference.NumDifferentScalars == 0)
						{
							OutDifference.Frame = Frame;
							OutDifference.Particle = Particle;
							OutDifference.Component = FEntry::ScalarName(Scalar);
							OutDifference.ValueA = ScalarsA[Scalar];
							OutDifference.ValueB = ScalarsB[Scalar];
						}
						++OutDifference.NumDifferentScalars;

						const FReal AbsDifference = FMath::Abs(ScalarsA[Scalar] - ScalarsB[Scalar]);
						if (AbsDifference >= OutDifference.MaxAbsDifference)
						{
							OutDifference.MaxAbsDifference = AbsDifference;
							OutDifference.MaxAbsDifferenceComponent = FEntry::ScalarName(Scalar);
						}
					}
				}
			}

			return OutDifference.NumDifferentScalars > 0;
		}

	private:
		struct FEntry
		{
			TArray<FVec3> X;
			TArray<FRotation3> R;
			TArray<FVec3> V;
			TArray<FVec3> W;

			static constexpr int32 NumScalars = 13;

			static const TCHAR* ScalarName(int32 Scalar)
			{
				static const TCHAR* const Names[NumScalars] =
				{
					TEXT("X.x"), TEXT("X.y"), TEXT("X.z"),
					TEXT("R.x"), TEXT("R.y"), TEXT("R.z"), TEXT("R.w"),
					TEXT("V.x"), TEXT("V.y"), TEXT("V.z"),
					TEXT("W.x"), TEXT("W.y"), TEXT("W.z")
				};
				return Names[Scalar];
			}

			void GetScalars(int32 Idx, FReal OutScalars[NumScalars]) const
			{
				OutScalars[0] = X[Idx].X;
				OutScalars[1] = X[Idx].Y;
				OutScalars[2] = X[Idx].Z;
				OutScalars[3] = R[Idx].X;
				OutScalars[4] = R[Idx].Y;
				OutScalars[5] = R[Idx].Z;
				OutScalars[6] = R[Idx].W;
				OutScalars[7] = V[Idx].X;
				OutScalars[8] = V[Idx].Y;
				OutScalars[9] = V[Idx].Z;
				OutScalars[10] = W[Idx].X;
				OutScalars[11] = W[Idx].Y;
				OutScalars[12] = W[Idx].Z;
			}

			static void CompareEntry(const FEntry& A, const FEntry& B, FReal& OutMaxLinearError, FReal& OutMaxAngularError, const TArray<int32>* BMapping = nullptr)
			{
				FReal MaxLinearError2 = 0;
				FReal MaxAngularError2 = 0;

				auto BMappingHelper = [BMapping](const int32 Idx)
				{
					return BMapping ? (*BMapping)[Idx] : Idx;
				};

				check(A.X.Num() == A.R.Num());
				check(A.X.Num() == B.X.Num());
				for (int32 Idx = 0; Idx < A.X.Num(); ++Idx)
				{
					const FReal LinearError2 = (A.X[Idx] - B.X[BMappingHelper(Idx)]).SizeSquared();
					MaxLinearError2 = FMath::Max(LinearError2, MaxLinearError2);

					//if exactly the same we want 0 for testing purposes, inverse does not get that so just skip it
					if (B.R[BMappingHelper(Idx)] != A.R[Idx])
					{
						//For angular error we look at the rotation needed to go from B to A
						const FRotation3 Delta = B.R[BMappingHelper(Idx)] * A.R[Idx].Inverse();

						FVec3 Axis;
						FReal Angle;
						Delta.ToAxisAndAngleSafe(Axis, Angle, FVec3(0, 0, 1));
						const FReal Angle2 = Angle * Angle;
						MaxAngularError2 = FMath::Max(Angle2, MaxAngularError2);
					}
				}

				OutMaxLinearError = FMath::Sqrt(MaxLinearError2);
				OutMaxAngularError = FMath::Sqrt(MaxAngularError2);
			}
		};

		TArray<FEntry> History;
	};
}
