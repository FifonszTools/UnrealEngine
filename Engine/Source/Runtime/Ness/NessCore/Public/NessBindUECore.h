// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Algo/Find.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Math/IntPoint.h"
#include "Math/Quat.h"
#include "Math/Range.h"
#include "Math/Vector.h"
#include "Math/Transform.h"
#include "Misc/FrameNumber.h"
#include "Misc/Optional.h"
#include "Misc/TVariant.h"
#include "NessIndexCpp.h"
#include "NessIndex.h"
#include "NessLoadMember.h"
#include "NessSaveMember.h"
#include "NessStringUtil.h"
#include "Templates/UniquePtr.h"
#include "UObject/NameTypes.h"

#define UE_API NESSCORE_API

namespace Verse { class FNativeString; }
namespace Ness
{
template<class T, uint8 N> class TOutRange;
template<class T, uint8 N> class TInRange;
}
using FVerseString = Verse::FNativeString;

NESS_REFLECT_STRUCT_TEMPLATE(, TTuple, void, Key, Value); // Todo handle TTuple and higher arities
NESS_REFLECT_STRUCT_ONLY(0,, FEmptyVariantState, void);

namespace UE::Math
{
NESS_REFLECT_STRUCT(, FVector, void, X, Y, Z);
NESS_REFLECT_STRUCT(, FVector4, void, X, Y, Z, W);
NESS_REFLECT_STRUCT(, FQuat, void, X, Y, Z, W);
NESS_REFLECT_STRUCT(, FIntPoint, void, X, Y);
}

template <typename T>
struct TIsContiguousContainer<Ness::TRangeView<T>>
{
	static inline constexpr bool Value = true;
};

namespace Ness::UE {

class FSensitiveName
{
public:
#if UE_FNAME_OUTLINE_NUMBER
	using IntType = uint32;
#else
	using IntType = uint64;
#endif
	inline explicit FSensitiveName(FName Name);
	inline explicit FSensitiveName(FAnsiStringView Name) : FSensitiveName(FName(Name)) {}
	inline FName ToName() const { return FName(GetComparisonId(), GetDisplayId(), GetNumber()); }
	inline void AppendString(FUtf8StringBuilderBase& Out) const { ToName().AppendString(Out); }
	inline IntType ToUnstableInt() const;
	inline static FSensitiveName FromUnstableInt(IntType UnstableInt) { return FSensitiveName(UnstableInt); }
	[[nodiscard]] inline bool operator==(FSensitiveName Other) const { return ToUnstableInt() == Other.ToUnstableInt(); }
	[[nodiscard]] inline bool operator!=(FSensitiveName Other) const { return !(*this == Other); }
	[[nodiscard]] friend inline uint32 GetTypeHash(FSensitiveName Name) { return ::GetTypeHash(Name.ToUnstableInt()); }

private:
	inline explicit FSensitiveName(IntType);

#if WITH_CASE_PRESERVING_NAME
	static constexpr uint32 DifferentIdsFlag = 1u << 31;
	static constexpr uint32 DisplayIdMask = ~DifferentIdsFlag;
 	uint32 Value; // DisplayId + DifferentIdsFlag
	inline bool SameIds() const { return (Value & DifferentIdsFlag) == 0; }
	inline FNameEntryId GetDisplayId() const { return FNameEntryId::FromUnstableInt(Value & DisplayIdMask); }
	inline FNameEntryId GetComparisonId() const { return SameIds() ? GetDisplayId() : FName::GetComparisonIdFromDisplayId(GetDisplayId()); }
	inline uint32 GetUnstableValue() const { return Value; }						// ToUnstableInt() helper
#else
	FNameEntryId DisplayId;
	inline FNameEntryId GetDisplayId() const { return DisplayId; }					// ToName() helper
	inline FNameEntryId GetComparisonId() const { return DisplayId; }				// ToName() helper
	inline uint32 GetUnstableValue() const { return DisplayId.ToUnstableInt(); }	// ToUnstableInt() helper
#endif

#if UE_FNAME_OUTLINE_NUMBER
	inline uint32 GetNumber() const { return NAME_NO_NUMBER_INTERNAL; }				// ToName() helper
	static uint32 InitValue(FName Name);											// Constructor helper for WITH_CASE_PRESERVING_NAME
	static FNameEntryId InitDisplayId(FName Name);									// Constructor helper for !WITH_CASE_PRESERVING_NAME
#else
	int32 Number;
	inline uint32 GetNumber() const { return Number; }								// ToName() helper
	inline static uint32 InitValue(FName Name);										// Constructor helper for WITH_CASE_PRESERVING_NAME
	inline static FNameEntryId InitDisplayId(FName Name);							// Constructor helper for !WITH_CASE_PRESERVING_NAME
#endif
};

FSensitiveName::FSensitiveName(FName Name)
#if WITH_CASE_PRESERVING_NAME
	: Value(InitValue(Name))
#else
	: DisplayId(InitDisplayId(Name))
#endif
#if !UE_FNAME_OUTLINE_NUMBER
	, Number(Name.GetNumber())
#endif
{}

FSensitiveName::FSensitiveName(IntType UnstableInt)
#if WITH_CASE_PRESERVING_NAME
	: Value(static_cast<uint32>(UnstableInt))
#else
	: DisplayId(FNameEntryId::FromUnstableInt(static_cast<uint32>(UnstableInt)))
#endif
#if !UE_FNAME_OUTLINE_NUMBER
	, Number(static_cast<uint32>(UnstableInt >> 32))
#endif
{}

FSensitiveName::IntType FSensitiveName::ToUnstableInt() const
{
#if UE_FNAME_OUTLINE_NUMBER
	return GetUnstableValue();
#else
	return (uint64(Number) << 32) | GetUnstableValue();
#endif
}

#if !UE_FNAME_OUTLINE_NUMBER // inline FSensitiveName::InitXXX functions that rely only on the public FName API
#if WITH_CASE_PRESERVING_NAME
uint32 FSensitiveName::InitValue(FName Name)
{
	return Name.GetDisplayIndex().ToUnstableInt() | (Name.GetDisplayIndex() != Name.GetComparisonIndex()) * DifferentIdsFlag;
}
#else
FNameEntryId FSensitiveName::InitDisplayId(FName Name)
{
	return Name.GetComparisonIndex();
}
#endif
#endif

//////////////////////////////////////////////////////////////////////////
// Below container bindings should be moved to some suitable header
//////////////////////////////////////////////////////////////////////////


template <typename T, class Allocator>
struct TArrayBinding : IItemRangeBinding
{
	using SizeType = int32;
	using ItemType = T;
	using ArrayType = TArray<T, Allocator>;
	using IItemRangeBinding::IItemRangeBinding;
	inline static constexpr std::string_view RangeBindName = TTypename<ArrayType>::RangeBindName;

	virtual void MakeItems(FLoadRangeContext& Ctx) const override
	{
		ArrayType& Array = Ctx.Request.GetRange<ArrayType>();
		const SizeType Num = IntCastChecked<SizeType>(Ctx.Request.NumTotal());
		if constexpr (LeafType<T>)
		{
			Array.SetNum(Num);
		}
		else if constexpr (std::is_default_constructible_v<T>)
		{
			// Recreate preexisting items, since struct items may omit members that equal their default.
			// Value-initialize via T() zeroes members without an initializer unless T has a user-provided constructor.
			// Zero first like the storage of the default instance, a user-provided constructor might not initialize all members.
			Array.Reset(Num);
			Array.SetNumZeroed(Num);
			for (T& Item : Array)
			{
				new (&Item) T();
			}
		}
		else
		{
			Array.Reset(Num);
			Array.SetNumUninitialized(Num);
			Ctx.Items.SetUnconstructed();
		}
		
		Ctx.Items.Set(Array.GetData(), Ctx.Request.NumTotal());
	}

	virtual void ReadItems(FSaveRangeContext& Ctx) const override
	{
		const ArrayType& Array = Ctx.Request.GetRange<ArrayType>();
		Ctx.Items.SetAll(Array.GetData(), static_cast<uint64>(Array.Num()));
	}
};

//////////////////////////////////////////////////////////////////////////

template<class StringType>
struct TStringBinding : ILeafRangeBinding
{
	using SizeType = int32;
	using ItemType = char8_t;
	using CharType = typename StringType::ElementType;
	using ILeafRangeBinding::ILeafRangeBinding;
	inline static constexpr std::string_view RangeBindName = TTypename<StringType>::RangeBindName;
	
	virtual void SaveLeaves(const void* Range, FLeafRangeAllocator& Out) const override
	{
		const StringType& SrcArray = *static_cast<const StringType*>(Range);
		const CharType* Src = GetData(SrcArray);
		int32 SrcLen = GetNum(SrcArray);
		if (SrcLen <= 0)
		{
		}
		else if constexpr (sizeof(CharType) == sizeof(char8_t))
		{
			char8_t* Utf8 = Out.AllocateRange<char8_t>(SrcLen);
			FMemory::Memcpy(Utf8, Src, SrcLen);
		}
		else
		{
			int32 Utf8Len = FPlatformString::ConvertedLength<UTF8CHAR>(Src, SrcLen);
			char8_t* Utf8 = Out.AllocateRange<char8_t>(Utf8Len);
			if (Utf8Len == SrcLen)
			{
				for (int32 Idx = 0; Idx < SrcLen; ++Idx)
				{
					Utf8[Idx] = static_cast<char8_t>(Src[Idx]);
				}
			}
			else
			{
				UTF8CHAR* Utf8End = FPlatformString::Convert(reinterpret_cast<UTF8CHAR*>(Utf8), Utf8Len, Src, SrcLen);	
				check((char8_t*)Utf8End - Utf8 == Utf8Len);
			}
		}
	}

	virtual void LoadLeaves(void* Range, FLeafRangeLoadView Items) const override
	{
		StringType& Dst = *static_cast<StringType*>(Range);
		TRangeView<UTF8CHAR> Utf8 = Items.As<UTF8CHAR>();
		int32 SrcLen = IntCastChecked<int32>(Utf8.Num());
		if (SrcLen == 0)
		{
			Dst.Reset();
		}
		else
		{
			Dst.AssignRange(Utf8.begin(), SrcLen, EAllowShrinking::No);
		}
	}

	virtual bool DiffLeaves(const void* RangeA, const void* RangeB) const override
	{
		const StringType& A = *static_cast<const StringType*>(RangeA);
		const StringType& B = *static_cast<const StringType*>(RangeB);
		// Case-sensitive unnormalized comparison
		return Diff(A.Len(), B.Len(), GetData(A), GetData(B), sizeof(CharType));
	}
};

//////////////////////////////////////////////////////////////////////////

template <typename T>
struct TUniquePtrBinding : IItemRangeBinding
{
	using SizeType = bool;
	using ItemType = T;
	using IItemRangeBinding::IItemRangeBinding;
	inline static constexpr std::string_view RangeBindName = "UEUniquePtr";

	virtual void MakeItems(FLoadRangeContext& Ctx) const override
	{
		TUniquePtr<T>& Ptr = Ctx.Request.GetRange<TUniquePtr<T>>();
		
		if (Ctx.Request.NumTotal() == 0)
		{
			Ptr.Reset();
			return;
		}
		
		// Items are allocated with FMemory::Malloc, recreated in place and freed with delete
		static_assert(!requires { T::operator new(sizeof(T)); }, "Class-specific operator new support not implemented");
		static_assert(!requires (void* P) { T::operator delete(P); }, "Class-specific operator delete support not implemented");
		static_assert(!requires (void* P) { T::operator delete(P, sizeof(T)); }, "Class-specific operator delete support not implemented");

		// Recreate preexisting items, since struct items may omit members that equal their default
		if (Ptr)
		{
			Ptr.Get()->~T();
		}
		else
		{
			Ptr.Reset(static_cast<T*>(FMemory::Malloc(sizeof(T), alignof(T))));
		}
		
		if constexpr (std::is_default_constructible_v<T>)
		{
			// Zero first like the storage of the default instance, a user-provided constructor might not initialize all members
			FMemory::Memzero(Ptr.Get(), sizeof(T));
			new (Ptr.Get()) T();
		}
		else
		{
			Ctx.Items.SetUnconstructed();
		}
		
		Ctx.Items.Set(Ptr.Get(), 1);
	}

	virtual void ReadItems(FSaveRangeContext& Ctx) const override
	{
		const TUniquePtr<T>& Ptr = Ctx.Request.GetRange<TUniquePtr<T>>();
		Ctx.Items.SetAll(Ptr.Get(), Ptr ? 1 : 0);
	}
};

//////////////////////////////////////////////////////////////////////////

template <typename T>
struct TOptionalBinding : IItemRangeBinding
{
	using SizeType = bool;
	using ItemType = T;
	using IItemRangeBinding::IItemRangeBinding;
	inline static constexpr std::string_view RangeBindName = "UEOptional";

	virtual void MakeItems(FLoadRangeContext& Ctx) const override
	{
		TOptional<T>& Opt = Ctx.Request.GetRange<TOptional<T>>();

		if (Ctx.Request.NumTotal() == 0)
		{
			Opt.Reset();
			return;
		}
		
		Ctx.Items.Set(reinterpret_cast<T*>(&Opt), 1);

		if constexpr (std::is_default_constructible_v<T>)
		{
			Opt.Emplace();
		}
		else
		{
			Opt.Reset();
			Ctx.Items.SetUnconstructed();
			// Intrusive optionals are marked set when T is constructed
			MarkSetIfNonIntrusive(Opt);
		}
	}

	virtual void ReadItems(FSaveRangeContext& Ctx) const override
	{
		const TOptional<T>& Opt = Ctx.Request.GetRange<TOptional<T>>();
		check(!Opt || reinterpret_cast<const T*>(&Opt) == &Opt.GetValue());
		Ctx.Items.SetAll(reinterpret_cast<const T*>(Opt ? &Opt : nullptr), Opt ? 1 : 0);
	}

	static void MarkSetIfNonIntrusive(TOptional<T>& Opt) requires (HasIntrusiveUnsetOptionalState<T>()) {}
	static void MarkSetIfNonIntrusive(TOptional<T>& Opt)
	{
		// Matches FOptionalPropertyLayout::GetIsSetPointer
		*reinterpret_cast<bool*>(reinterpret_cast<T*>(&Opt) + 1) = true;
	}
};

//////////////////////////////////////////////////////////////////////////

template <typename T, typename KeyFuncs, typename SetAllocator>
struct TSetBinding : IItemRangeBinding
{
	using SizeType = int32;
	using ItemType = T;
	using SetType = TSet<T, KeyFuncs, SetAllocator>;
	using IItemRangeBinding::IItemRangeBinding;
	inline static constexpr std::string_view RangeBindName = TTypename<SetType>::RangeBindName;

	virtual void MakeItems(FLoadRangeContext& Ctx) const override
	{
		SetType& Set = Ctx.Request.GetRange<SetType>();
		SizeType Num = static_cast<SizeType>(Ctx.Request.NumTotal());

		static constexpr bool bAllocate = sizeof(T) > sizeof(FLoadRangeContext::Scratch);
		static constexpr uint64 MaxItems = bAllocate ? 1 : sizeof(FLoadRangeContext::Scratch) / SIZE_T(sizeof(T));
		
		if (Ctx.Request.IsFirstCall())
		{
			Set.Reset();

			if (uint64 NumRequested = Ctx.Request.NumTotal())
			{
				Set.Reserve(IntCastChecked<int32>(NumRequested));

				// Create temporary buffer
				uint64 NumTmp = FMath::Min(MaxItems, NumRequested);
				void* Tmp = bAllocate ? FMemory::Malloc(sizeof(T)) : Ctx.Scratch;
				Ctx.Items.Set(Tmp, NumTmp, sizeof(T));
				if constexpr (std::is_default_constructible_v<T>)
				{
					for (T* It = static_cast<T*>(Tmp), *End = It + NumTmp; It != End; ++It)
					{
						::new (It) T;
					}
				}
				else
				{
					Ctx.Items.SetUnconstructed();
				}

				Ctx.Items.RequestFinalCall();
			}
		}
		else
		{
			// Add items that have been loaded
			TArrayView<T> Tmp = Ctx.Items.Get<T>();
			for (T& Item : Tmp)
			{
				Set.Emplace(MoveTemp(Item));
			}

			if (Ctx.Request.IsFinalCall())
			{
				// Destroy and free temporaries
				uint64 NumTmp = FMath::Min(MaxItems, Ctx.Request.NumTotal());
				for (T& Item : MakeArrayView(Tmp.GetData(), IntCastChecked<typename decltype(Tmp)::SizeType>(NumTmp)))
				{
					Item.~T();
				}
				if constexpr (bAllocate)
				{
					FMemory::Free(Tmp.GetData());
				}	
			}
			else
			{
				check(Ctx.Items.Get<T>().Num());
				Ctx.Items.UpdateNum(FMath::Min(static_cast<uint64>(Tmp.Num()), Ctx.Request.NumMore()));
			}
		}
	}

#if UE_USE_COMPACT_SET_AS_DEFAULT
	virtual void ReadItems(FSaveRangeContext& Ctx) const override
	{
		// TSet doesn't provide ArrayView() in order to maintain API compatibility with sparse sets, so use the backdoor
		const TArrayView<const T> SetData = TCompactSetPrivateFriend::ArrayView(Ctx.Request.GetRange<SetType>());
		Ctx.Items.SetAll(SetData.GetData(), SetData.Num());
	}
#else
	virtual void ReadItems(FSaveRangeContext& Ctx) const override
	{
		static_assert(offsetof(TSparseSetElement<T>, Value) == 0);
		const TSparseArray<TSparseSetElement<T>>& Elems = Ctx.Request.GetRange<TSparseArray<TSparseSetElement<T>>>();

		if (Elems.IsEmpty())
		{
			Ctx.Items.SetAll(nullptr, 0, sizeof(TSparseSetElement<T>));
		}
		else if (FExistingItemSlice LastRead = Ctx.Items.Slice)
		{
			// Continue partial response
			const TSparseSetElement<T>* NextElem = static_cast<const TSparseSetElement<T>*>(LastRead.Data) + LastRead.Num + /* skip known invalid */ 1;
			Ctx.Items.Slice = GetContiguousSlice(Elems.PointerToIndex(NextElem), Elems);
		}
		else if (Elems.IsCompact())
		{
			Ctx.Items.SetAll(&Elems[0], Elems.Num());
		}
		else
		{
			// Start partial response
			Ctx.Items.NumTotal = Elems.Num();
			Ctx.Items.Stride = sizeof(TSparseSetElement<T>);
			Ctx.Items.Slice = GetContiguousSlice(0, Elems);
		}
	}

	static FExistingItemSlice GetContiguousSlice(int32 Idx, const TSparseArray<TSparseSetElement<T>>& Elems)
	{
		int32 Num = 1;
		for (;!Elems.IsValidIndex(Idx); ++Idx) {}
		for (; Elems.IsValidIndex(Idx + Num); ++Num) {}
		return { &Elems[Idx], static_cast<uint64>(Num) };
	}
#endif
};

//////////////////////////////////////////////////////////////////////////

// Only used for non-default constructible pairs
template <typename K, typename V>
struct TPairBinding : ICustomBinding
{
	using Type = TPair<K,V>;

	template<class Ids>
	TPairBinding(TCustomSpecifier<Ids, 2>& Spec)
	: MemberIds{Ids::IndexMember("Key"), Ids::IndexMember("Value")}
	, Key(Spec, { MemberIds[0] })
	, Value(Spec, { MemberIds[1] })
	{
		Spec.SetMembers(Key.SpecMember(), Value.SpecMember());
	}

	inline void Save(FMemberBuilder& Dst, const TPair<K,V>& Src, const Type* Default, const FSaveContext& Ctx) const
	{
		Dst.Add(MemberIds[0], Key.SaveMember(Src.Key, Ctx));
		Dst.Add(MemberIds[1], Value.SaveMember(Src.Value, Ctx));
	}
		
	inline void Load(TPair<K,V>& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
	{
		FMemberLoader Members(Src);
		check(Members.PeekName() == MemberIds[0]);
		if (Method == ECustomLoadMethod::Construct)
		{
			Key.ConstructAndLoadMember(/* out */ &Dst.Key, /* in-out */ Members);
			Value.ConstructAndLoadMember(/* out */ &Dst.Value, /* in-out */ Members);		
		}
		else
		{
			Key.LoadMember(/* out */ Dst.Key, /* in-out */ Members);
			Value.LoadMember(/* out */ Dst.Value, /* in-out */ Members);				
		}
	}

	template<typename ContextType>
	bool Diff(const TPair<K,V>& A, const TPair<K,V>& B, ContextType& Ctx) const
	{
		return Key.DiffMember(A.Key, B.Key, MemberIds[0], Ctx) || 
			Value.DiffMember(A.Value, B.Value, MemberIds[1], Ctx);
	}

	const FMemberId				MemberIds[2];
	const TMemberSerializer<K>	Key;
	const TMemberSerializer<V>	Value;
};

//////////////////////////////////////////////////////////////////////////

template <typename K, typename V, typename SetAllocator, typename KeyFuncs>
struct TMapBinding : public TSetBinding<TPair<K, V>, KeyFuncs, SetAllocator>
{
	using MapType = TMap<K, V, SetAllocator, KeyFuncs>;
	using Super = TSetBinding<TPair<K, V>, KeyFuncs, SetAllocator>;
	using Super::Super;
	inline static constexpr std::string_view RangeBindName = TTypename<MapType>::RangeBindName;
};

//////////////////////////////////////////////////////////////////////////

struct FTransformBindingBase
{
	const FMemberId					MemberIds[3];
	const FDualStructId				VectorId;
	const FDualStructId				QuatId;
	const FPredeclaration			VectorDeclaration;
	const FPredeclaration			QuatDeclaration;

	UE_API FTransformBindingBase(FPredeclarations& Predeclarations, FDualStructId InVectorId, FDualStructId InQuatId, FMemberId (*IndexMember)(FAnsiStringView));
};

struct FTransformBinding : ICustomBinding, FTransformBindingBase
{
	using Type = FTransform;
	enum class EMember : uint8 { Translate, Rotate, Scale };

	template<class Ids>
	FTransformBinding(TCustomSpecifier<Ids, 3>& Spec)
	: FTransformBindingBase(Spec.Predeclarations, GetStructId<Ids, FVector>(), GetStructId<Ids, FQuat>(), &Ids::IndexMember)
	{
		Spec.SetMembers(VectorId, QuatId, VectorId);
	}
	
	UE_API void	Save(FMemberBuilder& Dst, const FTransform& Src, const FTransform* Default, const FSaveContext& Context) const;
	UE_API void	Load(FTransform& Dst, FStructLoadView Src, ECustomLoadMethod Method) const;
	UE_API bool Diff(const FTransform& A, const FTransform& B, FDiffContext& Ctx) const;
	inline static  bool Diff(const FTransform& A, const FTransform& B, const FBindContext&) { return !A.Equals(B, 0.0); }
	virtual void InitCustom(void* Dst) const override { ::new (Dst) FTransform(); }
};

//////////////////////////////////////////////////////////////////////////

struct FGuidBinding : ICustomBinding
{
	using Type = FGuid;
	const FMemberId MemberIds[4];
	
	template<class Ids>
	FGuidBinding(TCustomSpecifier<Ids, 4>& Spec)
	: MemberIds{Ids::IndexMember("A"), Ids::IndexMember("B"), Ids::IndexMember("C"), Ids::IndexMember("D")}
	{
		Spec.FillMembers(SpecHex32);
	}

	UE_API void			Save(FMemberBuilder& Dst, const FGuid& Src, const FGuid* Default, const FSaveContext&) const;
	inline static void	Plan(FMemcpyLoadPlan& Out) { Out.Size = sizeof(Type); }
	inline static bool	Diff(FGuid A, FGuid B, const FBindContext&) { return A != B; }
};

//////////////////////////////////////////////////////////////////////////

struct FColorBinding : ICustomBinding
{
	using Type = FColor;
	const FMemberId MemberIds[4];

	template<class Ids>
	FColorBinding(TCustomSpecifier<Ids, 4>& Spec)
	: MemberIds{Ids::IndexMember("B"), Ids::IndexMember("G"), Ids::IndexMember("R"), Ids::IndexMember("A")}
	{
		Spec.FillMembers(Specify<decltype(FColor::R)>());
	}
	
	UE_API void			Save(FMemberBuilder& Dst, const FColor& Src, const FColor* Default, const FSaveContext&) const;
	inline static void	Plan(FMemcpyLoadPlan& Out) { Out.Size = sizeof(Type); }
	inline static bool	Diff(FColor A, FColor B, const FBindContext&) { return A != B; }
};

//////////////////////////////////////////////////////////////////////////

struct FLinearColorBinding : ICustomBinding
{
	using Type = FLinearColor;
	const FMemberId MemberIds[4];

	template<class Ids>
	FLinearColorBinding(TCustomSpecifier<Ids, 4>& Spec)
	: MemberIds{Ids::IndexMember("R"), Ids::IndexMember("G"), Ids::IndexMember("B"), Ids::IndexMember("A")}
	{
		Spec.FillMembers(Specify<decltype(FLinearColor::R)>());
	}
	
	UE_API void			Save(FMemberBuilder& Dst, const FLinearColor& Src, const FLinearColor* Default, const FSaveContext&) const;
	inline static void	Plan(FMemcpyLoadPlan& Out) { Out.Size = sizeof(Type); }
	inline static bool	Diff(FLinearColor A, FLinearColor B, const FBindContext&) { return A != B; }
};

//////////////////////////////////////////////////////////////////////////

struct FFrameNumberBinding : ICustomBinding
{
	using Type = FFrameNumber;
	const FMemberId MemberIds[1];

	template<class Ids>
	FFrameNumberBinding(TCustomSpecifier<Ids, 1>& Spec)
	: MemberIds{Ids::IndexMember("Value")}
	{
		Spec.Members[0] = SpecS32;
	}

	inline void			Save(FMemberBuilder& Dst, const FFrameNumber& Src, const FFrameNumber*, const FSaveContext&) const { Dst.Add(MemberIds[0], Src.Value); }
	inline static void	Plan(FMemcpyLoadPlan& Out) { Out.Size = sizeof(Type); }
	inline static bool	Diff(FFrameNumber A, FFrameNumber B, const FBindContext&) { return A != B; }
};

//////////////////////////////////////////////////////////////////////////

struct FBaseDeltaBinding
{
	enum class EOp { Assign, Remove, Insert };
	FMemberId MemberIds[3];
	FMemberId AssignId() const { return MemberIds[(uint32)EOp::Assign]; }
	FMemberId RemoveId() const { return MemberIds[(uint32)EOp::Remove]; }
	FMemberId InsertId() const { return MemberIds[(uint32)EOp::Insert]; }

	template<class Ids>
	FBaseDeltaBinding(TInit<Ids>)
	: MemberIds{Ids::IndexMember("Assign"), Ids::IndexMember("Remove"), Ids::IndexMember("Insert")}
	{}

	template<class Ids>	
	static FBaseDeltaBinding Cache()
	{
		static FBaseDeltaBinding Out(TInit<Ids>{});
		return Out;
	}
};

template <typename SetType, typename KeyType>
struct TBaseDeltaBinding : ICustomBinding, FBaseDeltaBinding
{
	using Type = SetType;
	using ElemType = typename SetType::ElementType;
	static constexpr ESizeType MaxSize = ESizeType::S32;
	static constexpr bool bIsSet = std::is_same_v<KeyType, ElemType>;
	
	const TMemberSerializer<ElemType> Elems;

	template<class Ids>
	TBaseDeltaBinding(TCustomInit<Ids>& Init)
	: FBaseDeltaBinding(FBaseDeltaBinding::Cache<Ids>())
	, Elems(Init, bIsSet ? MakeArrayView(MemberIds) : MakeArrayView({AssignId(), InsertId()}))
	{}

	template<typename KeyOrElemType>
	static const KeyOrElemType& Get(const ElemType& Elem)
	{
		if constexpr (std::is_same_v<KeyOrElemType, ElemType>)
		{
			return Elem;
		}
		else
		{
			return Elem.Key;
		}
	}

	// @param HasElem checks if a set or map contains an identical element
	template<class ElemSerializerType, typename HasElemType>
	inline void SaveDelta(FMemberBuilder& Dst, const SetType& Src, const SetType* Default, const FSaveContext& Ctx, const ElemSerializerType& ElemSerializer, const TMemberSerializer<KeyType>& Keys, HasElemType&& HasElem) const
	{
		// Keys and set elements are never delta-saved
		const FSaveContext NoDefaults = Ctx.WithoutDefaults();
		const FSaveContext& ElemCtx = bIsSet ? NoDefaults : Ctx;

		if (!Default)
		{
			Dst.AddRange(AssignId(), SaveAll(Src, ElemSerializer, ElemCtx));
		}
		else if (Default->IsEmpty())
		{
			checkf(!Src.IsEmpty(), TEXT("SaveDelta call with default implies a diff, but both were empty"));
			Dst.AddRange(InsertId(), SaveAll(Src, ElemSerializer, ElemCtx));
		}
		else if (Src.IsEmpty())
		{
			Dst.AddRange(RemoveId(), SaveAll(*Default, Keys, NoDefaults));
		}
		else // Neither are empty
		{
			TBitArray<> RemoveSubset(false, Default->GetMaxIndex());
			for (auto It = Default->CreateConstIterator(); It; ++It)
			{
				RemoveSubset[It.GetId().AsInteger()] = !Src.Contains(Get<KeyType>(*It));
			}
			if (RemoveSubset.Find(true) != INDEX_NONE)
			{
				Dst.AddRange(RemoveId(), SaveSome(*Default, RemoveSubset, Keys, NoDefaults));
			}

			TBitArray<> InsertSubset(false, Src.GetMaxIndex());
			for (auto It = Src.CreateConstIterator(); It; ++It)
			{
				InsertSubset[It.GetId().AsInteger()] = !HasElem(*Default, *It);
			}
			if (InsertSubset.Find(true) != INDEX_NONE)
			{
				Dst.AddRange(InsertId(), SaveSome(Src, InsertSubset, ElemSerializer, ElemCtx));
			}
			
			checkf(!Dst.IsEmpty(), TEXT("SaveDelta call with default implies a diff, but found nothing to remove or insert"));
		}
	}

	template<class SerializerType>
	FTypedRange SaveAll(const SetType& Set, const SerializerType& Schema, const FSaveContext& Ctx) const
	{
		if (Set.IsEmpty())
		{
			return { Schema.MakeRangeType(MaxSize), nullptr };
		}

		TRangeSaver<SerializerType> Items(Ctx, static_cast<uint64>(Set.Num()), Schema);
		for (const ElemType& Elem : Set)
		{
			Items.AddItem(Get<typename SerializerType::ItemType>(Elem));
		}
		return Items.Finalize(MaxSize);
	}
	
	template<class SerializerType>
	FTypedRange SaveSome(const SetType& Set, const TBitArray<>& Subset, const SerializerType& Schema, const FSaveContext& Ctx) const
	{
		TRangeSaver<SerializerType> Items(Ctx, Subset.CountSetBits(), Schema);
		for (int32 Idx = 0, Max = Set.GetMaxIndex(); Idx < Max; ++Idx)
		{
			if (Subset[Idx])
			{
				const ElemType& Elem = Set.Get(FSetElementId::FromInteger(Idx));
				Items.AddItem(Get<typename SerializerType::ItemType>(Elem));
			}
		}
		return Items.Finalize(MaxSize);
	}

	inline void LoadDelta(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method, const TMemberSerializer<KeyType>& Keys) const
	{
		FMemberLoader Members(Src);

		if (Method == ECustomLoadMethod::Construct)
		{
			::new (&Dst) SetType;
		}

		FOptionalMemberId Name = Members.PeekName();
		if (Name == AssignId())
		{
			if (Method != ECustomLoadMethod::Construct)
			{
				Dst.Reset();
			}
			FRangeLoadView Items = Members.GrabRange();
			if (!Items.IsEmpty())
			{
				ApplyItems<EOp::Insert, ElemType>(Dst, Items, Elems);
			}
		}
		else if (Name == InsertId())
		{
			ApplyItems<EOp::Insert, ElemType>(Dst, Members.GrabRange(), Elems);
		}
		else
		{
			check(Name == RemoveId());
			ApplyItems<EOp::Remove, KeyType>(Dst, Members.GrabRange(), Keys);
			if (Members.HasMore())
			{
				check(Members.PeekNameUnchecked() == InsertId());
				ApplyItems<EOp::Insert, ElemType>(Dst, Members.GrabRange(), Elems);
			}
		}

		check(!Members.HasMore());
	}

	template<EOp Op, typename T>
	void ApplyItems(SetType& Out, FRangeLoadView Items, const TMemberSerializer<T>& Schema) const
	{
		check(!Items.IsEmpty());
 
		if constexpr (Op == EOp::Insert && !LeafType<T>)
		{
			Out.Reserve(static_cast<int32>(Items.Num()));
		}

		if constexpr (LeafType<T>)
		{
			ApplyLeaves<Op, T>(Out, Items.AsLeaves());
		}
		else if constexpr (TMemberSerializer<T>::Kind == EMemberKind::Struct)
		{
			ApplyStructs<Op, T>(Out, Items.AsStructs());
		}
		else
		{
			ApplyRanges<Op, T>(Out, Items.AsRanges(), Schema);
		}
	}

	template<EOp Op, typename T>
	void ApplyLeaves(SetType& Out, FLeafRangeLoadView Items) const requires (Op == EOp::Insert && !std::is_same_v<T, bool>)
	{
		Out.Append(MakeArrayView(Items.As<T>()));
	}

	template<EOp Op, typename T>
	void ApplyLeaves(SetType& Out, FLeafRangeLoadView Items) const
	{
		for (T Item : Items.As<T>())
		{
			ApplyItem<Op>(Out, Item);
		}
	}

	template<EOp Op, typename T>
	void ApplyRanges(SetType& Out, FNestedRangeLoadView Items, const TMemberSerializer<T>& Schema) const
	{
		static_assert(std::is_default_constructible_v<T>, "Ranges must be default-constructible");

		TConstArrayView<FRangeBinding> Bindings(Schema.Bindings, Schema.NumRanges);
		for (FRangeLoadView Item : Items)
		{
			T Tmp;
			LoadRange(&Tmp, Item, Bindings);
			ApplyItem<Op>(Out, MoveTemp(Tmp));
		}
	}
	
	template<EOp Op, typename T>
	void ApplyStructs(SetType& Out, FStructRangeLoadView Items) const
	{
		for (FStructLoadView Item : Items)
		{
			if constexpr (std::is_default_constructible_v<T>)
			{
				T Tmp{};
				LoadStruct(&Tmp, Item);
				ApplyItem<Op>(Out, MoveTemp(Tmp));
			}
			else
			{
				static_assert(sizeof(T) <= 128, "Switch to e.g. TArray<uint8, TInlineAllocator<32>> + SetNumInitialized(sizeof(T) + over-alignment) + AlignPtr(GetData(), alignof(T))");
				alignas(T) uint8 Buffer[sizeof(T)];
				ConstructAndLoadStruct(Buffer, Item);
				T& Tmp = *reinterpret_cast<T*>(Buffer);
				ApplyItem<Op>(Out, MoveTemp(Tmp));
				Tmp.~T();
			}
		}
	}
	
	template<EOp Op, typename T>
	void ApplyItem(SetType& Out, T&& Item) const
	{
		if constexpr (Op == EOp::Insert)
		{
			Out.Add(MoveTemp(Item));
		}
		else
		{
			Out.Remove(Item);
		}
	}

	// @param HasElem checks if a set or map contains an identical element
	template<typename HasElemType>
	inline static bool DiffElems(const Type& As, const Type& Bs, HasElemType&& HasElem)
	{
		if (As.Num() != Bs.Num())
		{
			return true;
		}

		for (const ElemType& A : As)
		{
			if (!HasElem(Bs, A))
			{
				return true;
			}
		}

		return false;
	}
};

template <typename T, typename KeyFuncs, typename SetAllocator>
struct TSetDeltaBinding : TBaseDeltaBinding<TSet<T, KeyFuncs, SetAllocator>, T>
{
	using SetType = TSet<T, KeyFuncs, SetAllocator>;
	using Super = TBaseDeltaBinding<SetType, T>;
		
	template<class Ids>
	TSetDeltaBinding(TCustomSpecifier<Ids, 3>& Spec)
	: Super(Spec)
	{
		// Assign, Remove and Insert elements
		Spec.FillMembers(FMemberSpec(Super::MaxSize, Super::Elems.SpecMember()));
	}

	inline void Save(FMemberBuilder& Dst, const SetType& Src, const SetType* Default, const FSaveContext& Ctx) const
	{
		Super::SaveDelta(Dst, Src, Default, Ctx, Super::Elems, /* Keys */ Super::Elems, HasElem);
	}

	inline void Load(SetType& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
	{
		Super::LoadDelta(Dst, Src, Method, /* Keys */ Super::Elems);
	}

	inline static bool Diff(const SetType& A, const SetType& B, const FBindContext&)
	{
		return Super::DiffElems(A, B, HasElem);
	}

	inline static bool HasElem(const SetType& Set, const T& Elem)
	{
		return Set.Contains(Elem);
	}
};

template <typename K, typename V, typename SetAllocator, typename KeyFuncs>
struct TMapDeltaBinding : TBaseDeltaBinding<TMap<K, V, SetAllocator, KeyFuncs>, K>
{
	using MapType = TMap<K, V, SetAllocator, KeyFuncs>;
	using Super = TBaseDeltaBinding<MapType, K>;
	
	const TMemberSerializer<K> Keys;
	const TMemberSerializer<V> Values;
	const FMemberId PairIds[2];
	const FPredeclaration PairDeclaration;

	template<class Ids>
	TMapDeltaBinding(TCustomSpecifier<Ids, 3>& Spec)
	: Super(Spec)
	, Keys(Spec, {FBaseDeltaBinding::RemoveId()})
	, Values(Spec, {})
	, PairIds{Ids::IndexMember("Key"), Ids::IndexMember("Value")}
	, PairDeclaration(PredeclarePair(Spec.Predeclarations))
	{
		// Assign and Insert pairs, Remove keys
		Spec.Members[(uint32)FBaseDeltaBinding::EOp::Assign] = FMemberSpec(Super::MaxSize, Super::Elems.SpecMember());
		Spec.Members[(uint32)FBaseDeltaBinding::EOp::Remove] = FMemberSpec(Super::MaxSize, Keys.SpecMember());
		Spec.Members[(uint32)FBaseDeltaBinding::EOp::Insert] = FMemberSpec(Super::MaxSize, Super::Elems.SpecMember());
	}
		
	FPredeclaration PredeclarePair(FPredeclarations& Predeclarations) const
	{
		const FMemberSpec Types[] = {Keys.SpecMember(), Values.SpecMember()};
		return FPredeclaration(Predeclarations, {Super::Elems.DeclId, NoId, 0, EMemberPresence::RequireAll, PairIds, Types});
	}

	inline void Save(FMemberBuilder& Dst, const MapType& Src, const MapType* Default, const FSaveContext& Ctx) const
	{
		Super::SaveDelta(Dst, Src, Default, Ctx, FPairSerializer(*this, Ctx), Keys, HasPair(Ctx));
	}

	// Saves pairs like FMapPropertyBinding, only values are delta-saved
	struct FPairSerializer
	{
		using ItemType = TPair<K, V>;
		using BuiltItemType = FBuiltStruct*;
		static constexpr bool bStructValues = TMemberSerializer<V>::Kind == EMemberKind::Struct;

		const TMapDeltaBinding&				Map;
		const FSaveContext					NoDefaults;
		mutable TOptional<const void*>		ValueDefault;

		FPairSerializer(const TMapDeltaBinding& InMap, const FSaveContext& Ctx)
		: Map(InMap)
		, NoDefaults(Ctx.WithoutDefaults())
		{}

		FDeepMemberType MakeRangeType(ESizeType Max) const
		{
			return Map.Elems.MakeRangeType(Max);
		}

		FBuiltStruct* SaveItem(const TPair<K, V>& Pair, const FSaveContext& Ctx) const
		{
			FMemberBuilder Out;
			Out.Add(Map.PairIds[0], Map.Keys.SaveMember(Pair.Key, NoDefaults));
			if constexpr (bStructValues)
			{
				if (!ValueDefault.IsSet())
				{
					ValueDefault = Ctx.Defaults ? Ctx.Defaults->Find(Map.Values.BindId) : nullptr;
				}
				Out.AddStruct(Map.PairIds[1], Map.Values.BindId, SaveStructDelta(&Pair.Value, FBaseline(ValueDefault.GetValue()), Map.Values.BindId, Ctx));
			}
			else
			{
				Out.Add(Map.PairIds[1], Map.Values.SaveMember(Pair.Value, Ctx));
			}
			return Out.BuildAndReset(Ctx.Scratch, *Map.PairDeclaration, Ctx.GetDebug());
		}
	};

	inline void Load(MapType& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
	{
		Super::LoadDelta(Dst, Src, Method, Keys);
	}

	inline bool Diff(const MapType& A, const MapType& B, const FBindContext& Ctx) const
	{
		return Super::DiffElems(A, B, HasPair(Ctx));
	}

	// Keys are compared by KeyFuncs and values by their bindings, which unlike operator== always exist
	inline auto HasPair(const FBindContext& Ctx) const
	{
		return [this, &Ctx](const MapType& Map, const TPair<K, V>& Pair)
		{
			const V* Value = Map.Find(Pair.Key);
			return Value && !Values.DiffMember(*Value, Pair.Value, FBaseDeltaBinding::InsertId(), Ctx);
		};
	}
};

template <typename T, typename... Ts>
struct TVariantMemberSerializer
{
	using Type = TVariant<Ts...>;
	using TSerializers = std::tuple<TMemberSerializer<Ts>...>;

	static FTypedValue SaveMember(const Type& Src, const TSerializers& Serializers, const FSaveContext& Ctx)
	{
		return std::get<TMemberSerializer<T>>(Serializers).SaveMember(Src.template Get<T>(), Ctx);
	}

	static void LoadMember(Type& Dst, const TSerializers& Serializers, FMemberLoader& Members)
	{
		new (&Dst) Type(::UE::Core::Private::TUninitializedType<T>());
		std::get<TMemberSerializer<T>>(Serializers).ConstructAndLoadMember(&Dst.template Get<T>(), Members);
	}

	template<typename ContextType>
	static bool DiffMember(const Type& A, const Type& B, const TSerializers& Serializers, FMemberId MemberId, ContextType& Ctx)
	{
		check(A.GetIndex() == B.GetIndex());
		return std::get<TMemberSerializer<T>>(Serializers).DiffMember(A.template Get<T>(), B.template Get<T>(), MemberId, Ctx);
	}
};

template <typename... Ts>
struct TVariantMemberFunctions
{
	using Type = TVariant<Ts...>;
	using TSerializers = std::tuple<TMemberSerializer<Ts>...>;

	FTypedValue(*SaveMember)(const Type&, const TSerializers&, const FSaveContext&);
	void(*LoadMember)(Type&, const TSerializers&, FMemberLoader&);
	bool(*DiffMember)(const Type&, const Type&, const TSerializers&, FMemberId, const FBindContext&);
	bool(*DiffAndTrackMember)(const Type&, const Type&, const TSerializers&, FMemberId, FDiffContext&);
};

template <typename... Ts>
struct TVariantBinding : ICustomBinding
{
	using Type = TVariant<Ts...>;
	using TSerializers = std::tuple<TMemberSerializer<Ts>...>;
	static constexpr uint32 N = sizeof...(Ts);

	const FMemberId MemberIds[N];
	const TSerializers Serializers;
	static constexpr TVariantMemberFunctions<Ts...> Functions[N] = {{
		&TVariantMemberSerializer<Ts,Ts...>::SaveMember,
		&TVariantMemberSerializer<Ts,Ts...>::LoadMember,
		&TVariantMemberSerializer<Ts,Ts...>::DiffMember,
		&TVariantMemberSerializer<Ts,Ts...>::DiffMember}...};

	template<class Ids>
	TVariantBinding(TCustomSpecifier<Ids, N>& Spec)
	: MemberIds{Ids::IndexNumeral(::UE::Core::Private::TParameterPackTypeIndex<Ts, Ts...>::Value)...}
	, Serializers{{Spec, MakeArrayView({MemberIds[::UE::Core::Private::TParameterPackTypeIndex<Ts, Ts...>::Value]})}...}
	{
		Spec.SetMembers(std::get<TMemberSerializer<Ts>>(Serializers).SpecMember()...);
	}

	void Save(FMemberBuilder& Dst, const Type& Src, const Type* Default, const FSaveContext& Ctx) const
	{
		uint8 MemberIdx = IntCastChecked<uint8>(Src.GetIndex());
		check(MemberIdx < UE_ARRAY_COUNT(Functions));
		FTypedValue Value = Functions[MemberIdx].SaveMember(Src, Serializers, Ctx);
		Dst.Add(MemberIds[MemberIdx], Value);
	}

	void Load(Type& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
	{
		FMemberLoader Members(Src);
		const FMemberId* DeclaredName = Algo::Find(MemberIds, Members.PeekName());
		check(DeclaredName);
		uint8 MemberIdx = IntCastChecked<uint8>(DeclaredName - &MemberIds[0]);
		check(MemberIdx < UE_ARRAY_COUNT(Functions));
		if (Method == ECustomLoadMethod::Assign)
		{
			Dst.~Type();
		}
		Functions[MemberIdx].LoadMember(Dst, Serializers, Members);
	}

	bool Diff(const Type& A, const Type& B, const FBindContext& Ctx) const
	{
		uint8 MemberIdx = IntCastChecked<uint8>(A.GetIndex());
		check(MemberIdx < UE_ARRAY_COUNT(Functions));
		if (MemberIdx != B.GetIndex())
		{
			return true;
		}
		return Functions[MemberIdx].DiffMember(A, B, Serializers, MemberIds[MemberIdx], Ctx);
	}

	bool Diff(const Type& A, const Type& B, FDiffContext& Ctx) const
	{
		uint8 MemberIdx = IntCastChecked<uint8>(A.GetIndex());
		check(MemberIdx < UE_ARRAY_COUNT(Functions));
		if (MemberIdx != B.GetIndex())
		{
			return true;
		}
		return Functions[MemberIdx].DiffAndTrackMember(A, B, Serializers, MemberIds[MemberIdx], Ctx);
	}
};

template <typename T>
struct TRangeCustomBinding : ICustomBinding
{
	using Type = TRange<T>;
	using BoundType = TRangeBound<T>;
	using EBoundType = ERangeBoundTypes::Type;
	static constexpr EMemberPresence Occupancy = EMemberPresence::RequireAll;
	// Bind as byte to match TEnumAsByte<ERangeBoundTypes::Type>
	static constexpr FUnpackedLeafType BoundTypeLeaf{ELeafType::Enum, ELeafWidth::B8};

	template<class Ids>
	TRangeCustomBinding(TCustomSpecifier<Ids, 4>& Spec)
	: MemberIds{Ids::IndexMember("LowerBound"), Ids::IndexMember("UpperBound"), Ids::IndexMember("LowerType"), Ids::IndexMember("UpperType")}
	, Values(Spec, { MemberIds[0], MemberIds[1] })
	, BoundTypeId(GetEnumId<Ids, EBoundType>())
	{
		Spec.Members[0] = Values.SpecMember();
		Spec.Members[1] = Values.SpecMember();
		Spec.Members[2] = FMemberSpec(BoundTypeLeaf, BoundTypeId);
		Spec.Members[3] = FMemberSpec(BoundTypeLeaf, BoundTypeId);
	}

	inline void Save(FMemberBuilder& Dst, const TRange<T>& Src, const Type* Default, const FSaveContext& Ctx) const
	{
		const BoundType Lower = Src.GetLowerBound();
		const BoundType Upper = Src.GetUpperBound();
		Dst.Add(MemberIds[0], Values.SaveMember(GetBoundValue(Lower), Ctx));
		Dst.Add(MemberIds[1], Values.SaveMember(GetBoundValue(Upper), Ctx));
		Dst.AddEnum(MemberIds[2], BoundTypeId, static_cast<uint8>(GetBoundType(Lower)));
		Dst.AddEnum(MemberIds[3], BoundTypeId, static_cast<uint8>(GetBoundType(Upper)));
	}

	inline void Load(TRange<T>& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
	{
		FMemberLoader Members(Src);
		T LowerValue{}, UpperValue{};
		Values.LoadMember(/* out */ LowerValue, /* in-out */ Members);
		Values.LoadMember(/* out */ UpperValue, /* in-out */ Members);
		const EBoundType LowerType = static_cast<EBoundType>(Members.GrabLeaf().As<uint8, BoundTypeLeaf>());
		const EBoundType UpperType = static_cast<EBoundType>(Members.GrabLeaf().As<uint8, BoundTypeLeaf>());

		TRange<T> Range(MakeBound(LowerType, MoveTemp(LowerValue)), MakeBound(UpperType, MoveTemp(UpperValue)));
		if (Method == ECustomLoadMethod::Construct)
		{
			new (&Dst) TRange<T>(MoveTemp(Range));
		}
		else
		{
			Dst = MoveTemp(Range);
		}
	}

	template<typename ContextType>
	static bool Diff(const TRange<T>& A, const TRange<T>& B, ContextType& Ctx)
	{
		return A != B;
	}

	const FMemberId				MemberIds[4];
	const TMemberSerializer<T>	Values;
	const FEnumId				BoundTypeId;

private:
	static EBoundType GetBoundType(const BoundType& Bound)
	{
		return Bound.IsOpen() ? ERangeBoundTypes::Open : Bound.IsInclusive() ? ERangeBoundTypes::Inclusive : ERangeBoundTypes::Exclusive;
	}

	// Open bounds have no value, save a default-constructed one to keep all members present
	static T GetBoundValue(const BoundType& Bound)
	{
		return Bound.IsClosed() ? Bound.GetValue() : T();
	}

	static BoundType MakeBound(EBoundType Type, T&& Value)
	{
		switch (Type)
		{
		case ERangeBoundTypes::Inclusive:	return BoundType::Inclusive(MoveTemp(Value));
		case ERangeBoundTypes::Exclusive:	return BoundType::Exclusive(MoveTemp(Value));
		case ERangeBoundTypes::Open:		return BoundType::Open();
		default:							check(false); return BoundType::Open();
		}
	}
};

UE_API FEnumId DeclarePixelFormat();

// Save and load a string in a custom or synthetic member that is a range of char8_t, like a plain string member, see NessBindMember.h
UE_API void			SaveString(TOutRange<char8_t, 1> Out, const FString& In);
UE_API void			SaveAnsiString(TOutRange<char8_t, 1> Out, const FAnsiString& In);
UE_API void			SaveUtf8String(TOutRange<char8_t, 1> Out, const FUtf8String& In);
UE_API FString		LoadString(TInRange<char8_t, 1> In);
UE_API FAnsiString	LoadAnsiString(TInRange<char8_t, 1> In);
UE_API FUtf8String	LoadUtf8String(TInRange<char8_t, 1> In);

} // namespace Ness::UE
////////////////////////////////////////////////////////////////////////////////////////////////

namespace Ness
{
template <> struct TTypename<FName>					{ inline static constexpr std::string_view DeclName = "Name"; };
template <> struct TTypename<FText>					{ inline static constexpr std::string_view DeclName = "Text"; };
template <> struct TTypename<FIntPoint>				{ inline static constexpr std::string_view DeclName = "IntPoint"; };
template <> struct TTypename<FQuat>					{ inline static constexpr std::string_view DeclName = "Quat"; };
template <> struct TTypename<FTransform>			{ inline static constexpr std::string_view DeclName = "Transform"; };
template <> struct TTypename<FVector>				{ inline static constexpr std::string_view DeclName = "Vector"; };
template <> struct TTypename<FVector4>				{ inline static constexpr std::string_view DeclName = "Vector4"; };
template <> struct TTypename<FGuid>					{ inline static constexpr std::string_view DeclName = "Guid"; };
template <> struct TTypename<FColor>				{ inline static constexpr std::string_view DeclName = "Color"; };
template <> struct TTypename<FLinearColor>			{ inline static constexpr std::string_view DeclName = "LinearColor"; };
template <> struct TTypename<FFrameNumber>			{ inline static constexpr std::string_view DeclName = "FrameNumber"; };
template <> struct TTypename<FEmptyVariantState>	{ inline static constexpr std::string_view DeclName = "EmptyVariant"; };
template <> struct TTypename<FString>				{ inline static constexpr std::string_view RangeBindName = "UEString"; };
template <> struct TTypename<FUtf8String>			{ inline static constexpr std::string_view RangeBindName = "UEUtf8String"; };
template <> struct TTypename<FAnsiString>			{ inline static constexpr std::string_view RangeBindName = "UEAnsiString"; };

namespace UEName
{
	// Base typenames for templated custom bindings

	inline static constexpr std::string_view Set = "Set";
	inline static constexpr std::string_view Map = "Map";
	inline static constexpr std::string_view Pair = "Pair";
	inline static constexpr std::string_view EnumAsByte = "EnumAsByte";
	inline static constexpr std::string_view Variant = "Variant";
	inline static constexpr std::string_view Range = "Range";

	// Unscoped unique RangeBindName for template parameters

	inline static constexpr std::string_view ArrayRange = "UEArray";
	inline static constexpr std::string_view SetRange = "UESet";
	inline static constexpr std::string_view MapRange = "UEMap";
}

template <typename K, typename V>
struct TTypename<TPair<K,V>>
{
	inline static constexpr std::string_view DeclName = UEName::Pair;
	using Parameters = std::tuple<K, V>;
};

template <typename... Ts>
struct TTypename<TVariant<Ts...>>
{
	inline static constexpr std::string_view DeclName = UEName::Variant;
	using Parameters = std::tuple<Ts...>;
};

template<typename T, typename Allocator>
struct TTypename<TArray<T, Allocator>>
{
	inline static constexpr std::string_view RangeBindName = Concat<UEName::ArrayRange, BindParameterSuffix<Allocator>>;
};

template <typename T>
struct TTypename<TRange<T>>
{
	inline static constexpr std::string_view DeclName = UEName::Range;
	using Parameters = std::tuple<T>;
};

template<>
struct TBindParameterSuffix<FDefaultAllocator> : FOmitParameterSuffix {};
template<>
struct TBindParameterSuffix<FDefaultSetAllocator> : FOmitParameterSuffix {};
template<typename T>
struct TBindParameterSuffix<DefaultKeyFuncs<T, false>> : FOmitParameterSuffix {};
template<typename K, typename V>
struct TBindParameterSuffix<TDefaultMapHashableKeyFuncs<K, V, false>> : FOmitParameterSuffix {};

inline constexpr std::string_view InlineAllocatorPrefix = "Inl";
template<int N>
struct TBindParameterSuffix<TInlineAllocator<N>>
{
	inline static constexpr std::string_view Value = Concat<InlineAllocatorPrefix, DecimalString<N>>;
};

template<int N>
struct TBindParameterSuffix<TInlineSetAllocator<N>> : TBindParameterSuffix<TInlineAllocator<N>> {};

template <typename T, typename KeyFuncs, typename SetAllocator>
struct TTypename<TSet<T, KeyFuncs, SetAllocator>>
{
	inline static constexpr std::string_view DeclName = UEName::Set;
	inline static constexpr std::string_view BindName = Concat<UEName::Set, BindParameterSuffix<KeyFuncs>, BindParameterSuffix<SetAllocator>>;
	inline static constexpr std::string_view RangeBindName = Concat<UEName::SetRange, BindParameterSuffix<KeyFuncs>, BindParameterSuffix<SetAllocator>>;
	using Parameters = std::tuple<T>;
};

template <typename K, typename V, typename SetAllocator, typename KeyFuncs>
struct TTypename<TMap<K, V, SetAllocator, KeyFuncs>>
{
	inline static constexpr std::string_view DeclName = UEName::Map;
	inline static constexpr std::string_view BindName = Concat<UEName::Map, BindParameterSuffix<KeyFuncs>, BindParameterSuffix<SetAllocator>>;
	inline static constexpr std::string_view RangeBindName = Concat<UEName::MapRange, BindParameterSuffix<KeyFuncs>, BindParameterSuffix<SetAllocator>>;
	using Parameters = std::tuple<K, V>;
};

template<>
UE_API void AppendString(FUtf8StringBuilderBase& Out, const Ness::UE::FSensitiveName& Name);

template<typename T, typename Allocator>
struct TRangeBind<TArray<T, Allocator>>
{
	using Type = Ness::UE::TArrayBinding<T, Allocator>;
};

template<> struct TRangeBind<FString> { using Type = Ness::UE::TStringBinding<FString>; };
template<> struct TRangeBind<FAnsiString> {	using Type = Ness::UE::TStringBinding<FAnsiString>; };
template<> struct TRangeBind<FUtf8String> {	using Type = Ness::UE::TStringBinding<FUtf8String>; };
template<> struct TRangeBind<FVerseString> { using Type = Ness::UE::TStringBinding<FVerseString>; };

template<typename T>
struct TRangeBind<TUniquePtr<T>>
{
	using Type = Ness::UE::TUniquePtrBinding<T>;
};

template <typename T, typename KeyFuncs, typename SetAllocator>
struct TCustomBind<TSet<T, KeyFuncs, SetAllocator>>
{
	using Type = Ness::UE::TSetDeltaBinding<T, KeyFuncs, SetAllocator>;
};

template <typename K, typename V, typename SetAllocator, typename KeyFuncs>
struct TCustomBind<TMap<K, V, SetAllocator, KeyFuncs>>
{
	using Type = Ness::UE::TMapDeltaBinding<K, V, SetAllocator, KeyFuncs>;
};

template <typename T, typename F = DefaultKeyFuncs<T>, typename A = FDefaultSetAllocator>
using TSetRangeSerializer = TRangeSerializer<TSet<T,F,A>, Ness::UE::TSetBinding<T,F,A>>;

template <typename K, typename V, typename A = FDefaultSetAllocator, typename F = TDefaultMapHashableKeyFuncs<K,V,false>>
using TMapRangeSerializer = TRangeSerializer<TMap<K,V,A,F>, Ness::UE::TMapBinding<K,V,A,F>>;

template<typename T>
struct TRangeBind<TOptional<T>>
{
	using Type = Ness::UE::TOptionalBinding<T>;
};

template<> struct TOccupancyOf<FQuat> : FRequireAll {};
template<> struct TOccupancyOf<FVector> : FRequireAll {};
template<> struct TOccupancyOf<FIntPoint> : FRequireAll {};
template<> struct TOccupancyOf<FGuid> : FRequireAll {};
template<> struct TOccupancyOf<FColor> : FRequireAll {};
template<> struct TOccupancyOf<FLinearColor> : FRequireAll {};
template<> struct TOccupancyOf<FFrameNumber> : FRequireAll {};

template<> struct TCustomBind<FTransform> {	using Type = Ness::UE::FTransformBinding; };
template<> struct TCustomBind<FGuid> { using Type = Ness::UE::FGuidBinding; };
template<> struct TCustomBind<FColor> { using Type = Ness::UE::FColorBinding; };
template<> struct TCustomBind<FLinearColor> { using Type = Ness::UE::FLinearColorBinding; };
template<> struct TCustomBind<FFrameNumber> { using Type = Ness::UE::FFrameNumberBinding; };

template<typename K, typename V>
struct TOccupancyOf<TPair<K, V>> : FRequireAll {};

template<typename K, typename V> requires (!std::is_default_constructible_v<TPair<K,V>>)
struct TCustomBind<TPair<K, V>>
{
	using Type = Ness::UE::TPairBinding<K, V>;
};

template<::UE::CUnscopedEnum E>
struct TEnumProxy<TEnumAsByte<E>>
{
	using Enum = E;
	static constexpr std::string_view BindName = UEName::EnumAsByte;
};

template<typename... Ts>
struct TCustomBind<TVariant<Ts...>>
{
	using Type = Ness::UE::TVariantBinding<Ts...>;
};

template<typename T>
struct TCustomBind<TRange<T>>
{
	using Type = Ness::UE::TRangeCustomBinding<T>;
};

} // namespace Ness

#undef UE_API
