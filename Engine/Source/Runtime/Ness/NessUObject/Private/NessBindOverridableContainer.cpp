// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindOverridableContainer.h"
#include "NessBindArray.h"
#include "NessBindContainerHelper.h"
#include "NessLog.h"
#include "NessPropertyBindingFactories.h"
#include "NessUObjectGlobals.h"
#include "Logging/StructuredLog.h"
#include "UObject/OverriddenObjectsExternalHandler.h"
#include "UObject/Package.h"
#include "UObject/UnrealType.h"

namespace Ness::UE
{

////////////////////////////////////////////////////////////////////////////////////////////////

FOverridableMapBindings::~FOverridableMapBindings() = default;

FBindId FOverridableMapBindings::Bind(FMapProperty* Property, FBindId PairId, FMapMemberBindings Members)
{
	return BindMapCustom(Bindings, Property, PairId, Members, /*bOverridable*/ true);
}

FBindId FOverridableMapBindings::Unbind(FMapProperty*, FBindId CustomId)
{
	return UnbindMapCustom(Bindings, CustomId);
}

FORCENOINLINE void FindMapOverrides(const FMapProperty* MapProperty, const FScriptMap& Map, const FScriptMap& Default, const FOverriddenPropertySet& Overrides,
					  TBitArray<>& RemoveIds, TBitArray<>& InsertIds, TBitArray<>& ModifyIds, bool& bIsFullyReplaced)
{
	bIsFullyReplaced = false;

	if (const FOverriddenPropertyNode* MapNode = GetOverriddenNode(Overrides, &Map))
	{
		if (MapNode->GetOperation() == EOverriddenPropertyOperation::Replace)
		{
			bIsFullyReplaced = true;
		}
		else
		{
			FScriptMapHelper MapHelper(MapProperty, &Map);
			FScriptMapHelper DefaultMapHelper(MapProperty, &Default);

			for (const FOverriddenPropertyNode& SubNode : MapNode->GetSubPropertyNodes())
			{
				switch (SubNode.GetOperation())
				{
				case EOverriddenPropertyOperation::Remove:
				{
					const int32 InternalIndex = SubNode.GetNodeID().ToMapInternalIndex(DefaultMapHelper);
					if (InternalIndex != INDEX_NONE)
					{
						check(InternalIndex < Default.GetMaxIndex());
						RemoveIds[InternalIndex] = 1;
					}
					break;
				}
				case EOverriddenPropertyOperation::Add:
				{
					const int32 InternalIndex = SubNode.GetNodeID().ToMapInternalIndex(MapHelper);
					if (InternalIndex != INDEX_NONE)
					{
						check(InternalIndex < Map.GetMaxIndex());
						InsertIds[InternalIndex] = 1;
					}
					break;
				}
				case EOverriddenPropertyOperation::Modified:
				{
					const int32 InternalIndex = SubNode.GetNodeID().ToMapInternalIndex(MapHelper);
					if (InternalIndex != INDEX_NONE)
					{
						check(InternalIndex < Map.GetMaxIndex());
						ModifyIds[InternalIndex] = 1;
					}
					break;
				}
				case EOverriddenPropertyOperation::Externalized:
				{
					// Todo: Handle external objects.
					break;
				}
				default:
					checkf(false, TEXT("Unsupported map operation"));
					break;
				}
			}
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////

// Utilities to allow the overridable array binding to use the underlying array as a set.
// This is so we can use the templated set utilities (Save, Load, Diff, etc).

struct FOverridableScriptArrayLayout
{
	int32 NumBytesPerElement;
	uint32 AlignmentOfElement;
};

class FOverridableScriptArray : public FScriptArray
{
public:

	[[nodiscard]] int32 GetMaxIndex() const
	{
		return Num();
	}
	[[nodiscard]] void* GetData(int32 Index, const FOverridableScriptArrayLayout& Layout)
	{
		void* Elems = FScriptArray::GetData();
		return static_cast<uint8*>(Elems) + (Index * Layout.NumBytesPerElement);
	}
	[[nodiscard]] const void* GetData(int32 Index, const FOverridableScriptArrayLayout& Layout) const
	{
		const void* Elems = FScriptArray::GetData();
		return static_cast<const uint8*>(Elems) + (Index * Layout.NumBytesPerElement);
	}
	void Empty(int32 Slack, const FOverridableScriptArrayLayout& Layout)
	{
		FScriptArray::Empty(Slack, Layout.NumBytesPerElement, Layout.AlignmentOfElement);
	}
	int32 AddUninitialized(const FOverridableScriptArrayLayout& Layout)
	{
		return Add(1, Layout.NumBytesPerElement, Layout.AlignmentOfElement);
	}
	void RemoveAtUninitialized(const FOverridableScriptArrayLayout& Layout, int32 Index)
	{
		FScriptArray::Remove(Index, /*Count*/1, Layout.NumBytesPerElement, Layout.AlignmentOfElement);
	}
};

struct FOverridableArrayPropertyBinding : IItemRangeBinding, FRefCountedCustomBinding
{
	using DeltaBinding = FOverridableArrayPropertyBinding;
	static constexpr bool bIsSet = false;

	const FMemberId 										MemberExternalized;
	const FOverridableScriptArrayLayout						Layout;
	const TInnerProperty<EPropertyKind::Struct>				Inner;
	const TPropertyRangeSerializer<EPropertyKind::Struct>	Range;

	const TPropertyRangeSerializer<EPropertyKind::Struct>& GetKeyRange() const { return Range; }
	const TPropertyRangeSerializer<EPropertyKind::Struct>& GetItemRange() const { return Range; }

	FOverridableArrayPropertyBinding(FArrayProperty* In, FMemberBinding Elem)
		: IItemRangeBinding(GIds.Ranges.TrivialArray)
		, MemberExternalized(GIds.Indexer.NameMember("Externalized"))
		, Layout(In->Inner->GetElementSize(), In->Inner->GetMinAlignment())
		, Inner(In->Inner)
		, Range(Elem)
	{
		check(Inner.bHashable);
		checkf(CastField<FObjectProperty>(Inner.Property.Get()) && Inner.Property->HasAnyPropertyFlags(CPF_PersistentInstance),
			TEXT("Only instanced sub-object arrays can be overridable"));
	}

	inline FStructDeclarationPtr DeclareCustom(FDeclId Id) const
	{
		FMemberId Members[] = { MemberExternalized, GIds.Members.Assign, GIds.Members.Remove, GIds.Members.Insert, GIds.Members.Modify };
		FMemberSpec ExternalizedSpec = FMemberSpec(SpecBool);
		FMemberSpec RangeSpec = Range.SpecMember();
		return Declare({ Id, NoId, 0, EMemberPresence::AllowSparse, Members, { ExternalizedSpec, RangeSpec, RangeSpec, RangeSpec, RangeSpec} });
	}

	inline SIZE_T GetStride() const { return Layout.NumBytesPerElement; }

	inline int32 FindIndex(const FOverridableScriptArray& Array, const void* Elem) const
	{
		int32 Num = Array.Num();
		int32 Result = INDEX_NONE;

		if (const UObject** Obj = (const UObject**)Elem)
		{
			// Mirrors FArrayProperty::SerializeItem's IsEquivalent logic.
			auto IsEquivalent = [](const UObject* A, const UObject* B)
			{
				if (A == B)
				{
					return true;
				}
				return A && B && A->GetFName() == B->GetFName() && A->GetClass() == B->GetClass();
			};

			for (int32 Idx = 0; Idx < Num; ++Idx)
			{
				UObject** TestObj = (UObject**)Array.GetData(Idx, Layout);

				if (TestObj && IsEquivalent(*TestObj, *Obj))
				{
					Result = Idx;
					break;
				}
			}
		}

		return Result;
	}

	inline int32 FindIndexFromNode(const FOverriddenPropertyNodeID& Node, const FOverridableScriptArray& Array) const
	{
		int32 Num = Array.Num();

		for (int32 Idx = 0; Idx < Num; ++Idx)
		{
			UObject** Item = (UObject**)Array.GetData(Idx, Layout);

			if (Node == FOverriddenPropertyNodeID(*Item))
			{
				return Idx;
			}
		}

		return INDEX_NONE;
	}

	inline void SaveOverrides(FMemberBuilder& Dst, const FOverridableScriptArray& Array, const FOverridableScriptArray& Default,
								const FOverriddenPropertySet& Overrides,
								TBitArray<>& RemoveIds, TBitArray<>& InsertIds, TBitArray<>& ModifyIds, bool& bIsFullyReplaced) const
	{
		bIsFullyReplaced = false;

		if (const FOverriddenPropertyNode* ArrayNode = GetOverriddenNode(Overrides, &Array))
		{
			if (ArrayNode->GetOperation() == EOverriddenPropertyOperation::Replace)
			{
				bIsFullyReplaced = true;
			}
			else
			{
				for (const FOverriddenPropertyNode& SubNode : ArrayNode->GetSubPropertyNodes())
				{
					EOverriddenPropertyOperation Op = SubNode.GetOperation();

					switch (Op)
					{
					case EOverriddenPropertyOperation::Remove:
					{
						const int32 DefaultIdx = FindIndexFromNode(SubNode.GetNodeID(), Default);
						if (DefaultIdx != INDEX_NONE)
						{
							RemoveIds[DefaultIdx] = 1;
						}
						else
						{
							UE_LOGFMT(LogNessUObject, VeryVerbose, "Unable to save deleted item '{Item}'.", *SubNode.GetNodeID().ToDebugString());
						}
						break;
					}
					case EOverriddenPropertyOperation::Add:
					{
						const int32 Idx = FindIndexFromNode(SubNode.GetNodeID(), Array);
						if (Idx != INDEX_NONE)
						{
							InsertIds[Idx] = 1;
						}
						else
						{
							UE_LOGFMT(LogNessUObject, VeryVerbose, "Unable to save added item '{Item}'.", *SubNode.GetNodeID().ToDebugString());
						}
						break;
					}
					case EOverriddenPropertyOperation::Modified:
					{
						const int32 Idx = FindIndexFromNode(SubNode.GetNodeID(), Array);
						if (Idx != INDEX_NONE)
						{
							ModifyIds[Idx] = 1;
						}
						else
						{
							UE_LOGFMT(LogNessUObject, VeryVerbose, "Unable to save modified item '{Item}'.", *SubNode.GetNodeID().ToDebugString());
						}
						break;
					}
					case EOverriddenPropertyOperation::Externalized:
					{
						checkf(false, TEXT("Array with Externalized sub-node should not reach SaveOverrides. see FOverridableArrayPropertyBinding::SaveCustom"));
						break;
					}
					default:
						checkf(false, TEXT("Unsupported operation type"));
						break;
					}
				}
			}
		}
	}

	inline void RestoreOverrides(const FOverridableScriptArray& Array, FRangeLoadView Items,
								 FOverriddenPropertySet* Overrides, EOverriddenPropertyOperation Operation) const
	{
		if (Overrides)
		{
			if (Operation == EOverriddenPropertyOperation::Replace)
			{
				RestoreOverriddenOperation(*Overrides, EOverriddenPropertyOperation::Replace, &Array);
			}
			else if (Operation == EOverriddenPropertyOperation::Add ||
					 Operation == EOverriddenPropertyOperation::Remove ||
					 Operation == EOverriddenPropertyOperation::Modified)
			{
				// We need to add a temporary item to the array which we will remove
				// after iterating over the items.
				FOverridableScriptArray& MutArray = const_cast<FOverridableScriptArray&>(Array);

				int32 TmpIdx;
				void* Tmp = AddItem(MutArray, /* out */ TmpIdx);
				for (FStructLoadView Item : Items.AsStructs())
				{
					LoadStruct(Tmp, Item);

					UObject** SubObjectPtr = nullptr;

					// The list of removed overrides is comprised of archetype sub-objects
					// which do not live under an object's own array so we use them directly.
					if (Operation == EOverriddenPropertyOperation::Remove)
					{
						SubObjectPtr = (UObject**)Tmp;
					}
					else
					{
						int32 Idx = FindIndex(Array, Tmp);

						if (Idx != INDEX_NONE && Idx != TmpIdx)
						{
							SubObjectPtr = (UObject**)Array.GetData(Idx, Layout);
						}
					}

					if (SubObjectPtr && *SubObjectPtr)
					{
						// Need to fetch the ArrayNode every loop as the previous iteration might have reallocated the node.
						if (FOverriddenPropertyNode* ArrayNode = RestoreOverriddenOperation(*Overrides, EOverriddenPropertyOperation::Modified, &Array))
						{
							// Rebuild the overridden info
							Overrides->RestoreSubObjectOperation(Operation, *ArrayNode, *SubObjectPtr);
						}
					}
				}

				Inner.DestroyItem(Tmp);
				MutArray.RemoveAtUninitialized(Layout, TmpIdx);
			}
			else
			{
				checkf(false, TEXT("Unsupported override operation for arrays"));
			}
		}
	}

	inline void LoadExternalized(FOverridableScriptArray& Array, FOverriddenPropertySet* Overrides) const
	{
		if (!Overrides)
		{
			return;
		}

		// Restore the externalized setting
		FPropertyVisitorPath FoundPath;
		if (FOverriddenPropertyNode* ArrayNode = RestoreOverriddenOperation(*Overrides, EOverriddenPropertyOperation::Modified, &Array, &FoundPath))
		{
			Overrides->RestoreSubPropertyOperation(EOverriddenPropertyOperation::Externalized, *ArrayNode, FOverriddenPropertyNodeID());

			// Resolve External Objects and associated overrides
			// TODO: do not rely on GetExternalOverrides, only the internal call to gather AR tags
			UObject* Owner = Overrides->GetOwner();
			const FProperty* Property = FoundPath.Top().Property;
			FOverridableObjectArrayOverrides ArrayOverrides;
		#if WITH_EDITOR
			auto& Handler = FPropertyArrayExternalObjectHandler::Get();
			Handler.GetExternalOverrides(Owner, Property, &ArrayOverrides);
		#endif
			// Restore operations
			// Array manipulation currently handled by GetExternalOverrides
			for (UObject* Remove : ArrayOverrides.RemovedArchetypes)
			{
				Overrides->RestoreSubObjectOperation(EOverriddenPropertyOperation::Remove, *ArrayNode, Remove);
			}
			for (UObject* Add : ArrayOverrides.Added)
			{
				Overrides->RestoreSubObjectOperation(EOverriddenPropertyOperation::Add, *ArrayNode, Add);
			}
		}
	}

	inline void DestroyElem(FOverridableScriptArray& Array, int32 Idx) const
	{
		if (Idx < Array.Num())
		{
			Inner.DestroyItem(Array.GetData(Idx, Layout));
		}
	}

	inline void RemoveElem(FOverridableScriptArray& Array, const void* Elem) const
	{
		if (int32 Idx = FindIndex(Array, Elem); Idx != INDEX_NONE)
		{
			DestroyElem(Array, Idx);
			Array.Remove(Idx, 1, 8, 16);
		}
	}

	inline bool HasItem(const FOverridableScriptArray& Array, const void* Elem) const
	{
		return FindIndex(Array, Elem) != INDEX_NONE;
	}

	inline bool HasKey(const FOverridableScriptArray& Array, const void* Elem) const
	{
		return HasItem(Array, Elem);
	}

	inline void DestroyAll(FOverridableScriptArray& Array) const
	{
		for (int32 Idx = 0; Idx < Array.Num(); ++Idx)
		{
			void* Item = Array.GetData(Idx, Layout);
			DestroyValue(Inner.Property.Get(), Item);
		}
	}

	virtual void ReadItems(FSaveRangeContext& Ctx) const override
	{
		const FScriptArray& Array = Ctx.Request.GetRange<FScriptArray>();
		Ctx.Items.SetAll(Array.GetData(), static_cast<uint64>(Array.Num()), static_cast<uint32>(GetStride()));
	}

	virtual void MakeItems(FLoadRangeContext& Ctx) const override
	{
		FScriptArray& Array = Ctx.Request.GetRange<FScriptArray>();

		SIZE_T Stride = GetStride();

		int32 NewNum = static_cast<int32>(Ctx.Request.NumTotal());
		Array.SetNumUninitialized(NewNum, static_cast<int32>(Stride), Layout.AlignmentOfElement);
		if (NewNum)
		{
			FMemory::Memzero(Array.GetData(), NumBytes(NewNum, Stride));
		}

		Ctx.Items.Set(Array.GetData(), static_cast<uint64>(NewNum), static_cast<uint32>(Stride));
	}

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override
	{
		const FOverridableScriptArray& Array = *static_cast<const FOverridableScriptArray*>(Src);
		const FOverriddenPropertySet* Overrides = GetSaveOverrides();

		if (Overrides && IsExternalizedArray(GetOverriddenNode(*Overrides, &Array)))
		{
			Dst.AddLeaf(MemberExternalized, FUnpackedLeafType(ELeafType::Bool, ELeafWidth::B8), NoId, 1u);
			return;
		}
		SaveSetOverrides(*this, Dst, Array, static_cast<const FOverridableScriptArray*>(Base.Get()), Ctx, Overrides);
	}

	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override
	{
		check(Method == ECustomLoadMethod::Assign);
		FOverriddenPropertySet* Overrides = GetRestoreOverrides();
		FMemberLoader Member(Src);
		bool bLoadExternalized = false;
		FOverridableScriptArray& Array = *static_cast<FOverridableScriptArray*>(Dst);
		if (Member.HasMore() && Member.PeekName() == FOptionalMemberId(MemberExternalized))
		{
			bLoadExternalized = Member.GrabLeaf().AsBool();
			// if there's an externalized member there shouldn't be any additional emitted member
			checkf(!bLoadExternalized || !Member.HasMore(), TEXT("No more member should be present if the overridable array is externalized"));
		}

		if (!bLoadExternalized)
		{
			LoadSetOverrides(*this, Array, Src, Overrides);
		}
		else
		{
			LoadExternalized(Array, Overrides);
		}
	}

	virtual bool DiffCustom(const void* A, const void* B, const FBindContext&) const override
	{
		return DiffSet(*this, *static_cast<const FOverridableScriptArray*>(A), *static_cast<const FOverridableScriptArray*>(B));
	}

	// Load into empty array
	inline void AssignEmpty(FOverridableScriptArray& Dst, FRangeLoadView Src) const
	{
		SIZE_T Stride = GetStride();
		uint8* It = SetNumUninitialized(Dst, Layout, Src.Num());
		InitStridedItems(Inner, It, Src.Num(), Stride);

		for (FStructLoadView Item : Src.AsStructs())
		{
			LoadStruct(It, Item);
			It += Stride;
		}
	}

	inline void* AddItem(FOverridableScriptArray& Dst, int32& OutIdx) const
	{
		OutIdx = Dst.AddUninitialized(Layout);
		void* Out = Dst.GetData(OutIdx, Layout);
		Inner.InitItem(Out);
		return Out;
	}

	// Load structs into non-empty array
	inline void InsertNonEmpty(FOverridableScriptArray& Dst, FRangeLoadView Src) const
	{
		// Written to avoid FProperty::CopyCompleteValue_InContainer dependency
		// Items are loaded directly into a temporary entry at the end of the array
		// and then removed if a duplicate existed. When FindIndex resolves to an
		// existing slot (exact match or archetype/name-equivalent match), that slot
		// is overwritten with the freshly-loaded item (mirrors FArrayProperty::SerializeItem's
		// SetObjectPropertyValue).

		int32 TmpIdx;
		void* Tmp = AddItem(Dst, /* out */ TmpIdx);
		for (FStructLoadView Item : Src.AsStructs())
		{
			LoadStruct(Tmp, Item);
			int32 FoundIdx = FindIndex(Dst, Tmp);

			if (FoundIdx == TmpIdx)
			{
				Tmp = AddItem(Dst, /* out */ TmpIdx);
			}
			else
			{
				Inner.Property->CopyCompleteValue(Dst.GetData(FoundIdx, Layout), Tmp);
			}
		}

		Inner.DestroyItem(Tmp);
		Dst.RemoveAtUninitialized(Layout, TmpIdx);

		check(Dst.NumUnchecked() >= Src.Num());
	}

	inline void Remove(FOverridableScriptArray& Dst, FRangeLoadView Src) const
	{
		TArray<uint8, TInlineAllocator<64>> Buffer;
		Buffer.SetNumUninitialized(Inner.Size);
		Inner.InitItem(Buffer.GetData());
		void* Tmp = Buffer.GetData();

		for (FStructLoadView Item : Src.AsStructs())
		{
			LoadStruct(Tmp, Item);
			RemoveElem(Dst, Tmp);
		}

		Inner.DestroyItem(Tmp);
	}

	inline void DestroyRemoved(FOverridableScriptArray& Dst, int32 Idx) const
	{
		checkSlow(Idx < Dst.GetMaxIndex());
		checkSlow(!Dst.IsValidIndex(Idx));
		void* Elem = Dst.GetData(Idx, Layout);
		Inner.DestroyItem(Elem);
	}
};

////////////////////////////////////////////////////////////////////////////////////////////////

FOverridableArrayBindings::~FOverridableArrayBindings() = default;

FBindId FOverridableArrayBindings::Bind(FArrayProperty* Property, FMemberBinding InnerBinding)
{
	FArrayPropertyInfo Info(Property);

	check(Info.IsTrivial());

	FSplitType Param = InnerBinding.IndexParameterName(GIds.Indexer);
	FBindId BindId(IndexParametricUEStruct(GIds.Scopes.CoreUObject, GIds.Templates.OverridableArray, { Param.BindType }));

	if (TUniquePtr<FRefCountedCustomBinding>* Cached = Bindings.Find(BindId))
	{
		++(*Cached)->RefCount;
		return BindId;
	}

	FDeclId DeclId = Param.IsLowered()
		? FDeclId(IndexParametricUEStruct(GIds.Scopes.CoreUObject, GIds.Templates.OverridableArray, { Param.DeclType }))
		: LowerCast(BindId);

	FOverridableArrayPropertyBinding* New = new FOverridableArrayPropertyBinding(Property, InnerBinding);
	GUE.Customs.BindStruct(BindId, *New, New->DeclareCustom(DeclId), {});
	Bindings.Emplace(BindId, TUniquePtr<FRefCountedCustomBinding>(New));
	return BindId;
}

void FOverridableArrayBindings::Unbind(FBindId Id, FArrayProperty*)
{
	TUniquePtr<FRefCountedCustomBinding>& Cached = Bindings.FindChecked(Id);
	if (--Cached->RefCount == 0)
	{
		GUE.Customs.DropStruct(Id);
		GUE.Factories->ExpiredBindings.Push(MoveTemp(Cached));
		Bindings.Remove(Id);
	}
}

} // namespace Ness::UE
