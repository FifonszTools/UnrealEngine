// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Chaos/CollisionFilterData.h"
#include "CoreTypes.h"
#include "HAL/UnrealMemory.h"

#include <type_traits>

/**
 * Collision filter policies.
 *
 * A solver decides which shapes collide and what a scene query sees by calling its collision filter policy: a table of
 * five functions and a user data pointer (FCollisionFilterFunctions), fixed for the solver's lifetime. Two functions
 * filter shapes. The other three let the broadphase reject whole particles: one combines a particle's shapes into a
 * per-particle union (FParticleFilterUnion) and two filter unions.
 *
 * A solver that is given no table uses GetDefaultFilterFunctions: collision channels with block and overlap masks.
 *
 * Chaos applies its own tests whatever the policy:
 * - ParticlePairBroadPhaseFilter (disabled particles, kinematic pairs, collision groups, ignored pairs), after SimBroad.
 * - DoCollide (simulation enabled, non-zero filter data, simple against complex geometry), before SimNarrow.
 */
namespace Chaos::Filter
{
	//
	// The per-particle union
	//

	// The rules for a policy layout: a struct that a policy copies to and from policy storage as raw memory
	template<typename TLayout>
	concept CPolicyLayoutIsTriviallyCopyable = std::is_trivially_copyable_v<TLayout>;

	template<typename TLayout>
	concept CPolicyLayoutHasNoPadding = std::has_unique_object_representations_v<TLayout>;

	template<typename TLayout, int32 Offset>
	concept CPolicyLayoutIsWhole64BitWords = sizeof(TLayout) % sizeof(uint64) == 0 && Offset % static_cast<int32>(sizeof(uint64)) == 0;

	template<typename TLayout, int32 Offset, int32 StorageSize>
	concept CPolicyLayoutFitsStorage = Offset >= 0 && Offset + static_cast<int32>(sizeof(TLayout)) <= StorageSize;

	/**
	 * The per-particle broadphase data of a collision filter policy: 32 bytes that only the policy reads.
	 * A union starts zeroed, with no shapes combined into it, and the broad functions must accept that. Not serialized.
	 */
	struct FParticleFilterUnion
	{
		static constexpr int32 PolicyStorageSize = 32;

		bool operator==(const FParticleFilterUnion&) const = default;
		bool operator!=(const FParticleFilterUnion&) const = default;

		/** Reads a TLayout from byte Offset. A policy that wraps other policies keeps its own bytes after theirs. */
		template<CPolicyLayoutIsTriviallyCopyable TLayout, int32 Offset = 0>
			requires CPolicyLayoutIsWhole64BitWords<TLayout, Offset> && CPolicyLayoutFitsStorage<TLayout, Offset, PolicyStorageSize>
		FORCEINLINE TLayout ReadPolicyData() const
		{
			TLayout Data;
			FMemory::Memcpy(&Data, reinterpret_cast<const uint8*>(this) + Offset, sizeof(TLayout));
			return Data;
		}

		/** Writes a TLayout at byte Offset. The other bytes are kept. */
		template<CPolicyLayoutIsTriviallyCopyable TLayout, int32 Offset = 0>
			requires CPolicyLayoutIsWhole64BitWords<TLayout, Offset> && CPolicyLayoutFitsStorage<TLayout, Offset, PolicyStorageSize>
				&& CPolicyLayoutHasNoPadding<TLayout>
		FORCEINLINE void WritePolicyData(const TLayout& Data)
		{
			FMemory::Memcpy(reinterpret_cast<uint8*>(this) + Offset, &Data, sizeof(TLayout));
		}

	private:
		// Scalar members, not an array: an array member adds a buffer security check to every function that holds one
		[[maybe_unused]] uint64 PolicyStorage0 = 0;
		[[maybe_unused]] uint64 PolicyStorage8 = 0;
		[[maybe_unused]] uint64 PolicyStorage16 = 0;
		[[maybe_unused]] uint64 PolicyStorage24 = 0;
	};

	static_assert(sizeof(FParticleFilterUnion) == 32, "FParticleFilterUnion must be 32 bytes: FAccelerationStructureHandle must not grow");
	static_assert(alignof(FParticleFilterUnion) == 8, "FParticleFilterUnion must be 8-byte aligned");
	static_assert(std::is_standard_layout_v<FParticleFilterUnion>, "The policy storage of FParticleFilterUnion is addressed as the first bytes of the object");
	static_assert(std::is_trivially_copyable_v<FParticleFilterUnion>, "FParticleFilterUnion is copied as raw memory");
	static_assert(std::has_unique_object_representations_v<FParticleFilterUnion>, "FParticleFilterUnion must not contain padding");

	//
	// The table
	//

	/**
	 * A collision filter policy: five functions and the user data passed to them. Every function must be set.
	 * The user data is not owned by Chaos and must outlive every solver using this table.
	 *
	 * Every function must be:
	 * - Pure: the result depends only on the arguments and the user data, since Chaos may cache it, and not on which
	 *   functions were called before.
	 * - Symmetric: SimNarrow(A, B) must equal SimNarrow(B, A), and likewise for SimBroad.
	 * - Thread-safe: called concurrently from any thread with no lock held; must not lock, wait or (usually) allocate.
	 * - Cheap: the broad functions run for every candidate pair and every scene query.
	 * - Conservative (broad functions): may reject only when the narrow function would reject every shape. Accept is
	 *   always safe.
	 *
	 * If a policy's results change without any shape changing (e.g. its rules are edited), then on the physics thread
	 * between steps, call FPBDRigidsEvolutionGBF::DestroyTransientConstraints for every affected particle and wake any
	 * that are asleep. Unions must depend only on the shapes' filter data.
	 *
	 * Serialization: the policy storage of FShapeFilterData is saved and loaded as raw bytes. A policy that stores
	 * process-local data there must rebuild loaded shapes' filter data itself.
	 */
	struct FCollisionFilterFunctions
	{
		/**
		 * Whether two shapes should collide.
		 * Block: contacts are generated. None or Overlap: no contacts.
		 */
		ENarrowFilterResult (*SimNarrow)(const void* UserData, const FShapeFilterData& Shape0, const FShapeFilterData& Shape1) = nullptr;

		/**
		 * Whether a query should interact with a shape.
		 * Block: a blocking hit. Overlap: a touch the query passes through. None: the shape is ignored.
		 */
		ENarrowFilterResult (*QueryNarrow)(const void* UserData, const FQueryFilterData& Query, const FShapeFilterData& Shape) = nullptr;

		/**
		 * Combines a shape's filter data into its particle's union, which starts zeroed.
		 * The union must let the broad functions accept wherever the narrow functions would accept any of its shapes.
		 * bQueryEnabled: the shape has queries enabled. bSimOrProbe: the shape has simulation enabled or is a probe.
		 */
		void (*AccumulateUnion)(const void* UserData, FParticleFilterUnion& Union, const FShapeFilterData& Shape, bool bQueryEnabled, bool bSimOrProbe) = nullptr;

		/**
		 * Whether two particles could collide, judged from their unions rather than their shapes.
		 * Must return Accept if SimNarrow would pass any pair of their shapes; AccumulateUnion must build unions that
		 * allow this. If rejected, the pair is dropped and none of its shapes are checked.
		 */
		EBroadFilterResult (*SimBroad)(const void* UserData, const FParticleFilterUnion& Union0, const FParticleFilterUnion& Union1) = nullptr;

		/**
		 * Whether a query could interact with a particle, judged from its union rather than its shapes.
		 * Must return Accept if QueryNarrow would pass any of its shapes; AccumulateUnion must build unions that allow
		 * this. If rejected, the particle is skipped and none of its shapes are checked.
		 */
		EBroadFilterResult (*QueryBroad)(const void* UserData, const FParticleFilterUnion& Union, const FQueryFilterData& Query) = nullptr;

		/** Passed back as the first argument of every function. Chaos does not own or read it; may be null. */
		const void* UserData = nullptr;

		/** A short name for logs and debugging tools. May be null. */
		const TCHAR* DebugName = nullptr;

		/** Whether two tables are the same policy: the same functions and user data. DebugName is not compared. */
		bool operator==(const FCollisionFilterFunctions& Other) const
		{
			return SimNarrow == Other.SimNarrow
				&& QueryNarrow == Other.QueryNarrow
				&& AccumulateUnion == Other.AccumulateUnion
				&& SimBroad == Other.SimBroad
				&& QueryBroad == Other.QueryBroad
				&& UserData == Other.UserData;
		}
	};

	static_assert(std::is_aggregate_v<FCollisionFilterFunctions> && std::is_trivially_copyable_v<FCollisionFilterFunctions>, "FCollisionFilterFunctions is built with designated initializers and stored by value");

	/** The table of a solver that is given none: channel-mask filtering. */
	CHAOS_API const FCollisionFilterFunctions& GetDefaultFilterFunctions();

	/** Whether every function of the table is set. */
	inline bool AreFilterFunctionsComplete(const FCollisionFilterFunctions& Functions)
	{
		return Functions.SimNarrow != nullptr
			&& Functions.QueryNarrow != nullptr
			&& Functions.AccumulateUnion != nullptr
			&& Functions.SimBroad != nullptr
			&& Functions.QueryBroad != nullptr;
	}

} // namespace Chaos::Filter
