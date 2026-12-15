// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "StructUtils/StructArrayView.h"
#include "Misc/EnumClassFlags.h"
#include "Mass/Element.h"

#include <type_traits>

#include "MassCoreTypes.generated.h"

#define UE_API MASSCORE_API

struct FMassArchetypeData;
struct FMassEntityQuery;

namespace UE::Mass
{
	template<typename T>
	static constexpr bool TAlwaysFalse = false;

	/** Compiled-in default chunk memory size; also the fallback when the `mass.DefaultChunkMemorySize`
	 *  console variable is set to a non-positive value. */
	inline constexpr uint32 DefaultChunkMemorySizeFallback = 128 * 1024;

	/**
	 * Chunk memory size (in bytes) used for archetypes created without an explicit
	 * FMassArchetypeCreationParams::ChunkMemorySize. The value comes from the ini-settable
	 * `mass.DefaultChunkMemorySize` console variable (UMassEntitySettings pushes its configured
	 * ChunkMemorySize value there), with non-positive values falling back to
	 * DefaultChunkMemorySizeFallback. Entity managers cache the value (sanitized) at initialization time,
	 * so changes affect only subsequently created managers.
	 */
	UE_API uint32 GetDefaultChunkMemorySize();

	/**
	 * Sets the `mass.DefaultChunkMemorySize` console variable at ECVF_SetByProjectSetting priority; used by
	 * UMassEntitySettings to publish its configured ChunkMemorySize. Note the priority: values set from the
	 * command line or an interactive console `set` outrank the project setting, by design.
	 */
	UE_API void SetDefaultChunkMemorySize(uint32 InChunkMemorySize);

	/**
	 * Cursor that FMassEntityQuery::ForEachEntityChunk advances across calls and wraps around the query's archetypes.
	 * EntityLimit is a per-call budget; the overshoot of the chunk that exhausts it is not carried into the next call.
	 * The budget counts entities passed to the execute function, or every entity of each queued chunk on the processing-queue path.
	 */
	struct FExecutionLimiter
	{
		friend struct ::FMassArchetypeData;
		friend struct ::FMassEntityQuery;

		explicit FExecutionLimiter(int32 InEntityLimit)
			: EntityLimit(InEntityLimit)
			, ChunkIndex(INDEX_NONE)
			, ArchetypeIndex(INDEX_NONE)
			, MaxChunkIndex(INDEX_NONE)
			, EntityCountRemaining(0)
		{
		}

		int32 EntityLimit;

	private:
		int32 ChunkIndex;
		int32 ArchetypeIndex;
		int32 MaxChunkIndex;
		int32 EntityCountRemaining;
	};

	enum class EIncludeSparseElements : uint8
	{
		No,
		Yes
	};
} // namespace UE::Mass

/**
 * The enum is used to categorize any operation an entity can be a subject to.
 */
UENUM()
enum class EMassObservedOperation : uint8
{
	AddElement,	// when an element (a fragment, tag...) is added to an existing entity
	RemoveElement,	// when an element (a fragment, tag...) is removed from an existing entity
	DestroyEntity,	// when an entity is destroyed, which is a special case of RemoveElement, because the entity gets all of its elements removed
	CreateEntity,	// when an entity is created, which is a special case of AddElement, because the entity gets all of its elements added

	// @todo another planned supported operation type
	// Touch,
	// -- new operations above this line -- //

	MAX,

	// The following values are deprecated. Use one of the values above.
	// They compare greater than MAX, so `Operation < MAX` validity checks reject them.
	// Code still accepting them as legacy input has to special-case them explicitly rather than treat everything >= MAX alike.
	Add UMETA(Deprecated, DisplayName="DEPRECATED_Add"),
	Remove UMETA(Deprecated, DisplayName="DEPRECATED_Remove")
};

enum class EMassObservedOperationFlags : uint8
{
	None = 0,
	AddElement = 1 << static_cast<uint8>(EMassObservedOperation::AddElement),
	RemoveElement = 1 << static_cast<uint8>(EMassObservedOperation::RemoveElement),
	CreateEntity = 1 << static_cast<uint8>(EMassObservedOperation::CreateEntity),
	DestroyEntity = 1 << static_cast<uint8>(EMassObservedOperation::DestroyEntity),

	Add = AddElement | CreateEntity,
	Remove = RemoveElement | DestroyEntity,
	All = Add | Remove,
};
ENUM_CLASS_FLAGS(EMassObservedOperationFlags);
UE_API FString LexToString(const EMassObservedOperationFlags Value);

/** Whether replacing the value of a const shared fragment an entity already has reports the change to that type's observers. */
enum class EMassSharedFragmentSwapNotification : uint8
{
	/** The type's Remove observers run before the value is replaced and its Add observers after, as if the type left and re-entered the entity. */
	NotifyObservers,
	/** No observer runs; the writer signals the consumers that must react to the new value. */
	Silent,
};

enum class EMassExecutionContextType : uint8
{
	Local,
	Processor,
	MAX
};

/**
 * Note that this is a view and is valid only as long as the source data is valid. Used when flushing mass commands to
 * wrap different kinds of data into a uniform package so that it can be passed over to a common interface.
 */
struct FMassGenericPayloadView
{
	FMassGenericPayloadView() = default;
	FMassGenericPayloadView(TArray<FStructArrayView>& SourceData)
		: Content(SourceData)
	{}
	FMassGenericPayloadView(TArrayView<FStructArrayView> SourceData)
		: Content(SourceData)
	{}

	int32 Num() const
	{
		return Content.Num();
	}

	void Reset()
	{
		Content = TArrayView<FStructArrayView>();
	}

	inline void Swap(const int32 A, const int32 B)
	{
		for (FStructArrayView& View : Content)
		{
			View.Swap(A, B);
		}
	}

	/** Moves NumToMove elements to the back of the viewed collection. */
	UE_API void SwapElementsToEnd(int32 StartIndex, int32 NumToMove);

	TArrayView<FStructArrayView> Content;
};

/**
 * Used to indicate a specific slice of a preexisting FMassGenericPayloadView, it's essentially an access pattern
 * Note: accessing content generates copies of FStructArrayViews stored (still cheap, those are just views).
 */
struct FMassGenericPayloadViewSlice
{
	FMassGenericPayloadViewSlice() = default;
	FMassGenericPayloadViewSlice(const FMassGenericPayloadView& InSource, const int32 InStartIndex, const int32 InCount)
		: Source(InSource), StartIndex(InStartIndex), Count(InCount)
	{
	}

	FStructArrayView operator[](const int32 Index) const
	{
		return Source.Content[Index].Slice(StartIndex, Count);
	}

	/** @return the number of "layers" (i.e. number of original arrays) this payload has been built from */
	int32 Num() const
	{
		return Source.Num();
	}

	bool IsEmpty() const
	{
		return !(Source.Num() > 0 && Count > 0);
	}

private:
	FMassGenericPayloadView Source;
	const int32 StartIndex = 0;
	const int32 Count = 0;
};

namespace UE::Mass
{
	/**
	 * A statically-typed list of related types. Used mainly to differentiate type collections at compile-type as well as
	 * efficiently produce TStructTypeBitSet representing given collection.
	 */
	template<typename T, typename... TOthers>
	struct TMultiTypeList : TMultiTypeList<TOthers...>
	{
		using Super = TMultiTypeList<TOthers...>;
		using FType = std::remove_const_t<std::remove_reference_t<T>>;
		enum
		{
			Ordinal = Super::Ordinal + 1
		};

		template<typename TBitSetType>
		constexpr static void PopulateBitSet(TBitSetType& OutBitSet)
		{
			Super::PopulateBitSet(OutBitSet);
			OutBitSet += TBitSetType::template GetTypeBitSet<FType>();
		}
	};

	/** Single-type specialization of TMultiTypeList. */
	template<typename T>
	struct TMultiTypeList<T>
	{
		using FType = std::remove_const_t<std::remove_reference_t<T>>;
		enum
		{
			Ordinal = 0
		};

		template<typename TBitSetType>
		constexpr static void PopulateBitSet(TBitSetType& OutBitSet)
		{
			OutBitSet += TBitSetType::template GetTypeBitSet<FType>();
		}
	};

	/**
	 * The type hosts a statically-typed collection of TArrays, where each TArray is strongly-typed (i.e. it contains
	 * instances of given structs rather than structs wrapped up in FInstancedStruct). This type lets us do batched
	 * fragment values setting by simply copying data rather than setting per-instance.
	 */
	template<typename T, typename... TOthers>
	struct TMultiArray : TMultiArray<TOthers...>
	{
		using FType = std::remove_const_t<std::remove_reference_t<T>>;
		using Super = TMultiArray<TOthers...>;

		enum
		{
			Ordinal = Super::Ordinal + 1
		};

		SIZE_T GetAllocatedSize() const
		{
			return FragmentInstances.GetAllocatedSize() + Super::GetAllocatedSize();
		}

		int GetNumArrays() const
		{
			return Ordinal + 1;
		}

		/** TInstances might be different from TOthers if move semantics were used */
		template<typename... TInstances>
		void Add(const FType& Item, TInstances... Rest)
		{
			FragmentInstances.Add(Item);
			Super::Add(Forward<TInstances>(Rest)...);
		}

		/** TInstances might be different from TOthers if move semantics were used */
		template<typename... TInstances>
		void Add(FType&& Item, TInstances... Rest)
		{
			FragmentInstances.Emplace(Forward<FType>(Item));
			Super::Add(Forward<TInstances>(Rest)...);
		}

		template<typename AllocatorType = FDefaultAllocator>
		void GetAsGenericMultiArray(TArray<FStructArrayView, AllocatorType>& A) /*const*/
		{
			Super::GetAsGenericMultiArray(A);
			A.Add(FStructArrayView(FragmentInstances));
		}

		/** Like GetAsGenericMultiArray but skips FMassTag-derived types (including FMassSparseTag).
		 *  Tags have zero-size storage and must be excluded from payload arrays passed to BatchSetFragmentValues. */
		template<typename AllocatorType = FDefaultAllocator>
		void GetAsNonTagGenericMultiArray(TArray<FStructArrayView, AllocatorType>& A) /*const*/
		{
			Super::GetAsNonTagGenericMultiArray(A);
			if constexpr (!std::is_base_of_v<FMassTag, FType>)
			{
				A.Add(FStructArrayView(FragmentInstances));
			}
		}

		void GatherAffectedFragments(FMassFragmentBitSet& OutBitSet) const
		{
			Super::GatherAffectedFragments(OutBitSet);
			OutBitSet += FMassFragmentBitSet::GetTypeBitSet<FType>();
		}

		UE_DEPRECATED(5.8, "Function name's spelling has been fixed. Use GatherAffectedFragments now")
		void GetheredAffectedFragments(FMassFragmentBitSet& OutBitSet) const
		{
			GatherAffectedFragments(OutBitSet);
		}

		void Reset()
		{
			Super::Reset();
			FragmentInstances.Reset();
		}

		TArray<FType> FragmentInstances;
	};

	/** TMultiArray single-type specialization */
	template<typename T>
	struct TMultiArray<T>
	{
		using FType = std::remove_const_t<std::remove_reference_t<T>>;
		enum { Ordinal = 0 };

		SIZE_T GetAllocatedSize() const
		{
			return FragmentInstances.GetAllocatedSize();
		}

		int GetNumArrays() const
		{
			return Ordinal + 1;
		}

		void Add(const FType& Item)
		{
			FragmentInstances.Add(Item);
		}

		void Add(FType&& Item)
		{
			FragmentInstances.Emplace(Forward<FType>(Item));
		}

		template<typename AllocatorType = FDefaultAllocator>
		void GetAsGenericMultiArray(TArray<FStructArrayView, AllocatorType>& A) /*const*/
		{
			A.Add(FStructArrayView(FragmentInstances));
		}

		/** Like GetAsGenericMultiArray but skips FMassTag-derived types (including FMassSparseTag). */
		template<typename AllocatorType = FDefaultAllocator>
		void GetAsNonTagGenericMultiArray(TArray<FStructArrayView, AllocatorType>& A) /*const*/
		{
			if constexpr (!std::is_base_of_v<FMassTag, FType>)
			{
				A.Add(FStructArrayView(FragmentInstances));
			}
		}

		void GatherAffectedFragments(FMassFragmentBitSet& OutBitSet) const
		{
			OutBitSet += FMassFragmentBitSet::GetTypeBitSet<FType>();
		}

		UE_DEPRECATED(5.8, "Function name's spelling has been fixed. Use GatherAffectedFragments now")
		void GetheredAffectedFragments(FMassFragmentBitSet& OutBitSet) const
		{
			GatherAffectedFragments(OutBitSet);
		}

		void Reset()
		{
			FragmentInstances.Reset();
		}

		TArray<FType> FragmentInstances;
	};

} // namespace UE::Mass

#undef UE_API
