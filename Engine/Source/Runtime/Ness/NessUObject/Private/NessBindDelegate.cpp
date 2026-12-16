// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindDelegate.h"
#include "NessBindContainerHelper.h"
#include "NessPropertyBindingFactories.h"
#include "NessUObjectGlobals.h"
#include "Misc/DefinePrivateMemberPtr.h"
#include "UObject/UnrealType.h"

using FUnicastScriptDelegate = TScriptDelegate<FNotThreadSafeNotCheckedDelegateMode>;
using FMulticastInvocationList = TArray<FUnicastScriptDelegate>;
using FMulticastInvocationView = TConstArrayView<FUnicastScriptDelegate>;
using FDelegateBase = TDelegateAccessHandlerBase<FNotThreadSafeDelegateMode>;

// Temp hacks. Long-term either add FProperty getters for ctor/dtor/hash function pointers
// and delegate APIs for non-intrusive serialization or integrate Ness::UE into Core/CoreUObject
UE_DEFINE_PRIVATE_MEMBER_PTR(TArray<FName>, GFieldPathPath, FFieldPath, Path);
UE_DEFINE_PRIVATE_MEMBER_PTR(TWeakObjectPtr<UStruct>, GFieldPathOwner, FFieldPath, ResolvedOwner);
UE_DEFINE_PRIVATE_MEMBER_PTR(FWeakObjectPtr, GDelegateObject, FScriptDelegate, Object);
UE_DEFINE_PRIVATE_MEMBER_PTR(FName, GDelegateFunctionName, FScriptDelegate, FunctionName);
UE_DEFINE_PRIVATE_MEMBER_PTR(FWeakObjectPtr, GUnicastDelegateObject, FUnicastScriptDelegate, Object);
UE_DEFINE_PRIVATE_MEMBER_PTR(FName, GUnicastDelegateFunctionName, FUnicastScriptDelegate, FunctionName);
UE_DEFINE_PRIVATE_MEMBER_PTR(FMulticastInvocationList, GMulticastDelegateInvocationList, FMulticastScriptDelegate, InvocationList);
UE_DEFINE_PRIVATE_MEMBER_PTR(bool, GSparseDelegateIsBound, FSparseDelegate, bIsBound);

#if UE_DETECT_DELEGATES_RACE_CONDITIONS && 0
UE_DEFINE_PRIVATE_MEMBER_PTR(FMRSWRecursiveAccessDetector, GDelegateAccessDetector, FDelegateBase, AccessDetector);
struct FDelegateAccess : public FDelegateBase
{
	struct FReadScope : public FDelegateBase::FReadAccessScope
	{
		explicit FReadScope(const FDelegateBase& In) : FDelegateBase::FReadAccessScope(In.*GDelegateAccessDetector) {}
	};
	struct FWriteScope : public FDelegateBase::FWriteAccessScope
	{
		explicit FWriteScope(FDelegateBase& In) : FDelegateBase::FWriteAccessScope(In.*GDelegateAccessDetector) {}
	};
};
#else
struct FDelegateAccess
{
	struct FReadScope { FReadScope(const FDelegateBase& In) {} };
	using FWriteScope = FReadScope;
};
#endif // UE_DETECT_DELEGATES_RACE_CONDITIONS

namespace Ness::UE
{

////////////////////////////////////////////////////////////////////////////////////////////////

static FTypedRange SaveNames(TConstArrayView<FName> Names, const FSaveContext& Ctx)
{
	FBindId Id = GIds.Structs.Name;
	FStructRangeSaver Out(Ctx.Scratch, Names.Num());
	for (FName Name : Names)
	{
		Out.AddItem(SaveStruct(&Name, Id, Ctx));
	}
	return Out.Finalize(MakeStructRangeType(DefaultRangeMax, Id));
}

static void LoadNames(TArray<FName>& Dst, FStructRangeLoadView Src)
{
	Dst.SetNumUninitialized(static_cast<int32>(Src.Num()));
	FName* DstIt = Dst.GetData();
	for (FStructLoadView Name : Src)
	{
		LoadStruct(DstIt++, Name);
	}
}

FFieldPathBinding::FFieldPathBinding(TPropertySpecifier<2>& Spec)
: MemberIds{GIds.Members.Path, GIds.Members.Owner}
{
	Spec.Members[0] = DefaultRangeOf(GIds.Structs.Name);
	Spec.Members[1] = GIds.Structs.WeakObjectPtr;
}

void FFieldPathBinding::Save(FMemberBuilder& Dst, const FFieldPath& Src, const FFieldPath*, const FSaveContext& Ctx) const
{
	Dst.AddRange(GIds.Members.Path, SaveNames(Src.*GFieldPathPath, Ctx));
	Dst.AddStruct(GIds.Members.Owner, GIds.Structs.WeakObjectPtr, SaveStruct(&(Src.*GFieldPathOwner), GIds.Structs.WeakObjectPtr, Ctx));
}

void FFieldPathBinding::Load(FFieldPath& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	Dst.Reset(); // ClearCachedField() more optimal
	LoadNames(Dst.*GFieldPathPath, Members.GrabRange().AsStructs());
	LoadStruct(&(Dst.*GFieldPathOwner), Members.GrabStruct());
}

bool FFieldPathBinding::Diff(const FFieldPath& A, const FFieldPath& B, const FBindContext&)
{
	return A != B;
}

////////////////////////////////////////////////////////////////////////////////////////////////

FDelegateBinding::FDelegateBinding(TPropertySpecifier<2>& Out)
: MemberIds{GIds.Members.Object, GIds.Members.Function}
{
	Out.SetMembers(GIds.Structs.WeakObjectPtr, GIds.Structs.Name);
}

void FDelegateBinding::Save(FMemberBuilder& Dst, const FScriptDelegate& Src, const FScriptDelegate* Default, const FSaveContext& Ctx) const
{
	FDelegateAccess::FReadScope Scope(Src);
	Dst.AddStruct(GIds.Members.Object, GIds.Structs.WeakObjectPtr, SaveStruct(&(Src.*GDelegateObject), GIds.Structs.WeakObjectPtr, Ctx));
	Dst.AddStruct(GIds.Members.Function, GIds.Structs.Name, SaveStruct(&(Src.*GDelegateFunctionName), GIds.Structs.Name, Ctx));
}

void FDelegateBinding::Load(FScriptDelegate& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Members(Src);
	FDelegateAccess::FWriteScope Scope(Dst);
	LoadStruct(&(Dst.*GDelegateObject), Members.GrabStruct());
	LoadStruct(&(Dst.*GDelegateFunctionName), Members.GrabStruct());
	if ((Dst.*GDelegateFunctionName).IsNone())
	{
		Dst.Clear();
	}
}

bool FDelegateBinding::Diff(const FScriptDelegate& A, const FScriptDelegate& B, const FBindContext&)
{
	return A != B;
}

////////////////////////////////////////////////////////////////////////////////////////////////

static void SaveUnicastDelegate(FMemberBuilder& Dst, const FUnicastScriptDelegate& Src, const FSaveContext& Ctx)
{
	Dst.AddStruct(GIds.Members.Object, GIds.Structs.WeakObjectPtr, SaveStruct(&(Src.*GUnicastDelegateObject), GIds.Structs.WeakObjectPtr, Ctx));
	Dst.AddStruct(GIds.Members.Function, GIds.Structs.Name, SaveStruct(&(Src.*GUnicastDelegateFunctionName), GIds.Structs.Name, Ctx));
}

static void LoadUnicastDelegate(FUnicastScriptDelegate& Dst, FStructLoadView Src)
{
	FMemberLoader Members(Src);
	LoadStruct(&(Dst.*GUnicastDelegateObject), Members.GrabStruct());
	LoadStruct(&(Dst.*GUnicastDelegateFunctionName), Members.GrabStruct());
}

static FTypedRange SaveInvocations(const FMulticastInvocationList& In, const FSaveContext& Ctx)
{
	FBindId ItemId = GIds.Structs.Delegate;
	FDeepMemberType Member = MakeStructRangeType(DefaultRangeMax, ItemId);
	if (int32 NumTotal = In.Num())
	{
		TBitArray<> Keep;
		Keep.Reserve(NumTotal);
		for (const FUnicastScriptDelegate& Invocation : In)
		{
			Keep.Add(!Invocation.IsCompactable());
		}

		if (int32 NumKept = Keep.CountSetBits())
		{
			const FStructDeclaration& ItemDecl = Ctx.GetDeclaration(ItemId);
			const FUnicastScriptDelegate* Src = In.GetData();
			FStructRangeSaver Dst(Ctx.Scratch, static_cast<uint64>(NumKept));
			FMemberBuilder Tmp;
			for (int32 Idx = 0; Idx < NumTotal; ++Idx)
			{
				if (Keep[Idx])
				{
					SaveUnicastDelegate(/* out */ Tmp, Src[Idx], Ctx);
					Dst.AddItem(Tmp.BuildAndReset(Ctx.Scratch, ItemDecl, GIds.Debug));
				}
			}
			return Dst.Finalize(Member);
		}
	}

	return {Member, nullptr};
}

static FStructDeclarationPtr DeclareMulticastDelegate()
{
	return Declare({GIds.Structs.MulticastDelegate, NoId, 0, EMemberPresence::RequireAll, {GIds.Members.Invocations}, {DefaultRangeOf(GIds.Structs.Delegate)}});
}

static void SaveMulticastDelegate(FMemberBuilder& Dst, const FMulticastScriptDelegate& Src, const FSaveContext& Ctx)
{
	FDelegateAccess::FReadScope Scope(Src);
	Dst.AddRange(GIds.Members.Invocations, SaveInvocations(Src.*GMulticastDelegateInvocationList, Ctx));
}

static void SaveEmptyMulticastDelegate(FMemberBuilder& Dst)
{
	Dst.AddRange(GIds.Members.Invocations, { MakeStructRangeType(DefaultRangeMax, GIds.Structs.Delegate), nullptr });
}

static void LoadInvocations(FMulticastInvocationList& Dst, FStructRangeLoadView Src)
{
	Dst.Reset(static_cast<int32>(Src.Num()));
	for (FStructLoadView Invocation : Src)
	{
		LoadUnicastDelegate(Dst.AddDefaulted_GetRef(), Invocation);
	}
}

static void LoadMulticastDelegate(FMulticastScriptDelegate& Dst, FMemberLoader& Src)
{
	FDelegateAccess::FWriteScope Scope(Dst);
	LoadInvocations(Dst.*GMulticastDelegateInvocationList, Src.GrabRange().AsStructs());
}

inline bool DiffInvocations(TConstArrayView<FUnicastScriptDelegate> A, TConstArrayView<FUnicastScriptDelegate> B)
{
	if (A.Num() + B.Num() == 0)
	{
		return false;
	}

	const FUnicastScriptDelegate* EndA = A.GetData() + A.Num();
	const FUnicastScriptDelegate* EndB = B.GetData() + B.Num();
	for (const FUnicastScriptDelegate* ItA = A.GetData(), *ItB = B.GetData(); true; ++ItA, ++ItB)
	{
		for (; ItA != EndA && ItA->IsCompactable(); ++ItA) {}
		for (; ItB != EndB && ItB->IsCompactable(); ++ItB) {}

		if (ItA == EndA || ItB == EndB)
		{
			return ItA != EndA || ItB != EndB;
		}
		else if (*ItA != *ItB)
		{
			return true;
		}
	}
}

static bool DiffMulticastDelegate(const FMulticastScriptDelegate& A, const FMulticastScriptDelegate& B)
{
	return DiffInvocations(A.*GMulticastDelegateInvocationList, B.*GMulticastDelegateInvocationList);
}

FMulticastInlineDelegateBinding::FMulticastInlineDelegateBinding(TPropertySpecifier<1>& Spec)
: MemberIds{GIds.Members.Invocations}
{
	Spec.Members[0] = DefaultRangeOf(GIds.Structs.Delegate);
}

void FMulticastInlineDelegateBinding::Save(FMemberBuilder& Dst, const FMulticastScriptDelegate& Src, const FMulticastScriptDelegate* Default, const FSaveContext& Ctx) const
{
	SaveMulticastDelegate(Dst, Src, Ctx);
}

void FMulticastInlineDelegateBinding::Load(FMulticastScriptDelegate& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	check(Method == ECustomLoadMethod::Assign);
	FMemberLoader Members(Src);
	LoadMulticastDelegate(Dst, Members);
}

bool FMulticastInlineDelegateBinding::Diff(const FMulticastScriptDelegate& A, const FMulticastScriptDelegate& B, const FBindContext&)
{
	return DiffMulticastDelegate(A, B);
}

////////////////////////////////////////////////////////////////////////////////////////////////

struct FMulticastSparseDelegateBinding final : FRefCountedCustomBinding
{
	explicit FMulticastSparseDelegateBinding(const USparseDelegateFunction* SignatureFunction)
	: OwningClassName(SignatureFunction->OwningClassName)
	, DelegateName(SignatureFunction->DelegateName)
	{}

	const FName OwningClassName;
	const FName DelegateName;

	virtual void SaveCustom(FMemberBuilder& Dst, const void* Src, FBaseline Base, const FSaveContext& Ctx) const override
	{
		Save(Dst, *static_cast<const FSparseDelegate*>(Src), Ctx);
	}

	virtual void LoadCustom(void* Dst, FStructLoadView Src, ECustomLoadMethod Method) const override
	{
		check(Method == ECustomLoadMethod::Assign);
		Load(*static_cast<FSparseDelegate*>(Dst), Src);
	}

	virtual bool DiffCustom(const void* A, const void* B, const FBindContext&) const override
	{
		return Diff(*static_cast<const FSparseDelegate*>(A), *static_cast<const FSparseDelegate*>(B));
	}

	const FMulticastScriptDelegate* GetMulticastDelegate(const FSparseDelegate& Sparse) const
	{
		if (Sparse.IsBound())
		{
			const UObject* Owner = FSparseDelegateStorage::ResolveSparseOwner(Sparse, OwningClassName, DelegateName);
			return FSparseDelegateStorage::GetMulticastDelegate(Owner, DelegateName);
		}
		return nullptr;
	}

	void Save(FMemberBuilder& Dst, const FSparseDelegate& Src, const FSaveContext& Ctx) const
	{
		if (const FMulticastScriptDelegate* Delegate = GetMulticastDelegate(Src))
		{
			SaveMulticastDelegate(Dst, *Delegate, Ctx);
		}
		else
		{
			SaveEmptyMulticastDelegate(Dst);
		}
	}

	void Load(FSparseDelegate& Dst, FStructLoadView Src) const
	{
		if (Dst.IsBound())
		{
			UObject* Owner = FSparseDelegateStorage::ResolveSparseOwner(Dst, OwningClassName, DelegateName);
			FSparseDelegateStorage::Clear(Owner, DelegateName);
			Dst.*GSparseDelegateIsBound = false;
		}

		// An unbound delegate is saved without invocations
		FMemberLoader Members(Src);
		FMulticastScriptDelegate Tmp;
		LoadMulticastDelegate(Tmp, Members);
		if (Tmp.IsBound())
		{
			UObject* Owner = FSparseDelegateStorage::ResolveSparseOwner(Dst, OwningClassName, DelegateName);
			FSparseDelegateStorage::SetMulticastDelegate(Owner, DelegateName, MoveTemp(Tmp));
			Dst.*GSparseDelegateIsBound = true;
		}
	}

	bool Diff(const FSparseDelegate& SparseA, const FSparseDelegate& SparseB) const
	{
		const FMulticastScriptDelegate* A = GetMulticastDelegate(SparseA);
		const FMulticastScriptDelegate* B = GetMulticastDelegate(SparseB);
		if (A && B)
		{
			return DiffMulticastDelegate(*A, *B);
		}
		return !!A != !!B;
	}
};

FSparseDelegateBindings::FSparseDelegateBindings()
: Declaration(DeclareMulticastDelegate())
{}

FSparseDelegateBindings::~FSparseDelegateBindings() = default;

FBindId FSparseDelegateBindings::Bind(FBindId Owner, FMulticastSparseDelegateProperty* Property)
{
	FType MulticastSparseDelegate = GIds.Indexer.Resolve(GIds.Structs.MulticastSparseDelegate);
	FType OwnerParam = GIds.Indexer.Resolve(Owner);
	FType PropertyParam = { GIds.Scopes.CoreUObject, FTypenameId(GIds.Indexer.NameType(Property->GetFName())) };
	FType UniqueBindName = GIds.Indexer.MakeParametricType(MulticastSparseDelegate, {OwnerParam, PropertyParam});
	FBindId Id = GIds.Indexer.IndexBindId(UniqueBindName);

	if (TUniquePtr<FRefCountedCustomBinding>* Cached = Bindings.Find(Id))
	{
		++(*Cached)->RefCount;
		return Id;
	}

	FRefCountedCustomBinding* New = new FMulticastSparseDelegateBinding(CastChecked<USparseDelegateFunction>(Property->SignatureFunction));
	GUE.Customs.BindStruct(Id, *New, FStructDeclarationPtr(Declaration), {});
	Bindings.Emplace(Id, TUniquePtr<FRefCountedCustomBinding>(New));
	return Id;
}

void FSparseDelegateBindings::Unbind(FBindId Id)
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
