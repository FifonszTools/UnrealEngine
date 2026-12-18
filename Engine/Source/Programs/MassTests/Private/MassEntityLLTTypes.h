// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <atomic>

#include "Mass/ArchetypeCompositionTypes.h"
#include "Mass/ExternalSubsystemTraits.h"
#include "Mass/EntityHandle.h"
#include "StructUtils/InstancedStruct.h"
#include "MassEntityLLTTypes.generated.h"

//-----------------------------------------------------------------------------
// Fragments
//-----------------------------------------------------------------------------
USTRUCT()
struct FTestFragment_Float : public FMassFragment
{
	GENERATED_BODY()
	float Value = 0;

	FTestFragment_Float(const float InValue = 0.f) : Value(InValue) {}
};

USTRUCT()
struct FTestFragment_Int : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Value = 0;

	FTestFragment_Int(const int32 InValue = 0) : Value(InValue) {}

	static constexpr int32 TestIntValue = 123456;
};

USTRUCT()
struct FTestFragment_Bool : public FMassFragment
{
	GENERATED_BODY()
	bool bValue = false;

	FTestFragment_Bool(const bool bInValue = false) : bValue(bInValue) {}
};

USTRUCT()
struct FTestFragment_Large : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY()
	uint8 Value[64];

	FTestFragment_Large(uint8 Fill = 0)
	{
		FMemory::Memset(Value, Fill, 64);
	}
};

USTRUCT()
struct FTestFragment_Array : public FMassFragment
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<int32> Value;

	FTestFragment_Array(uint8 Num = 0)
	{
		Value.Reserve(Num);
	}
};

template<>
struct TMassFragmentTraits<FTestFragment_Array> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};

/**
 * Fragment instrumented to count copy- and move-constructions / assignments.
 * Copy ctor/assign bump CopyCount; move ctor/assign bump MoveCount. Intended
 * for tests that need to verify no layer silently copies or moves fragment
 * instances -- e.g. breakpoint evaluation pipelines.
 */
USTRUCT()
struct FTestFragment_CopyProbe : public FMassFragment
{
	GENERATED_BODY()

	static std::atomic<int32> CopyCount;
	static std::atomic<int32> MoveCount;

	FTestFragment_CopyProbe() = default;

	FTestFragment_CopyProbe(const FTestFragment_CopyProbe&)
	{
		CopyCount.fetch_add(1, std::memory_order_relaxed);
	}

	FTestFragment_CopyProbe(FTestFragment_CopyProbe&&) noexcept
	{
		MoveCount.fetch_add(1, std::memory_order_relaxed);
	}

	FTestFragment_CopyProbe& operator=(const FTestFragment_CopyProbe&)
	{
		CopyCount.fetch_add(1, std::memory_order_relaxed);
		return *this;
	}

	FTestFragment_CopyProbe& operator=(FTestFragment_CopyProbe&&) noexcept
	{
		MoveCount.fetch_add(1, std::memory_order_relaxed);
		return *this;
	}

	static void ResetCounts()
	{
		CopyCount.store(0, std::memory_order_relaxed);
		MoveCount.store(0, std::memory_order_relaxed);
	}

	static int32 GetCopyCount()
	{
		return CopyCount.load(std::memory_order_relaxed);
	}

	static int32 GetMoveCount()
	{
		return MoveCount.load(std::memory_order_relaxed);
	}
};

template<>
struct TMassFragmentTraits<FTestFragment_CopyProbe> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};

USTRUCT()
struct FFragmentWithSharedPtr : public FMassFragment
{
	GENERATED_BODY()

	TSharedPtr<int32> Data;

	FFragmentWithSharedPtr() = default;
	FFragmentWithSharedPtr(TSharedPtr<int32>& InData)
		: Data(InData)
	{}
};

template<>
struct TMassFragmentTraits<FFragmentWithSharedPtr> final
{
	enum
	{
		AuthorAcceptsItsNotTriviallyCopyable = true
	};
};

//-----------------------------------------------------------------------------
// Chunk Fragments
//-----------------------------------------------------------------------------
USTRUCT()
struct FTestChunkFragment_Int : public FMassChunkFragment
{
	GENERATED_BODY()

	UPROPERTY()
	int32 Value = 0;

	FTestChunkFragment_Int(const int32 InValue = 0) : Value(InValue) {}
};

USTRUCT()
struct FTestChunkFragment_Float : public FMassChunkFragment
{
	GENERATED_BODY()

	UPROPERTY()
	float Value = 0.f;

	FTestChunkFragment_Float(const float InValue = 0.f) : Value(InValue) {}
};

//-----------------------------------------------------------------------------
// Shared Fragments
//-----------------------------------------------------------------------------
USTRUCT()
struct FTestSharedFragment_Int : public FMassSharedFragment
{
	using FValueType = int32;

	GENERATED_BODY()

	UPROPERTY()
	int32 Value = 0;

	FTestSharedFragment_Int(const int32 InValue = 0) : Value(InValue) {}
};

USTRUCT()
struct FTestSharedFragment_Array : public FMassSharedFragment
{
	using FValueType = TArray<int32>;

	GENERATED_BODY()

	UPROPERTY()
	TArray<int32> Value;

	FTestSharedFragment_Array() = default;
	FTestSharedFragment_Array(TArray<int32>&& InValue) : Value(MoveTemp(InValue)) {}
};

template<>
struct TMassSharedFragmentTraits<FTestSharedFragment_Int> final
{
	enum
	{
		GameThreadOnly = true
	};
};

USTRUCT()
struct FTestConstSharedFragment_Int : public FMassConstSharedFragment
{
	using FValueType = int32;

	GENERATED_BODY()

	UPROPERTY()
	int32 Value = 0;

	FTestConstSharedFragment_Int(const int32 InValue = 0) : Value(InValue) {}
};

USTRUCT()
struct FTestSharedFragment_Float : public FMassSharedFragment
{
	using FValueType = float;

	GENERATED_BODY()

	UPROPERTY()
	float Value = 0.f;

	FTestSharedFragment_Float(const float InValue = 0) : Value(InValue) {}
};

USTRUCT()
struct FTestConstSharedFragment_Float : public FMassConstSharedFragment
{
	using FValueType = float;

	GENERATED_BODY()

	UPROPERTY()
	float Value = 0.f;

	FTestConstSharedFragment_Float(const float InValue = 0) : Value(InValue) {}
};

/**
 * Shared fragment payload holding a UObject reference. Lets tests observe how the shared struct blocks'
 * reachability analysis (AddStructReferencedObjects walking the payload type's reflected properties) treats
 * objects referenced by the payload.
 */
USTRUCT()
struct FTestSharedFragment_ObjectRef : public FMassSharedFragment
{
	GENERATED_BODY()

	UPROPERTY()
	TObjectPtr<UObject> Value = nullptr;
};

/** Const shared fragment that wraps an FInstancedStruct member - used to repro UE-371947 where
 *  GetStructInstanceCrc32 fails to factor the FInstancedStruct payload into the resulting hash. */
USTRUCT()
struct FTestConstSharedFragment_Instanced : public FMassConstSharedFragment
{
	GENERATED_BODY()

	UPROPERTY()
	FInstancedStruct Instance;
};

/** Const shared fragment exercising reflected dynamic container sizing (TArray, FString, TMap, TSet, fixed C-array, FInstancedStruct). */
USTRUCT()
struct FTestConstSharedFragment_DynamicMemory : public FMassConstSharedFragment
{
	GENERATED_BODY()

	UPROPERTY()
	TArray<int32> IntArray;

	UPROPERTY()
	FString Label;

	UPROPERTY()
	TMap<int32, FString> StringMap;

	UPROPERTY()
	TSet<int32> IntSet;

	UPROPERTY()
	FString FixedStrings[2];

	UPROPERTY()
	FInstancedStruct NestedStruct;
};

/** Empty payload struct used by FTestSharedFragment_TypedInstanced below. Mirrors the licensee
 *  reproducer (an empty USTRUCT used as the BaseStructT of a TInstancedStruct<>). */
USTRUCT()
struct FTestStruct_Empty
{
	GENERATED_BODY()
};

/** (Non-const) shared fragment wrapping a TInstancedStruct<> member. Used to reproduce a
 *  licensee-reported crash in StructuredArchive.cpp triggered by GetOrCreateSharedFragment when the
 *  shared fragment contains a TInstancedStruct<> property whose payload type has been initialized. */
USTRUCT()
struct FTestSharedFragment_TypedInstanced : public FMassSharedFragment
{
	GENERATED_BODY()

	UPROPERTY(Transient)
	TInstancedStruct<FTestStruct_Empty> Struct;
};

//-----------------------------------------------------------------------------
// Tags
//-----------------------------------------------------------------------------
USTRUCT()
struct FTestFragment_Tag : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FTestTag_A : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FTestTag_B : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FTestTag_C : public FMassTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FTestTag_D : public FMassTag
{
	GENERATED_BODY()
};

//-----------------------------------------------------------------------------
// Sparse Fragments & Tags
//-----------------------------------------------------------------------------
USTRUCT()
struct FTestFragment_SparseInt : public FMassSparseFragment
{
	GENERATED_BODY()

	FTestFragment_SparseInt(const int32 InValue = 0)
		: Value(InValue)
	{
	}

	int32 Value = 0;
};

USTRUCT()
struct FTestFragment_SparseFloat : public FMassSparseFragment
{
	GENERATED_BODY()

	FTestFragment_SparseFloat(const float InValue = 0.f)
		: Value(InValue)
	{
	}

	float Value = 0.f;
};

/** Sparse fragment whose default constructed value is not what zeroed memory reads as. */
USTRUCT()
struct FTestFragment_SparseIntNonZeroDefault : public FMassSparseFragment
{
	GENERATED_BODY()

	static constexpr int32 DefaultValue = -7;

	FTestFragment_SparseIntNonZeroDefault() = default;

	explicit FTestFragment_SparseIntNonZeroDefault(const int32 InValue)
		: Value(InValue)
	{
	}

	int32 Value = DefaultValue;
};

/**
 * Aligned to 32 bytes, past FMemory::Malloc's default 16, and sized to three times its own alignment,
 * so that a chunk of a power-of-two element count is not itself a power of two.
 */
USTRUCT()
struct alignas(32) FTestFragment_SparseOverAligned : public FMassSparseFragment
{
	GENERATED_BODY()

	int32 Value = 0;
	uint8 Padding[92] = {};
};
static_assert(sizeof(FTestFragment_SparseOverAligned) == 96, "the chunk alignment test relies on a 96-byte element");

/** Sparse fragment whose destructor runs OnDestroyed once and clears it, for tests of an element destructor that calls back into the storage. */
USTRUCT()
struct FTestFragment_SparseDestructorHook : public FMassSparseFragment
{
	GENERATED_BODY()

	~FTestFragment_SparseDestructorHook()
	{
		if (OnDestroyed)
		{
			const TFunction<void()> Hook = MoveTemp(OnDestroyed);
			OnDestroyed = nullptr;
			Hook();
		}
	}

	inline static TFunction<void()> OnDestroyed;
};

USTRUCT()
struct FTestTag_SparseA : public FMassSparseTag
{
	GENERATED_BODY()
};

USTRUCT()
struct FTestTag_SparseB : public FMassSparseTag
{
	GENERATED_BODY()
};

//-----------------------------------------------------------------------------
// Entity Handle Fragment (for indirect access tests)
//-----------------------------------------------------------------------------
USTRUCT()
struct FTestFragment_EntityHandle : public FMassFragment
{
	GENERATED_BODY()

	FMassEntityHandle Value;

	FTestFragment_EntityHandle(const FMassEntityHandle InValue = FMassEntityHandle())
		: Value(InValue)
	{
		
	}
};
