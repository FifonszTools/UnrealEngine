// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/SparseSet.h"
#include "Memory/MemoryFwd.h"
#include "Memory/MemoryView.h"
#include "NessDeclare.h"
#include "NessRead.h"
#include "NessReflectLeaf.h"
#include "NessSplitTypes.h"
#include "NessTypes.h"
#include "Templates/RefCounting.h"

#define UE_API NESSCORE_API

namespace Ness 
{

class FBaseline;
struct FBindContext;
struct FBuiltRange;
struct FBuiltStruct;
class FCustomBindings;
struct FCustomBindingHandle;
struct FDiffContext;
class FIdIndexerBase;
struct FLoadBatch;
class FMemberBuilder;
struct FMemcpyLoadPlan;
class FRangeLoader;
struct FSchemaBatch;
class FSchemaBindings;
class FScratchAllocator;
struct FStructLoadView;
class FRangeBinding;
struct FSaveContext;
template<class T> class TIdIndexer;

////////////////////////////////////////////////////////////////////////////////////////////////

enum class ELeafBindType : uint8 { Bool, IntS, IntU, Float, Hex, Enum, Unicode, BitfieldBool };

inline static constexpr ELeafBindType ToLeafBindType(ELeafType Type)
{
	return static_cast<ELeafBindType>(static_cast<uint8>(Type));
}

inline static constexpr ELeafType ToLeafType(ELeafBindType Type)
{
	return Type == ELeafBindType::BitfieldBool ? ELeafType::Bool : static_cast<ELeafType>(static_cast<uint8>(Type));
}

struct FBasicLeafBindType
{
    EMemberKind		_ : 2;
	ELeafBindType	__ : 3;
	ELeafWidth		Width : 2;
	uint8			_Pad : 1;
};

struct FBitfieldBoolBindType
{
    EMemberKind		_ : 2;
	ELeafBindType	__ : 3;
	uint8			Idx : 3;
};

union FLeafBindType
{
	constexpr explicit FLeafBindType(ELeafBindType BasicType, ELeafWidth Width) : Basic({EMemberKind::Leaf, BasicType, Width}) {}
	constexpr explicit FLeafBindType(FUnpackedLeafType In) : Basic({EMemberKind::Leaf, ToLeafBindType(In.Type), In.Width}) {}
	constexpr explicit FLeafBindType(FLeafType In) : FLeafBindType(FUnpackedLeafType(In)) {}
	constexpr explicit FLeafBindType(FBitfieldBoolBindType In) : Bitfield({EMemberKind::Leaf, ELeafBindType::BitfieldBool, In.Idx}) {}
	constexpr explicit FLeafBindType(uint8 BitfieldIdx) : Bitfield({EMemberKind::Leaf, ELeafBindType::BitfieldBool, BitfieldIdx}) {}

	struct
	{
		EMemberKind			_ : 2;
		ELeafBindType		Type : 3;
		uint8				_Pad : 3;
	}						Bind;
	FBasicLeafBindType		Basic;
	FBitfieldBoolBindType	Bitfield;
};

inline static constexpr FLeafType ToLeafType(FLeafBindType Leaf)
{
	if (Leaf.Bind.Type == ELeafBindType::BitfieldBool)
	{
		return { EMemberKind::Leaf, ELeafWidth::B8, ELeafType::Bool };
	}
	
	return { EMemberKind::Leaf,  Leaf.Basic.Width, ToLeafType(Leaf.Bind.Type) };
}

struct FRangeBindType : FRangeType {};

struct FStructBindType : FStructType {};

union FMemberBindType
{
	constexpr explicit FMemberBindType(FLeafType In) : Leaf(In) {}
	constexpr explicit FMemberBindType(FUnpackedLeafType In) : Leaf(In) {}
	constexpr explicit FMemberBindType(FLeafBindType In) : Leaf(In) {}
	constexpr explicit FMemberBindType(FBitfieldBoolBindType In) : Leaf(In) {}
	constexpr explicit FMemberBindType(FRangeType In) : Range(In) {}
	constexpr explicit FMemberBindType(ESizeType MaxSize) : Range({EMemberKind::Range, MaxSize}) {}
	constexpr explicit FMemberBindType(FStructType In) : Struct(In) {}
	
	bool					IsLeaf() const		{ return Kind == EMemberKind::Leaf; }
	bool					IsRange() const		{ return Kind == EMemberKind::Range; }
	bool					IsStruct() const	{ return Kind == EMemberKind::Struct; }
	EMemberKind				GetKind() const		{ return Kind; }
	
	FLeafBindType			AsLeaf() const		{ checkSlow(IsLeaf());		return Leaf; }
	FRangeBindType			AsRange() const		{ checkSlow(IsRange());		return Range; }
	FStructBindType			AsStruct() const	{ checkSlow(IsStruct());	return Struct; }
	uint8					AsByte() const		{ return BitCast<uint8>(*this); }

	friend inline bool operator==(FMemberBindType A, FMemberBindType B) { return A.AsByte() == B.AsByte(); }
	friend inline uint32 GetTypeHash(FMemberBindType In) { return In.AsByte(); }
private:
    EMemberKind				Kind : 2;
	FLeafBindType			Leaf;
    FRangeBindType			Range;
    FStructBindType			Struct;
};

static_assert(sizeof(FMemberBindType) == 1);

////////////////////////////////////////////////////////////////////////////////////////////////

// Members are loaded in saved FStructSchema order, not current offset order unless upgrade layer reorders
// Signed offsets to support "partial"/"extended" members in a header before the this pointer
struct alignas(/*FRangeBinding*/ 8) FSchemaBinding
{
	FDeclId						DeclId;
	mutable uint16				RefCount; // Will be protected by future FSchemaBindings lock when we make it thread-safe
	uint16						NumMembers;
	uint16						NumInnerIds;
	uint16						NumInnerRanges;
	FMemberBindType				Members[0];

	const FMemberBindType*		GetInnerRangeTypes() const	{ return Members + NumMembers; }
	const int32*				GetOffsets() const			{ return AlignPtr<int32>(GetInnerRangeTypes() + NumInnerRanges); }
	const FInnerId*				GetInnerIds() const			{ return AlignPtr<FInnerId>(GetOffsets() + NumMembers); }
	const FRangeBinding*		GetRangeBindings() const	{ return AlignPtr<FRangeBinding>(GetInnerIds() + NumInnerIds); }
	uint32						CalculateSize() const;
	bool						HasSuper() const			{ return NumInnerIds > 0 && Members[0].IsStruct() && Members[0].AsStruct().IsSuper; }
};

////////////////////////////////////////////////////////////////////////////////////////////////

struct FUnpackedLeafBindType
{
	ELeafBindType			Type;
	union
	{
		ELeafWidth			Width;
		uint8				BitfieldIdx;
	};
	
	constexpr FUnpackedLeafBindType(FLeafBindType In)
	: Type(In.Bind.Type)
	{
		if (Type != ELeafBindType::BitfieldBool)
		{
			Width = In.Basic.Width;
		}
		else
		{
			BitfieldIdx = In.Bitfield.Idx;
		}
	}

	FMemberBindType Pack() const
	{ 
		return FMemberBindType(Type == ELeafBindType::BitfieldBool ? FLeafBindType(BitfieldIdx) : FLeafBindType(Type, Width));
	}
};

inline static constexpr FUnpackedLeafType ToUnpackedLeafType(FUnpackedLeafBindType Leaf)
{
	if (Leaf.Type == ELeafBindType::BitfieldBool)
	{
		return { ELeafType::Bool, ELeafWidth::B8 };
	}
	
	return { ToLeafType(Leaf.Type), Leaf.Width };
}

// @pre Type != ELeafBindType::BitfieldBool
inline FUnpackedLeafType UnpackNonBitfield(FLeafBindType Packed)
{
	FUnpackedLeafBindType Unpacked(Packed);
	return { ToLeafType(Unpacked.Type), Unpacked.Width };
}

struct FLeafMemberBinding
{
	FUnpackedLeafBindType	Leaf;
	FOptionalEnumId			Enum;
	int64					Offset;
};

struct FRangeMemberBinding
{
	const FMemberBindType*	InnerTypes;
	const FRangeBinding*	RangeBindings;
	uint16					NumRanges; // At least 1, >1 for nested ranges
	FOptionalInnerId		InnermostId;
	int64					Offset;
};

struct FStructMemberBinding
{
	FStructType				Type;
	FBindId					Id;
	int64					Offset;
};

UE_API FRangeMemberBinding GetInnerRange(FRangeMemberBinding In); // @pre In.NumRanges > 1
UE_API FStructMemberBinding GetInnerStruct(FRangeMemberBinding In); // @pre In.InnerTypes[0].IsStruct

////////////////////////////////////////////////////////////////////////////////////////////////

// Stores predeclarations that are validated against binding declarations, they must match but either can come first
class FPredeclarations
{
public:
	UE_NONCOPYABLE(FPredeclarations);
	FPredeclarations() = default;

	UE_API void									Validate(const FStructDeclaration& Bound) const;
	void										InitBindings(const FSchemaBindings& In)	{ check(!Schemas); Schemas = &In; }
	void										InitBindings(const FCustomBindings& In)	{ check(!Customs); Customs = &In; }

private:
	friend class FPredeclaration;
	TMap<FDeclId, FStructDeclarationPtr>		Declarations;
	const FSchemaBindings*						Schemas = nullptr;
	const FCustomBindings*						Customs = nullptr;
	
	FStructDeclarationPtr						DeclareOrValidate(const FStructSpec& Spec);
	void										Drop(FStructDeclarationPtr&& Declaration);
};

// Avoids declaration lookup in optimized SaveCustom bypassing inner bindings
class FPredeclaration
{
public:
	UE_API FPredeclaration(FPredeclarations& InPredeclarations, const FStructSpec& Spec);
	FPredeclaration(FPredeclaration&&) = default;
	UE_API ~FPredeclaration();

	const FStructDeclaration&					operator*() const { return *Declaration; }

private:
	FPredeclarations&							Predeclarations;
	FStructDeclarationPtr						Declaration;
};

////////////////////////////////////////////////////////////////////////////////////////////////

enum ECustomLoadMethod { Construct, Assign };

/// Load/save a struct with custom code to handle:
/// * reference types
/// * private members
/// * non-default constructible types
/// * custom delta semantics
/// * other runtime representations than struct/class, e.g. serialize database
/// * optimizations of very common structs
///
/// A struct saved without members won't be loaded.
/// SaveCustom() must save a difference if DiffCustom() returns true.
struct ICustomBinding
{
	virtual ~ICustomBinding() {}
	virtual void	SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const = 0;
	virtual void	LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const = 0;
	virtual bool	DiffCustom(const void* StructA, const void* StructB, const FBindContext& Ctx) const = 0;

	UE_API	virtual void	InitCustom(void* Dst) const; // Overload to construct a struct that was saved without members
			virtual void	PlanCustom(FMemcpyLoadPlan& Out) const {} // Overload to load via a single memcpy call instead of LoadCustom, Out.Offset is 0 by default. Requires EMemberPresence::RequireAll.
	UE_API	virtual bool	DiffCustom(const void* StructA, const void* StructB, FDiffContext& Ctx) const; // Overload to track the first or all diffing members, see FDiffTree			
	
};

struct FInnersHandle
{
	uint32			Num = 0;
	uint32			Idx = 0;
};

struct FIdWindow
{
	uint32			Min = 0;
	uint32			Num = 0;
};

// Slightly optimized map from FStructId to ICustomBinding/FStructDeclaration/FInnersHandle
struct FCustomBindingMap
{
	UE_NONCOPYABLE(FCustomBindingMap);
	explicit FCustomBindingMap(FDebugIds Dbg);
	~FCustomBindingMap();

	void								Bind(FBindId Id, ICustomBinding& Binding, FStructDeclarationPtr&& Declaration, FInnersHandle LoweredInners);
	FCustomBindingHandle				Find(FBindId Id) const;
	void								Drop(FBindId Id);

	FIdWindow							Window;
	TSparseSet<FBindId>					Keys; // Need FSetElementId stability when dropping
	ICustomBinding**					Values = nullptr;
	uint32								MaxValues = 0;
	TArray<FStructDeclarationPtr>		Declarations; // Consider switch to TSparseArray or TMap
	FDebugIds							Debug;
};

class FCustomBindings
{
public:
	// @param Binding must outlive this or call DropStruct()
	UE_API void							BindStruct(FBindId Id, ICustomBinding& Binding, FStructDeclarationPtr&& Declaration, TConstArrayView<FInnerStruct> LoweredInners);
	UE_API void							BindStruct(FBindId Id, ICustomBinding& Binding, const FStructSpec& DeclSpec, TConstArrayView<FInnerStruct> LoweredInners);
	UE_API const ICustomBinding*		FindStruct(FBindId Id) const;
	UE_API const ICustomBinding*		FindStruct(FBindId Id, const FStructDeclaration*& OutDeclaration) const;
	UE_API const ICustomBinding*		FindStruct(FBindId Id, const FStructDeclaration*& OutDeclaration, TConstArrayView<FInnerStruct>& OutLoweredInners) const;
	UE_API const FStructDeclaration*	FindDeclaration(FBindId Id) const;
	UE_API void							DropStruct(FBindId Id);
	UE_API void							Validate(const FStructDeclaration& Predeclared) const; // Doesn't validate lowered custom bindings

	virtual FCustomBindingHandle				Find(FBindId Id) const = 0;
protected:
	UE_API FCustomBindings(TArray<FInnerStruct>& Inners, FDebugIds Dbg, FPredeclarations& InPredeclarations);
	UE_API FCustomBindings(const FCustomBindings* Under);
	UE_API ~FCustomBindings();

	FCustomBindingMap							Map;
	TArray<FInnerStruct>&						BottomInners;
	const FPredeclarations&						Predeclarations;
};

class FCustomBindingsBottom final : public FCustomBindings
{
	mutable TArray<FInnerStruct>			AllInners;
	UE_API virtual FCustomBindingHandle		Find(FBindId Id) const override;	
public:
	FCustomBindingsBottom(FDebugIds Dbg, FPredeclarations& Predeclarations) : FCustomBindings(/* unconstructed */  AllInners, Dbg, Predeclarations) {} //-V1050
};

class FCustomBindingsOverlay final : public FCustomBindings
{
	const FCustomBindings&					Underlay;
	UE_API virtual FCustomBindingHandle		Find(FBindId Id) const override;
public:
	explicit FCustomBindingsOverlay(const FCustomBindings& Under) : FCustomBindings(&Under), Underlay(Under) {}
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Request from loading layer to IItemRangeBinding to allocate and construct items
class FConstructionRequest
{
	friend FRangeLoader;

	void* const		Range = nullptr;
	const uint64	Num = 0;
	uint64			Index = 0;
	const bool		bRetainUniItem = false;

	FConstructionRequest(void* InRange, uint64 InNum, bool bInRetainUniItem = false) : Range(InRange), Num(InNum), bRetainUniItem(bInRetainUniItem) {}

public:
	template<typename T>
	T&				GetRange() const		{ return *reinterpret_cast<T*>(Range); }
	uint64			NumTotal() const		{ return Num; }
	uint64			NumMore() const			{ return Num - Index; }
	uint64			GetIndex() const		{ return Index; }
	bool			IsFirstCall() const		{ return Index == 0;}
	bool			IsFinalCall() const		{ return Index == Num;}
	bool			ShouldRetainItem() const	{ return bRetainUniItem; }
};

// Response from IItemRangeBinding with contiguous items ready to be loaded
//
// Non-contiguous containers provide one items one by one or use
// FLoadRangeContext::Scratch or a temp allocation to avoid that
class FConstructedItems
{
public:
	// E.g. allow hash table to rehash after all items are loaded
	void RequestFinalCall() { bNeedFinalize = true; }

	void SetUnconstructed() { bUnconstructed = true; }

	// Non-contiguous items must be set individually
	template<typename ItemType>
	void Set(ItemType* Items, uint64 NumItems)
	{
		Set(Items, NumItems, sizeof(ItemType));
	}

	void Set(void* Items, uint64 NumItems, uint32 ItemSize)
	{
		check(NumItems == 0 || Items != Data);
		Data = reinterpret_cast<uint8*>(Items);
		Num = NumItems;
		Size = ItemSize;
	}
	
	void UpdateNum(uint64 NumItems)
	{
		check(Data);
		Num = NumItems;
	}

	template<typename ItemType>
	TArrayView64<ItemType> Get()
	{ 
		return MakeArrayView64(reinterpret_cast<ItemType*>(Data), Num);
	}

	inline uint8* GetData()		{ return Data; }
	inline uint8* GetDataEnd()	{ return Data + NumBytes(); }

private:
	friend FRangeLoader;
	uint8*	Data = nullptr;
	uint64	Num = 0;			
	uint32	Size = 0;
	bool	bNeedFinalize = false;
	bool	bUnconstructed = false;

	uint64	NumBytes() const { return Num * Size; }
};

struct FLoadRangeContext
{
	explicit FLoadRangeContext(FConstructionRequest InRequest) : Request(InRequest) {} //-V730

	FConstructionRequest	Request;		// Request to construct items to be loaded
	FConstructedItems		Items;			// Response from IItemRangeBinding
	alignas(16) uint64		Scratch[64];	// Scratch memory for IItemRangeBinding, not zero-initialized
};

// todo: switch to class
struct FGetItemsRequest
{
	template<typename T>
	const T& GetRange() const { return *reinterpret_cast<const T*>(Range); }

	bool IsFirstCall() const { return NumRead == 0;}

	const void* Range = nullptr;
	uint64 NumRead = 0;
};

struct FExistingItemSlice
{
	const void*		Data = nullptr;			
	uint64			Num = 0;

	explicit operator bool() const { return !!Num; }

	const uint8* At(uint64 Idx, uint32 Stride) const
	{
		check(Idx < Num);
		return reinterpret_cast<const uint8*>(Data) + Idx * Stride;
	}
};

struct FExistingItems
{
	uint64				NumTotal = 0;
	uint32				Stride = 0;
	FExistingItemSlice	Slice;

	void SetAll(const void* Items, uint64 Num, uint32 InStride)
	{
		NumTotal = Num;
		Stride = InStride;
		Slice = { Items, Num };
	}

	template<typename ItemType>
	void SetAll(const ItemType* Items, uint64 Num)
	{
		SetAll(Items, Num, sizeof(ItemType));
	}
};

struct FSaveRangeContext
{
	explicit FSaveRangeContext(const void* Range) : Request{Range} {} //-V730

	FGetItemsRequest		Request;		// Request to get items to be saved
	FExistingItems			Items;			// Response from IRangeBinding
	uint64					Scratch[8]; 	// Scratch memory for IRangeBinding, not zero-initialized
};

struct alignas(16) IItemRangeBinding
{
	virtual void ReadItems(FSaveRangeContext& Ctx) const = 0;
	virtual void MakeItems(FLoadRangeContext& Ctx) const = 0;

	// Try living without virtual destructor and trivially destructible members
	explicit IItemRangeBinding(FConcreteTypenameId RangeBindName) : BindName(RangeBindName) {}
	const FConcreteTypenameId BindName;
};

// Adapts a hand-written ESizeType::Uni range binding with the below API to IItemRangeBinding
//   const void*	GetItem(const void* Range) const;							// Get the item that the range holds or null
//   void*			RecreateItem(void* Range, bool& bOutUnconstructed) const;	// Destroy the item that the range may hold and make a default item.
//   void			ResetItem(void* Range) const;								// Destroy the item that the range may hold
//   uint32			GetItemSize() const;										// Optional - needed if Bindning::ItemType is missing
template<class UniBinding>
struct TUniRangeBinding final : UniBinding
{
	using UniBinding::UniBinding;
	using SizeType = bool;

	virtual void ReadItems(FSaveRangeContext& Ctx) const override
	{
		const void* Item = UniBinding::GetItem(Ctx.Request.Range);
		Ctx.Items.SetAll(Item, Item ? 1 : 0, SizeOfItem());
	}

	virtual void MakeItems(FLoadRangeContext& Ctx) const override
	{
		void* Range = &Ctx.Request.template GetRange<uint8>();
		if (Ctx.Request.NumTotal() == 0)
		{
			UniBinding::ResetItem(Range);
			return;
		}

		// Recreate unless told to retain, since struct items may omit members that equal their default
		void* Item = Ctx.Request.ShouldRetainItem() ? const_cast<void*>(UniBinding::GetItem(Range)) : nullptr;
		if (!Item)
		{
			bool bUnconstructed = false;
			Item = UniBinding::RecreateItem(Range, /* out */ bUnconstructed);
			if (bUnconstructed)
			{
				Ctx.Items.SetUnconstructed();
			}
		}
		Ctx.Items.Set(Item, 1, SizeOfItem());
	}

private:
	uint32 SizeOfItem() const requires requires { &UniBinding::GetItemSize; }	{ return UniBinding::GetItemSize(); }
	uint32 SizeOfItem() const													{ return sizeof(typename UniBinding::ItemType); }
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Possible save opt: Use paged linear allocator that only allocates on page exhaustion
class FLeafRangeAllocator
{
	FScratchAllocator&			Scratch;
	FBuiltRange*				Range = nullptr;
	const FUnpackedLeafType		Expected;

	UE_API void* Allocate(uint64 Num, SIZE_T LeafSize);

public:
	FLeafRangeAllocator(FScratchAllocator& InScratch, FUnpackedLeafType InExpected) : Scratch(InScratch), Expected(InExpected) {}

	template<LeafType T, typename SizeType>
	T* AllocateRange(SizeType Num)
	{
		check(ReflectArithmetic<T> == Expected);
		return Num ? static_cast<T*>(Allocate(static_cast<uint64>(Num), sizeof(T))) : nullptr;
	}

	template<typename SizeType>
	void* AllocateNonEmptyRange(SizeType Num, ELeafWidth Width)
	{
		check(Num > 0);
		check(Width == Expected.Width);
		return Allocate(static_cast<uint64>(Num), SizeOf(Width));
	}

	FBuiltRange* GetAllocatedRange() { return Range; }
};


// Specialized binding for transcoding leaf ranges
struct alignas(16) ILeafRangeBinding
{
	virtual void		SaveLeaves(const void* Range, FLeafRangeAllocator& Out) const = 0;
	virtual void		LoadLeaves(void* Range, FLeafRangeLoadView Leaves) const = 0;
	virtual bool		DiffLeaves(const void* RangeA, const void* RangeB) const = 0;

	explicit ILeafRangeBinding(FConcreteTypenameId RangeBindName) : BindName(RangeBindName) {}
	const FConcreteTypenameId BindName;

	template<typename SizeType>
	static bool Diff(SizeType NumA, SizeType NumB, const void* A, const void* B, SIZE_T ItemSize)
	{
		return NumA != NumB || (NumA > 0 && FMemory::Memcmp(A, B, static_cast<uint64>(NumA) * ItemSize) != 0);
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

class FRangeBinding
{
	static constexpr uint64		SizeMask = 0b1111;
	static constexpr uint64		LeafMask = uint64(1) << FPlatformMemory::KernelAddressBit;
	static constexpr uint64		BindMask = ~(SizeMask | LeafMask);
	uint64						Handle;

public:
	UE_API FRangeBinding(const IItemRangeBinding& Binding, ESizeType SizeType);
	UE_API FRangeBinding(const ILeafRangeBinding& Binding, ESizeType SizeType);
	
	bool						IsLeafBinding() const					{ return !!(LeafMask & Handle); }
	const IItemRangeBinding&	AsItemBinding() const					{ check(!IsLeafBinding()); return *reinterpret_cast<IItemRangeBinding*>(Handle & BindMask); }
	const ILeafRangeBinding&	AsLeafBinding() const					{ check( IsLeafBinding()); return *reinterpret_cast<ILeafRangeBinding*>(Handle & BindMask); }
	ESizeType					GetSizeType() const						{ return static_cast<ESizeType>(Handle & SizeMask); }
	FConcreteTypenameId			GetBindName() const						{ return IsLeafBinding() ? AsLeafBinding().BindName : AsItemBinding().BindName; }
	inline bool	operator==(FRangeBinding O) const { return Handle == O.Handle; }
};

////////////////////////////////////////////////////////////////////////////////////////////////

struct FMemberBinding
{
	explicit FMemberBinding(int64 InOffset = 0)
	: Offset(InOffset)
	, InnermostType(FLeafBindType(ELeafBindType::Bool, ELeafWidth::B8))
	{}

	int64							Offset;
	FMemberBindType					InnermostType;		// Always Leaf or Struct
	FOptionalInnerId				InnermostId;		// Enum or struct bind id
	TConstArrayView<FRangeBinding>	RangeBindings;		// Non-empty -> Range

	// @pre InnermostId isn't type-erased / lowered
	UE_API FSplitType				IndexParameterName(FIdIndexerBase& Ids) const;
};

class FSchemaBindings
{
public:
	UE_NONCOPYABLE(FSchemaBindings);
	UE_API FSchemaBindings(FDebugIds In, FPredeclarations& InPredeclarations);
	UE_API ~FSchemaBindings();
	
	UE_API void									BindStruct(FBindId Id, TConstArrayView<FMemberBinding> Members, FStructSpec Decl);
	UE_API void									BindStruct(FBindId Id, TConstArrayView<FMemberBinding> Members, FStructDeclarationPtr&& Decl);
	UE_API const FSchemaBinding*				FindStruct(FBindId Id) const;
	UE_API const FSchemaBinding*				FindStruct(FBindId Id, const FStructDeclaration*& OutDeclaration) const;
	UE_API const FSchemaBinding&				GetStruct(FBindId Id) const;
	UE_API const FSchemaBinding&				GetStruct(FBindId Id, const FStructDeclaration*& OutDecl) const;
	UE_API void									DropStruct(FBindId Id);
	UE_API void									FreeRetired();
	int32										NumRetired() const { return RetiredBindings.Num() + RetiredDeclarations.Num(); }

	UE_API const FStructDeclaration&			GetDeclaration(FBindId Id) const;
	UE_API const FStructDeclaration*			FindDeclaration(FBindId Id) const;
	UE_API void									Validate(const FStructDeclaration& Predeclared) const;

	FDebugIds									GetDebug() const { return Debug; }

private:
	TArray<FStructDeclarationPtr>				Declarations;
	TArray<TUniquePtr<FSchemaBinding>>			Bindings;
	TArray<TUniquePtr<FSchemaBinding>>			RetiredBindings;
	TArray<FStructDeclarationPtr>				RetiredDeclarations;
	const FPredeclarations&						Predeclarations;
	FDebugIds									Debug;

	FSchemaBinding*								Bind(FBindId Id, TConstArrayView<FMemberBinding> Members, FDeclId DeclId);
	FStructDeclarationPtr&						At(FDeclId Id);
};

////////////////////////////////////////////////////////////////////////////////////////////////

// Lookup default instances when delta-saving structs
struct IDefaultStructs
{
	virtual const void* Find(FBindId Id) = 0;
};

// Looks up the ids of runtime typed structs and enums while custom bindings save, diff and load
struct IDynamicIds
{
	virtual FDualStructId	GetStruct	(const void* Struct) const = 0;
	virtual FEnumId			GetEnum		(const void* Enum) const = 0;
};

// Resolves nothing. Default for contexts that save, diff or load no runtime typed structs and enums
UE_API extern const IDynamicIds& GNoDynamicIds;

////////////////////////////////////////////////////////////////////////////////////////////////

// A tagged pointer to either an ICustomBinding or an FSchemaBinding or null
class FStructBinding
{
public:
	FStructBinding() = default;

	explicit FStructBinding(const FSchemaBinding& Schema)
	: Handle(reinterpret_cast<uint64>(&Schema))
	{
		check(&Schema == &AsSchema());
	}

	explicit FStructBinding(const ICustomBinding& Custom)
	: Handle(reinterpret_cast<uint64>(&Custom) | CustomBit)
	{
		check(&Custom == &AsCustom());
	}

	explicit operator bool() const						{ return Handle != 0; }
	bool						IsSchema() const		{ return Handle != 0 && !(Handle & CustomBit); }
	bool						IsCustom() const		{ return !!(Handle & CustomBit); }
	const FSchemaBinding&		AsSchema() const		{ check(IsSchema()); return *reinterpret_cast<const FSchemaBinding*>(Handle); }
	const ICustomBinding&		AsCustom() const		{ check(IsCustom()); return *reinterpret_cast<const ICustomBinding*>(Handle & ~CustomBit); }

private:
	static constexpr uint64		CustomBit = 1;
	uint64						Handle = 0;
};

// Struct bindings, custom bindings always take precedence over schema bindings
struct FBindings
{
	FBindings(const FSchemaBindings& InSchemas, const FCustomBindings& InCustoms) : Schemas(InSchemas), Customs(InCustoms) {}

	UE_API FStructBinding						GetStruct(FBindId Id) const;
	UE_API FStructBinding						GetStruct(FBindId Id, const FStructDeclaration*& OutDeclaration) const;
	UE_API FStructBinding						FindStruct(FBindId Id, const FStructDeclaration*& OutDeclaration, TConstArrayView<FInnerStruct>& OutLoweredInners) const;
	UE_API const FStructDeclaration&			GetDeclaration(FBindId Id) const;
	UE_API const FStructDeclaration*			FindDeclaration(FBindId Id) const;

	FDebugIds									GetDebug() const { return Schemas.GetDebug(); }

private:
	const FSchemaBindings&						Schemas;
	const FCustomBindings&						Customs;
};

// Base context for save and diff operations
struct FBindContext
{
	FBindContext(const FBindings& InBindings, const IDynamicIds& InDynamicIds)
	: DynamicIds(InDynamicIds), Bindings(InBindings) {}

	const IDynamicIds&							DynamicIds;

	FStructBinding								GetStruct(FBindId Id) const { return Bindings.GetStruct(Id); }
	FStructBinding								GetStruct(FBindId Id, const FStructDeclaration*& OutDeclaration) const { return Bindings.GetStruct(Id, OutDeclaration); }
	FStructBinding								FindStruct(FBindId Id, const FStructDeclaration*& OutDeclaration) const
	{
		TConstArrayView<FInnerStruct> LoweredInners;
		return Bindings.FindStruct(Id, OutDeclaration, LoweredInners);
	}
	const FStructDeclaration&					GetDeclaration(FBindId Id) const { return Bindings.GetDeclaration(Id); }
	FDebugIds									GetDebug() const { return Bindings.GetDebug(); }

private:
	FBindings									Bindings;
};

struct FBindDeclarations final : IDeclarations
{
	FBindDeclarations(const FEnumDeclarations& E, const FBindings& B) : Enums(E), Bindings(B) {}

	UE_API virtual const FEnumDeclaration*		Find(FEnumId Id) const override;
	UE_API virtual const FStructDeclaration*	Find(FStructId Id) const override;
	UE_API virtual FDeclId						Lower(FBindId Id) const override;

private:
	const FEnumDeclarations&					Enums;
	FBindings									Bindings;
};

//////////////////////////////////////////////////////////////////////////

// Save -> load struct ids for ESchemaFormat::InMemoryNames, alternative to side-channel with ExtractRuntimeIds()
[[nodiscard]] UE_API TArray<FStructId>			IndexStructRuntimeIds(const FSchemaBatch& Schemas,  FIdIndexerBase& Indexer);
[[nodiscard]] UE_API TArray<FInnerId>			IndexAllRuntimeIds(const FSchemaBatch& Schemas,  FIdIndexerBase& Indexer);
[[nodiscard]] UE_API TConstArrayView<FStructId>	GetStructRuntimeIds(TConstArrayView<FInnerId> AllIds, uint32 NumStructSchemas);

// Save -> load ids for ESchemaFormat::StableNames
struct FIdBinding
{
	TConstArrayView<FNameId>			Names;
	TConstArrayView<FNestedScopeId>		NestedScopes;
	TConstArrayView<FParametricTypeId>	ParametricTypes;
	TConstArrayView<FInnerId>			Schemas;

	FNameId								Remap(FNameId Old) const				{ return Names[Old.Idx]; }
	FMemberId							Remap(FMemberId Old) const				{ return { Remap(Old.Id) }; }
	FFlatScopeId						Remap(FFlatScopeId Old) const			{ return { Remap(Old.Name) }; }
	FNestedScopeId						Remap(FNestedScopeId Old) const			{ return NestedScopes[Old.Idx]; }
	FScopeId							Remap(FScopeId Old) const				{ return Old.IsFlat() ? FScopeId(Remap(Old.AsFlat())) : Old ? FScopeId(Remap(Old.AsNested())) : Old; }
	FConcreteTypenameId					Remap(FConcreteTypenameId Old) const	{ return { Remap(Old.Id) }; }	
	FParametricTypeId					Remap(FParametricTypeId Old) const		{ return ParametricTypes[Old.Idx]; }
	FTypenameId							Remap(FTypenameId Old) const			{ return Old.IsConcrete() ? FTypenameId(Remap(Old.AsConcrete())) : FTypenameId(Remap(Old.AsParametric())); }
	FType								Remap(FType Old) const				{ return { Remap(Old.Scope), Remap(Old.Name) }; }

	template<typename T>
	TOptionalId<T>						Remap(TOptionalId<T> Old) const			{ return Old ? ToOptional(Remap(Old.Get())) : Old; }

	TConstArrayView<FStructId>			GetStructIds(int32 NumStructs) const
	{
		// All saved struct schema ids are lower than enum schema ids
		check(NumStructs <= Schemas.Num());
		return MakeArrayView(reinterpret_cast<const FStructId*>(Schemas.GetData()), NumStructs);
	}
};

struct FIdTranslatorBase
{
	UE_API static uint32 CalculateTranslationSize(int32 NumSavedNames, const FSchemaBatch& Batch);
	UE_API static FIdBinding TranslateIds(FMutableMemoryView To, FIdIndexerBase& Indexer, TConstArrayView<FNameId> TranslatedNames, const FSchemaBatch& From);
};

// Maps saved ids -> runtime load ids for ESchemaFormat::StableNames
struct FIdTranslator : FIdTranslatorBase
{
	template<class NameType>
	FIdTranslator(TIdIndexer<NameType>& Indexer, TConstArrayView<NameType> SavedNames, const FSchemaBatch& Batch)
	{
		Allocator.SetNumUninitialized(CalculateTranslationSize(SavedNames.Num(), Batch));
		
		// Translate names
		TArrayView<FNameId> NewNames(reinterpret_cast<FNameId*>(&Allocator[0]), SavedNames.Num());
		FNameId* NameIt = NewNames.GetData();
		for (const NameType& SavedName : SavedNames)
		{
			(*NameIt++) = Indexer.MakeName(SavedName);
		}

		FMutableMemoryView OtherIds(NameIt, Allocator.Num() - NewNames.Num() * sizeof(FNameId));
		Translation = TranslateIds(/* out */ OtherIds, Indexer, NewNames, Batch);
	}
	
	FIdBinding								Translation;
	TArray<uint8, TInlineAllocator<1024>>	Allocator;
};

UE_API FSchemaBatch*	CreateTranslatedSchemas(const FSchemaBatch& Schemas, FIdBinding NewIds);
UE_API void				DestroyTranslatedSchemas(const FSchemaBatch* Schemas);

} // namespace Ness

#undef UE_API
