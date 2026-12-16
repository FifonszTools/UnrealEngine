// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessTypes.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Templates/UniquePtr.h"
#include <atomic>
#include <type_traits>

#define UE_API NESSCORE_API

template<typename T> class TRefCountPtr;

namespace Ness
{
struct FStructSpec;

////////////////////////////////////////////////////////////////////////////////////////////////

struct FEnumerator
{
	FNameId							Name;
	uint64							Constant;

	friend bool operator==(FEnumerator, FEnumerator) = default;
};

enum class EEnumMode : uint8 { Flat, Flag };

struct FEnumDeclaration
{
	FType							Type;			// Could be removed
	EEnumMode						Mode;
	ELeafWidth						Width;
	uint16							NumEnumerators;
	FEnumerator						Enumerators[0];	// Constants must be unique, no aliases allowed

	TConstArrayView<FEnumerator>	GetEnumerators() const		{ return MakeArrayView(Enumerators, NumEnumerators);	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Enum values are stored as integers. Aliased enum values are illegal, including composite flags.
// Aliases can be automatically removed on declaration or detected and fail hard.
enum class EEnumAliases { Strip, Fail };

class FEnumDeclarations
{
public:
	UE_NONCOPYABLE(FEnumDeclarations);
	explicit FEnumDeclarations(FDebugIds In) : Debug(In) {}

	UE_API const FEnumDeclaration&			Declare(FEnumId Id, FType Type, EEnumMode Mode, ELeafWidth Width, TConstArrayView<FEnumerator> Enumerators, EEnumAliases Policy);
	void									Drop(FEnumId Id)				{ Check(Id); Retired.Add(MoveTemp(Declarations[Id.Idx])); }
	void									FreeRetired()					{ Retired.Empty(); }
	int32									NumRetired() const				{ return Retired.Num(); }
	const FEnumDeclaration&					Get(FEnumId Id) const			{ Check(Id); return *Declarations[Id.Idx].Get(); }
	const FEnumDeclaration*					Find(FEnumId Id) const			{ return Id.Idx < (uint32)Declarations.Num() ? Declarations[Id.Idx].Get() : nullptr; }

	FDebugIds								GetDebug() const				{ return Debug; }

protected:
	TArray<TUniquePtr<FEnumDeclaration>>	Declarations;
	TArray<TUniquePtr<FEnumDeclaration>>	Retired;
	FDebugIds								Debug;

#if DO_CHECK
	UE_API void								Check(FEnumId Id) const;
#else
	void									Check(FEnumId) const {}
#endif
};

////////////////////////////////////////////////////////////////////////////////////////////////

enum class EMemberPresence : uint8 { RequireAll, AllowSparse };

struct FStructDeclaration
{
	mutable std::atomic<int32>		RefCount = {};
	FDeclId							Id;				// Could be removed, might allow declaration dedup among templated types
	FOptionalDeclId					Super;
	uint16							Version;
	uint16							NumMembers;
	uint16							NumInnerRanges;
	uint16							NumInnerIds;
	EMemberPresence					Occupancy;
	uint8							MemberMetadataSize;
	ELeafWidth						MemberMetadataAlignment : 2;
	FMemberId						MemberNames[0];

	const FInnerId*					GetInnerIds() const			{ return AlignPtr<FInnerId>(MemberNames + NumMembers); }
	const FMemberType*				GetTypes() const			{ return AlignPtr<FMemberType>(GetInnerIds() + NumInnerIds); }
	const FMemberType*				GetInnerRangeTypes() const	{ return GetTypes() + NumMembers; }
	TConstArrayView<FMemberId>		GetMemberOrder() const		{ return MakeArrayView(MemberNames, NumMembers); }
	bool							HasMetadata() const			{ return MemberMetadataSize != 0; }
	uint32							CalculateSize() const;
	
	template<typename T>
	TConstArrayView<T>				GetMetadata() const;

	void							AddRef() const				{ RefCount.fetch_add(1, std::memory_order_relaxed);	}
	UE_API bool						Release() const;

	inline static constexpr uint16 MaxMembers = 0xFFFF;
};

template<typename T>
TConstArrayView<T> FStructDeclaration::GetMetadata() const
{
	static_assert(std::is_trivially_copyable_v<T>); // Stored as a byte copy
	check(!HasMetadata() || (MemberMetadataSize == sizeof(T) && SizeOf(MemberMetadataAlignment) == alignof(T)));
	return HasMetadata() ? MakeConstArrayView(AlignPtr<T>(GetInnerRangeTypes() + NumInnerRanges), NumMembers) : TConstArrayView<T>();
}

////////////////////////////////////////////////////////////////////////////////////////////////

using FStructDeclarationPtr = ::TRefCountPtr<const FStructDeclaration>;

UE_API FStructDeclarationPtr Declare(FStructSpec Spec);

UE_API bool MatchesWithoutMetadata(const FStructDeclaration& A, const FStructDeclaration& B);

////////////////////////////////////////////////////////////////////////////////////////////////

struct IDeclarations
{
	virtual ~IDeclarations() {}
	virtual FDeclId						Lower(FBindId BindId) const = 0;
	virtual const FEnumDeclaration*		Find(FEnumId Id) const = 0;
	virtual const FStructDeclaration*	Find(FStructId Id) const = 0;
	
	UE_API const FEnumDeclaration&		Get(FEnumId Id) const;
	UE_API const FStructDeclaration&	Get(FStructId Id) const;
};

} // namespace Ness

#undef UE_API
