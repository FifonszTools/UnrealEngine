// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindInstancedStruct.h"
#include "NessThreadCheck.h"
#include "NessUObjectRuntime.h"
#include "StructUtils/InstancedStructContainer.h"
#include "Templates/Casts.h"

namespace Ness::UE
{

////////////////////////////////////////////////////////////////////////////////////////////////

FInstancedStructBinding::FInstancedStructBinding(TPropertySpecifier<2>& Spec)
	: MemberIds{ GIds.Indexer.NameMember("ScriptStruct"), GIds.Indexer.NameMember("ScriptMemory")}
{
	Spec.Members[0] = GIds.Structs.ScriptStructPtr;
	Spec.Members[1] = SpecDynamicStruct;
}

void FInstancedStructBinding::Save(FMemberBuilder& Dst, const FInstancedStruct& Src, const FInstancedStruct* Default, const FSaveContext& Ctx) const
{
	const TObjectPtr<const UScriptStruct> StructRef(Src.GetScriptStruct());
	Dst.AddStruct(MemberIds[0], GIds.Structs.ScriptStructPtr, SaveStruct(&StructRef, GIds.Structs.ScriptStructPtr, Ctx));

	if (!StructRef)
	{
		return;
	}

	const FBindId BindId = Ctx.DynamicIds.GetStruct(StructRef);

	// todo: revisit for now mimic FInstancedStruct::Serialize as we need harvesting to match
	const void* Baseline = Default && Default->GetScriptStruct() == StructRef
		? Default->GetMemory()
		: (Ctx.Defaults ? Ctx.Defaults->Find(BindId) : nullptr);

	Dst.AddStruct(MemberIds[1], BindId, SaveStructDelta(Src.GetMemory(), FBaseline(Baseline), BindId, Ctx));
}

void FInstancedStructBinding::Load(FInstancedStruct& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader It(Src);

	TObjectPtr<const UScriptStruct> StructRef;
	LoadStruct(&StructRef, It.GrabStruct());

	const UScriptStruct* ScriptStruct = StructRef;
	if (!ScriptStruct)
	{
		Dst.Reset();
		return;
	}

	if (Dst.GetScriptStruct() != ScriptStruct)
	{
		NESS_ASSERT_UNLOCKED();
		Dst.InitializeAs(ScriptStruct);
	}

	LoadStruct(Dst.GetMutableMemory(), It.GrabStruct());
}

bool FInstancedStructBinding::Diff(const FInstancedStruct& A, const FInstancedStruct& B, const FBindContext& Ctx)
{
	if (A.GetScriptStruct() != B.GetScriptStruct())
	{
		return true;
	}
	else if (!A.GetScriptStruct())
	{
		return false;
	}

	const FBindId BindId = Ctx.DynamicIds.GetStruct(A.GetScriptStruct());
	return DiffStructs(A.GetMemory(), B.GetMemory(), BindId, Ctx);
}

////////////////////////////////////////////////////////////////////////////////////////////////

FInstancedStructContainerItemBinding::FInstancedStructContainerItemBinding(TPropertySpecifier<1>& Spec)
	: MemberIds{ GIds.Indexer.NameMember("ScriptMemory") }
{
	Spec.Members[0] = SpecDynamicStruct;
}

void FInstancedStructContainerItemBinding::Save(FMemberBuilder& Dst, const FInstancedStructContainerItem& Src, const FInstancedStructContainerItem* Default, const FSaveContext& Ctx) const
{
	if (!Src.ScriptStruct)
	{
		return;
	}

	const FBindId BindId = Ctx.DynamicIds.GetStruct(Src.ScriptStruct);

	// todo: revisit for now mimic FInstancedStructContainer::Serialize as we need harvesting to match
	const void* Baseline = Ctx.Defaults ? Ctx.Defaults->Find(BindId) : nullptr;

	Dst.AddStruct(MemberIds[0], BindId, SaveStructDelta(Src.Memory, FBaseline(Baseline), BindId, Ctx));
}

void FInstancedStructContainerItemBinding::Load(FInstancedStructContainerItem& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	if (!Dst.ScriptStruct)
	{
		return;
	}

	// The container binding laid this item out from the type range before loading payloads
	check(Dst.Memory);
	LoadSoleStruct(Dst.Memory, Src);
}

bool FInstancedStructContainerItemBinding::Diff(const FInstancedStructContainerItem& A, const FInstancedStructContainerItem& B, const FBindContext& Ctx)
{
	if (A.ScriptStruct != B.ScriptStruct)
	{
		return true;
	}
	else if (!A.ScriptStruct)
	{
		return false;
	}

	return DiffStructs(A.Memory, B.Memory, Ctx.DynamicIds.GetStruct(A.ScriptStruct), Ctx);
}

////////////////////////////////////////////////////////////////////////////////////////////////

FInstancedStructContainerBinding::FInstancedStructContainerBinding(TPropertySpecifier<2>& Spec)
	: IItemRangeBinding(FIds::IndexTypename(ToAnsiView(RangeBindName)))
	, MemberIds{ GIds.Members.Type, GIds.Members.Items }
	, TypeSerializer(Spec, FDualStructId(GIds.Structs.ScriptStructPtr))
{
	Spec.Members[0] = TypeSerializer.SpecMember();
	Spec.Members[1] = DefaultRangeOf(FMemberSpec(GIds.Structs.InstancedStructContainerItem));
}

void FInstancedStructContainerBinding::Save(FMemberBuilder& Dst, const FInstancedStructContainer& Src, const FInstancedStructContainer* Default, const FSaveContext& Ctx) const
{
	FItemTypes Types;
	Types.Reserve(Src.Num());
	for (int32 Index = 0; Index < Src.Num(); ++Index)
	{
		Types.Emplace(Src[Index].GetScriptStruct());
	}

	Dst.Add(MemberIds[0], TypeSerializer.SaveMember(Types, Ctx));

	const FRangeBinding ItemRangeBinding(*this, RangeSizeOf(SizeType{}));
	const FMemberBindType ItemInnermost(DefaultStructBindType);
	FRangeMemberBinding ItemMember = { &ItemInnermost, &ItemRangeBinding, 1, FInnerId(GIds.Structs.InstancedStructContainerItem), 0 };
	Dst.AddRange(MemberIds[1], { ToDeepType(Ctx.Scratch, ItemMember), SaveRange(&Src, ItemMember, Ctx) });
}

void FInstancedStructContainerBinding::Load(FInstancedStructContainer& Dst, FStructLoadView Src, ECustomLoadMethod Method) const
{
	FMemberLoader Loader(Src);

	FItemTypes Types;
	TypeSerializer.LoadMember(Types, Loader);

	// Default-construct every item in one pass so payloads can load in place.
	TArray<FConstStructView> Items;
	Items.Reserve(Types.Num());
	for (const TObjectPtr<const UScriptStruct>& ItemType : Types)
	{
		Items.Emplace(ItemType.Get(), nullptr);
	}
	Dst = Items; // Allocates and default-constructs all items

	const FRangeBinding ItemRangeBinding(*this, RangeSizeOf(SizeType{}));
	LoadRange(&Dst, Loader.GrabRange(), MakeArrayView(&ItemRangeBinding, 1));
}

bool FInstancedStructContainerBinding::Diff(const FInstancedStructContainer& A, const FInstancedStructContainer& B, const FBindContext& Ctx) const
{
	return DiffRanges(&A, &B, *static_cast<const IItemRangeBinding*>(this), FBindId(GIds.Structs.InstancedStructContainerItem), Ctx);
}

void FInstancedStructContainerBinding::ReadItems(FSaveRangeContext& Ctx) const
{
	const FInstancedStructContainer& Container = Ctx.Request.GetRange<FInstancedStructContainer>();
	const int32 CurrentIndex = static_cast<int32>(Ctx.Request.NumRead);

	constexpr uint64 ScratchSize = sizeof(FSaveRangeContext::Scratch);
	constexpr uint64 MaxSliceSize = ScratchSize / sizeof(FInstancedStructContainerItem);
	static_assert(MaxSliceSize > 0);
	static_assert(alignof(FInstancedStructContainerItem) <= alignof(decltype(FSaveRangeContext::Scratch)));

	FInstancedStructContainerItem* ScratchItems = reinterpret_cast<FInstancedStructContainerItem*>(Ctx.Scratch);

	if (Ctx.Request.IsFirstCall())
	{
		Ctx.Items.NumTotal = Container.Num();
		Ctx.Items.Stride = sizeof(FInstancedStructContainerItem);
	}

	const uint64 SliceSize = FMath::Min(MaxSliceSize, Ctx.Items.NumTotal - Ctx.Request.NumRead);
	for (uint64 ItemIndex = 0; ItemIndex < SliceSize; ++ItemIndex)
	{
		const FConstStructView Item = Container[static_cast<int32>(CurrentIndex + ItemIndex)];
		ScratchItems[ItemIndex] = { Item.GetScriptStruct(), const_cast<uint8*>(Item.GetMemory()) };
	}
	Ctx.Items.Slice = { ScratchItems, SliceSize };
}

void FInstancedStructContainerBinding::MakeItems(FLoadRangeContext& Ctx) const
{
	FInstancedStructContainer& Container = Ctx.Request.GetRange<FInstancedStructContainer>();

	constexpr uint64 ScratchSize = sizeof(FLoadRangeContext::Scratch);
	constexpr uint64 MaxSliceSize = ScratchSize / sizeof(FInstancedStructContainerItem);
	static_assert(MaxSliceSize > 0);
	static_assert(alignof(FInstancedStructContainerItem) <= alignof(decltype(FLoadRangeContext::Scratch)));

	FInstancedStructContainerItem* ScratchItems = reinterpret_cast<FInstancedStructContainerItem*>(Ctx.Scratch);

	const int32 CurrentIndex = static_cast<int32>(Ctx.Request.GetIndex());
	check(Ctx.Request.NumTotal() == static_cast<uint64>(Container.Num()));

	// Load() laid the container out from the type range, so items point at memory ready to receive values
	const uint64 NumRemaining = static_cast<uint64>(Container.Num()) - static_cast<uint64>(CurrentIndex);
	const uint64 SliceSize = FMath::Min3(MaxSliceSize, Ctx.Request.NumMore(), NumRemaining);

	for (uint64 ItemIndex = 0; ItemIndex < SliceSize; ++ItemIndex)
	{
		const ::FStructView Item = Container[static_cast<int32>(CurrentIndex + ItemIndex)];
		ScratchItems[ItemIndex] = { Item.GetScriptStruct(), Item.GetMemory() };
	}

	if (Ctx.Request.IsFirstCall())
	{
		Ctx.Items.Set(ScratchItems, SliceSize);
	}
	else
	{
		Ctx.Items.UpdateNum(SliceSize);
	}
}

} // namespace Ness::UE
