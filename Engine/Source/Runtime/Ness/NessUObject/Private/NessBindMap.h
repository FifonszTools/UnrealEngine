// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessBindContainerHelper.h"

class FMapProperty;

namespace Ness::UE
{

////////////////////////////////////////////////////////////////////////////////////////////////

// Flat TMap binding
template<EPropertyKind KeyKind, EPropertyKind ValueKind>
struct TMapPropertyItemBinding : FRefCountedItemRangeBinding
{
	const FScriptMapLayout							Layout;
	const TInnerProperty<KeyKind>					InnerKey;
	const TInnerProperty<ValueKind>					InnerValue;

	TMapPropertyItemBinding(FMapProperty* In)
	: FRefCountedItemRangeBinding(GIds.Ranges.Map)
	, Layout(In->MapLayout)
	, InnerKey(In->KeyProp)
	, InnerValue(In->ValueProp)
	{
		check(InnerKey.Size <= static_cast<uint64>(Layout.ValueOffset));
		check(InnerValue.Size <= static_cast<uint64>(Layout.SetLayout.Size - Layout.ValueOffset));
	}

	inline SIZE_T GetStride() const	{ return Layout.SetLayout.Size; }

	inline uint8* InitMap(FScriptMap& Map, int32 Num) const
	{
		uint8* It = SetNumUninitialized(Map, Layout, Num);
		InitStridedItems(InnerKey, It, Num, GetStride());
		InitStridedItems(InnerValue, It + Layout.ValueOffset, Num, GetStride());
		return It;
	}

	inline void Rehash(FScriptMap& Map) const
	{
		Map.Rehash(Layout, MakeHashFn(InnerKey));
	}

	inline void DestroyAll(FScriptMap& Map) const
	{
		if (InnerKey.bDestruct || InnerValue.bDestruct)
		{
			const SIZE_T Stride = GetStride();
			const int32 ValueOffset = Layout.ValueOffset;
			const int32 Num = Map.NumUnchecked();
			uint8* It = static_cast<uint8*>(Map.GetData(0, Layout));
			if (IsCompact(Map))
			{
				DestroyStridedItems(InnerKey, It, Num, Stride);
				DestroyStridedItems(InnerValue, It + ValueOffset, Num, Stride);
			}
			else
			{
				for (int32 Idx = 0, Max = Map.GetMaxIndex(); Idx < Max; ++Idx)
				{
					if (Map.IsValidIndex(Idx))
					{
						InnerKey.DestroyItem(It);
						InnerValue.DestroyItem(It + ValueOffset);
					}
					It += Stride;
				}
			}
		}
	}

	virtual void ReadItems(FSaveRangeContext& Ctx) const override
	{
#if UE_USE_COMPACT_SET_AS_DEFAULT
		const FScriptMap& Set = Ctx.Request.GetRange<FScriptMap>();
		Ctx.Items.SetAll(Set.GetData(0, Layout), Set.Num(), Layout.SetLayout.Size);
#else
		ReadSparseItems(/* out */ Ctx.Items, Ctx.Request.GetRange<FScriptSparseArray>(), Layout.SetLayout.SparseArrayLayout);
#endif
	}

	virtual void MakeItems(FLoadRangeContext& Ctx) const override
	{
		FScriptMap& Map = Ctx.Request.GetRange<FScriptMap>();
		int32 NewNum = static_cast<int32>(Ctx.Request.NumTotal());

		if (Ctx.Request.IsFirstCall())
		{
			DestroyAll(Map);
			Map.Empty(NewNum, Layout);
			if (NewNum)
			{
				void* Items = InitMap(Map, NewNum);
				Ctx.Items.Set(Items, Ctx.Request.NumTotal(), static_cast<uint32>(GetStride()));
				Ctx.Items.RequestFinalCall();
			}
		}
		else
		{
			check(Ctx.Request.IsFinalCall());
			Rehash(Map);
		}
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

struct FMapMemberBindings
{
	FMemberBinding Key;
	FMemberBinding Value;
	FMemberBinding Pair;
};

// Predeclares the pair of a map binding, which builds its pairs itself
FPredeclaration PredeclarePair(const FMapMemberBindings& Bindings);

template <EPropertyKind KeyKind, EPropertyKind ValueKind>
struct TMapPropertyCustomBinding : TMapPropertyItemBinding<KeyKind, ValueKind>, FRefCountedCustomBinding
{
	using Super = TMapPropertyItemBinding<KeyKind, ValueKind>;
	using Super::Layout;
	using Super::InnerKey;
	using Super::InnerValue;
	using Super::GetStride;
	using Super::InitMap;
	using Super::Rehash;
	using DeltaBinding = TMapPropertyCustomBinding;
	static constexpr bool bIsSet = false;

	const TPropertyRangeSerializer<KeyKind>			KeyRange;
	const TPropertyRangeSerializer<ValueKind>		ValueRange;
	const TPropertyPairRangeSerializer<KeyKind, ValueKind> PairRange;

	const TPropertyRangeSerializer<KeyKind>&		GetKeyRange() const { return KeyRange; }
	const TPropertyPairRangeSerializer<KeyKind, ValueKind>& GetItemRange() const { return PairRange; }

	TMapPropertyCustomBinding(FMapProperty* Map, FMapMemberBindings Members)
	: Super(Map)
	, KeyRange(Members.Key)
	, ValueRange(Members.Value)
	, PairRange(Members.Pair, KeyRange.GetMemberBinding(), ValueRange.GetMemberBinding(), Members.Value.Offset, PredeclarePair(Members))
	{}

	FStructDeclarationPtr Declare(FDeclId Id) const
	{
		FMemberId Members[] = { GIds.Members.Assign, GIds.Members.Remove, GIds.Members.Insert };
		FMemberSpec KeysSpec = KeyRange.SpecMember();
		FMemberSpec PairsSpec = PairRange.SpecMember();
		return Ness::Declare({Id, NoId, 0, EMemberPresence::AllowSparse, Members, {PairsSpec, KeysSpec, PairsSpec}});
	}

	inline const void* GetValue(const void* Pair) const
	{
		return static_cast<const uint8*>(Pair) + Layout.ValueOffset;
	}

	inline int32 FindKey(const FScriptMap& Map, const void* Key) const
	{
		return Map.FindPairIndex(Key, Layout, MakeHashFn(InnerKey), MakeIdenticalFn(InnerKey));
	}

	inline bool HasKey(const FScriptMap& Map, const void* Key) const
	{
		return FindKey(Map, Key) != INDEX_NONE;
	}

	inline bool HasItem(const FScriptMap& Map, const void* Pair) const
	{
		const void* Key = Pair;
		if (int32 Idx = FindKey(Map, Key); Idx != INDEX_NONE)
		{
			const void* FoundPair = Map.GetData(Idx, Layout);
			return MakeIdenticalFn(InnerValue)(GetValue(Pair), GetValue(FoundPair));
		}
		return false;
	}

#if UE_USE_COMPACT_SET_AS_DEFAULT
	inline void RemoveKey(FScriptMap& Map, const void* Key) const
	{
		if (int32 Idx = FindKey(Map, Key); Idx != INDEX_NONE)
		{
			Map.RemoveAt(Idx, Layout, MakeHashFn(InnerKey), [this](void* Pair)
				{
					InnerKey.DestroyItem(Pair);
					InnerValue.DestroyItem(static_cast<uint8*>(Pair) + Layout.ValueOffset);
				});
		}
	}
#else
	inline void DestroyPair(FScriptMap& Map, int32 Idx) const
	{
		if (InnerKey.bDestruct || InnerValue.bDestruct)
		{
			void* Pair = Map.GetData(Idx, Layout);
			InnerKey.DestroyItem(Pair);
			InnerValue.DestroyItem(static_cast<uint8*>(Pair) + Layout.ValueOffset);
		}
	}

	inline void RemoveKey(FScriptMap& Map, const void* Key) const
	{
		if (int32 Idx = FindKey(Map, Key); Idx != INDEX_NONE)
		{
			DestroyPair(Map, Idx);
			Map.RemoveAt(Idx, Layout);
		}
	}
#endif

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override
	{
		SaveSetDelta(*this, Dst, *static_cast<const FScriptMap*>(Src), static_cast<const FScriptMap*>(Base.Get()), Ctx);
	}

	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override
	{
		check(Method == ECustomLoadMethod::Assign);
		LoadSetDelta(*this, *static_cast<FScriptMap*>(Dst), Src);
	}

	// Load into empty set
	inline void AssignEmpty(FScriptMap& Dst, FRangeLoadView Src) const
	{
		const int32 ValueOffset = Layout.ValueOffset;
		const SIZE_T Stride = GetStride();

		uint8* It = InitMap(Dst, IntCastChecked<int32>(Src.Num()));

		if (!Src.IsEmpty())
		{
			FOptionalSchemaId InnerLoadIds[2];
			FStructRangeLoadView Structs = Src.AsStructs();
			Structs.GetSchema().GetInnerLoadIds(/* out */ MakeArrayView(InnerLoadIds));
			for (FStructLoadView Struct : Structs)
			{
				// Equivalent to LoadStruct(It, Struct);
				FBitCacheReader Bits;
				KeyRange.LoadItem(It,					/* in-out */ Struct.Values, /* in-out */ Bits, InnerLoadIds[0], Struct.Schema.Batch);
				ValueRange.LoadItem(It + ValueOffset,	/* in-out */ Struct.Values, /* in-out */ Bits, InnerLoadIds[1], Struct.Schema.Batch);
				It += Stride;
			}
		}

		Rehash(Dst);
	}

	// Load structs or ranges into non-empty map
	inline void InsertNonEmpty(FScriptMap& Dst, FRangeLoadView Src) const
	{
		// Create temporary key
		TArray<uint8, TInlineAllocator<32>> TmpData;
		TmpData.SetNumUninitialized(InnerKey.Size);
		void* TmpKey = TmpData.GetData();

		auto HashFn = MakeHashFn(InnerKey);
		auto IdenticalFn = MakeIdenticalFn(InnerKey);

		FOptionalSchemaId InnerLoadIds[2];
		FStructRangeLoadView Structs = Src.AsStructs();
		Structs.GetSchema().GetInnerLoadIds(/* out */ MakeArrayView(InnerLoadIds));
		for (FStructLoadView Struct : Structs)
		{
			TScopedItem Key(InnerKey, TmpKey);

			// Equivalent to LoadStruct(It, Struct);
			FBitCacheReader Bits;
			KeyRange.LoadItem(/* out*/ TmpKey,	/* in-out */ Struct.Values, /* in-out */ Bits, InnerLoadIds[0], Struct.Schema.Batch);

			void* Value = Dst.FindOrAdd(TmpKey, Layout, HashFn, IdenticalFn, [&Key](void* Pair) { Key.Relocate(Pair); });
			if (/* Key not relocated -> Value exists */ Key.Item)
			{
				InnerValue.DestroyItem(Value);
			}
			InnerValue.InitItem(Value);

			ValueRange.LoadItem(/* out */ Value, /* in-out */ Struct.Values, /* in-out */ Bits, InnerLoadIds[1], Struct.Schema.Batch);
		}
	}

	inline void Remove(FScriptMap& Dst, FRangeLoadView Src) const
	{
		using LeafType = EquivalentLeafType<KeyKind>;
		for (LeafType Item : CastAs<LeafType>(Src.AsLeaves()))
		{
			RemoveKey(Dst, &Item);
		}
	}

	inline void Remove(FScriptMap& Dst, FRangeLoadView Src) const requires (KeyKind == EPropertyKind::Range)
	{
		TArray<uint8, TInlineAllocator<64>> Buffer;
		Buffer.SetNumUninitialized(InnerKey.Size);
		void* Tmp = Buffer.GetData();

		InnerKey.InitItem(Tmp);
		for (FRangeLoadView Item : Src.AsRanges())
		{
			LoadRange(Tmp, Item, KeyRange.InnerBindings);
			RemoveKey(Dst, Tmp);
		}
		InnerKey.DestroyItem(Tmp);
	}

	inline void Remove(FScriptMap& Dst, FRangeLoadView Src) const requires (KeyKind == EPropertyKind::Struct)
	{
		TArray<uint8, TInlineAllocator<64>> Buffer;
		Buffer.SetNumUninitialized(InnerKey.Size);
		void* Tmp = Buffer.GetData();

		for (FStructLoadView Item : Src.AsStructs())
		{
			TScopedItem Scope(InnerKey, Tmp);
			LoadStruct(Tmp, Item);
			RemoveKey(Dst, Tmp);
		}
	}

	virtual bool DiffCustom(const void* A, const void* B, const FBindContext&) const override
	{
		return DiffSet(*this, *static_cast<const FScriptMap*>(A), *static_cast<const FScriptMap*>(B));
	}

	virtual bool DiffCustom(const void* A, const void* B, FDiffContext& Ctx) const override
	{
		return DiffMap(*this, *static_cast<const FScriptMap*>(A), *static_cast<const FScriptMap*>(B), Ctx);
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

struct FRefCountedMapBinding
{
	TUniquePtr<FRefCountedCustomBinding>	Binding;
	FBindId									PairId;
	bool									bBoundDefault;
};

// Constructs the per-key/value-shape custom binding for a map property.
FRefCountedCustomBinding* MakeMapBinding(FMapProperty* Property, FMapMemberBindings Members, const FSplitStructId& BothMap, TConstArrayView<FInnerStruct> Inners);

// Finds or creates the custom delta binding for a map property in Cache.
// Overridable maps use a distinct typename, an extra Modify member and no zeroed defaults.
FBindId BindMapCustom(TMap<FBindId, FRefCountedMapBinding>& Cache, FMapProperty* Property, FBindId PairId, FMapMemberBindings Members, bool bOverridable);

// Releases a reference to a custom delta binding in Cache.
// Returns the pair id the dropped binding referenced so the caller can release it
FBindId UnbindMapCustom(TMap<FBindId, FRefCountedMapBinding>& Cache, FBindId CustomId);

////////////////////////////////////////////////////////////////////////////////////////////////

class FMapBindings
{
	// Cached bindings shared per key/value shape, released when the last bound property unbinds
	TMap<FBindId, FRefCountedMapBinding>					Bindings;

public:
	~FMapBindings();

	FBindId Bind(FMapProperty* Property, FBindId PairId, FMapMemberBindings Members);

	// Returns the pair id the dropped binding referenced so the caller can release it
	FBindId Unbind(FBindId CustomId);
};

////////////////////////////////////////////////////////////////////////////////////////////////

class FPairBindings
{
	struct FRefCountedPair
	{
		int32 RefCount; // Todo: multithreading
	};

	// Cached pair schemas shared per key/value shape, released when the last bound map unbinds
	TMap<FBindId, FRefCountedPair> Bindings;

	FBindId BindImpl(FMemberBinding Key, FMemberBinding Value);

public:
	inline FMemberBinding Bind(FMemberBinding Key, FMemberBinding Value)
	{
		FMemberBinding Out(0);
		Out.InnermostId = FInnerId(BindImpl(Key, Value));
		Out.InnermostType = DefaultStructBindType;
		return Out;
	}

	void Unbind(FBindId Id);
};

} // namespace Ness::UE
