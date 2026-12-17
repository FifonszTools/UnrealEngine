// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindMember.h"
#include "NessDeclare.h"
#include "NessInternalBuild.h"
#include "NessInternalDeclare.h"
#include "NessSaveMember.h"
#include "NessVisitDeclaration.h"

namespace Ness
{

FBuiltStruct* FOutMemberBase::SaveStructFull(const void* Struct) const
{
	FOutMember& Out = Ref;
	const FStructDeclaration& Declaration = Ness::SaveStructFull(/* out */ Out.Tmp, Struct, Out.Id, Out.Ctx);
	return Out.Tmp.BuildAndReset(Out.Ctx.Scratch, Declaration, Out.Ctx.GetDebug());
}

FBuiltStruct* FOutMemberBase::SaveStructDelta(const void* Struct, FBaseline Base) const
{
	FOutMember& Out = Ref;
	const FStructDeclaration& Declaration = Ness::SaveStructDelta(/* out */ Out.Tmp, Struct, Base, Out.Id, Out.Ctx);
	return Out.Tmp.BuildAndReset(Out.Ctx.Scratch, Declaration, Out.Ctx.GetDebug());
}

void FOutRangeBase::AssignRange(FBuiltRange* Range) const
{
	if (Slot)
	{
		checkf(!*Slot, TEXT("Nested range was already allocated"));
		*Slot = Range;
	}
	else
	{
		Ref.Assign({.Range = Range});
	}
}

FOutItems FOutRangeBase::NewItems(uint64 NumItems, SIZE_T ItemSize, bool bZero) const
{
	FBuiltRange* Range = nullptr;
	uint8* Data = nullptr;
	if (NumItems)
	{
		Range = FBuiltRange::Create(Ref.Ctx.Scratch, NumItems, ItemSize);
		Data = Range->Data;
		if (bZero)
		{
			FMemory::Memzero(Data, NumItems * ItemSize);
		}
	}

	AssignRange(Range);
	return { Ref, Data, NumItems };
}

FOutStructItems FOutRangeBase::NewStructItems(uint64 NumItems, bool bDelta, const void* Default) const
{
	FOutStructItems Out{NewItems(NumItems, sizeof(FBuiltStruct*), /* zero */ true)};
	Out.bFull = !bDelta;
	if (NumItems)
	{
		const FSaveContext& Ctx = Ref.Ctx;
		Out.Binding = Ctx.GetStruct(Ref.Id, /* out */ Out.Declaration);

		// Mirrors SaveStructRange() in NessSave.cpp
		if (bDelta)
		{
			Out.Default = Default ? Default : (Ctx.Defaults ? Ctx.Defaults->Find(Ref.Id) : nullptr);
		}
	}
	return Out;
}

////////////////////////////////////////////////////////////////////////////////////////////////

FStructDeclarationPtr DeclareInterlaced(
	const FSchemaBinding& Schema, const FStructDeclaration& SchemaDecl, const FInterlacedMembers& Own,
	TArrayView<uint16> OutSchemaEnds, InnerStructArray& OutLoweredInners, FDebugIds Debug)
{
	const TConstArrayView<FMemberId> SchemaNames = SchemaDecl.GetMemberOrder();
	const uint16 NumSchemaNames = SchemaDecl.NumMembers;
	const int32* SchemaOffsets = Schema.GetOffsets() + Schema.HasSuper();
	check(Schema.NumMembers == NumSchemaNames + Schema.HasSuper());
	check(Own.Sections.Num() == OutSchemaEnds.Num());
	check(Own.Names.Num() == Own.Specs.Num());

	for (FMemberId Name : Own.Names)
	{
		checkf(!SchemaNames.Contains(Name), TEXT("'%s' in '%s' is already schema-bound, only list members that the schema binding lacks"),
			*Debug.Print(Name), *Debug.Print(UpCast(SchemaDecl.Id)));
	}

	// Sections are placed by offset, which only gives the same order in all builds if schema-bound members are ordered by offset too
	for (uint16 Idx = 1; Idx < NumSchemaNames; ++Idx)
	{
		checkf(SchemaOffsets[Idx - 1] <= SchemaOffsets[Idx], TEXT("'%s' in '%s' has a lower offset than the preceding schema-bound member, interlaced bindings need schema-bound members ordered by offset"),
			*Debug.Print(SchemaNames[Idx]), *Debug.Print(UpCast(SchemaDecl.Id)));
	}

	// Place each section before the first remaining schema-bound member at its offset or higher
	uint16 SchemaEnd = 0;
	for (int32 Idx = 0; Idx < Own.Sections.Num(); ++Idx)
	{
		for (; SchemaEnd < NumSchemaNames && SchemaOffsets[SchemaEnd] < Own.Sections[Idx].Offset; ++SchemaEnd) {}
		OutSchemaEnds[Idx] = SchemaEnd;
	}

	// Either side may lack metadata, members of that side get zeroed metadata when the other side has some
	const uint8* SchemaMetadata = SchemaDecl.HasMetadata() ? GetMetadataPtr(SchemaDecl) : nullptr;
	const uint8* OwnMetadata = Own.Metadata.Data.IsEmpty() ? nullptr : static_cast<const uint8*>(Own.Metadata.Data.GetData());
	check(!OwnMetadata || Own.Metadata.Data.GetSize() == Own.Names.Num() * Own.Metadata.MemberSize);
	check(!OwnMetadata || !SchemaMetadata || (Own.Metadata.MemberSize == SchemaDecl.MemberMetadataSize && Own.Metadata.MemberAlignment == SchemaDecl.MemberMetadataAlignment));
	const uint8 MetadataSize = SchemaMetadata ? SchemaDecl.MemberMetadataSize : OwnMetadata ? Own.Metadata.MemberSize : 0;
	const ELeafWidth MetadataAlignment = SchemaMetadata ? SchemaDecl.MemberMetadataAlignment : Own.Metadata.MemberAlignment;

	TArray<FMemberId, TInlineAllocator<64>> Names;
	TArray<FMemberSpec, TInlineAllocator<64>> Specs;
	TArray<uint8, TInlineAllocator<64>> Metadata;
	Names.Reserve(NumSchemaNames + Own.Names.Num());
	Specs.Reserve(NumSchemaNames + Own.Names.Num());
	Metadata.Reserve((NumSchemaNames + Own.Names.Num()) * MetadataSize);

	auto AddMetadata = [&Metadata, MetadataSize](const uint8* Src, int32 Idx)
	{
		if (Src)
		{
			Metadata.Append(Src + Idx * MetadataSize, MetadataSize);
		}
		else
		{
			Metadata.AddZeroed(MetadataSize); // no-op when MetadataSize is 0
		}
	};

	FNamedMemberVisitor BindIt(Schema, SchemaNames);
	FDeclarationVisitor DeclIt(SchemaDecl);
	auto AddSchemaMembers = [&](uint16 End)
	{
		while (BindIt.GetNamedIndex() < End)
		{
			const FMemberId Name = BindIt.PeekName();
			const FDeepMemberType Declared = DeclIt.GrabMember();
			Names.Add(Name);
			Specs.Emplace(Declared.Type, Declared.GetInnerRangeTypes(), Declared.InnermostId);
			AddMetadata(SchemaMetadata, BindIt.GetNamedIndex());

			// Custom bindings must list their lowered inner structs, schema bindings hold bind ids instead
			FOptionalBindId InnerBindId;
			switch (BindIt.PeekKind())
			{
				case EMemberKind::Leaf:
					BindIt.SkipMember();
					break;
				case EMemberKind::Range:
				{
					const FRangeMemberBinding Range = BindIt.GrabRange();
					if (Range.InnerTypes[Range.NumRanges - 1].IsStruct())
					{
						InnerBindId = Range.InnermostId.Get().AsStructBindId();
					}
					break;
				}
				case EMemberKind::Struct:
					InnerBindId = BindIt.GrabStruct().Id;
					break;
			}

			if (InnerBindId && ToOptionalStruct(InnerBindId) != ToOptionalStruct(Declared.InnermostId))
			{
				OutLoweredInners.Add({Name, InnerBindId.Get()});
			}
		}
	};

	int32 OwnIdx = 0;
	int32 OwnInnerIdx = 0;
	for (int32 Idx = 0; Idx < Own.Sections.Num(); ++Idx)
	{
		AddSchemaMembers(OutSchemaEnds[Idx]);

		for (int32 SectionEndIdx = OwnIdx + Own.Sections[Idx].NumMembers; OwnIdx < SectionEndIdx; ++OwnIdx)
		{
			const FMemberId Name = Own.Names[OwnIdx];
			Names.Add(Name);
			Specs.Add(Own.Specs[OwnIdx]);
			AddMetadata(OwnMetadata, OwnIdx);
			for (; OwnInnerIdx < Own.LoweredInners.Num() && Own.LoweredInners[OwnInnerIdx].Name == Name; ++OwnInnerIdx)
			{
				OutLoweredInners.Add(Own.LoweredInners[OwnInnerIdx]);
			}
		}
	}
	AddSchemaMembers(NumSchemaNames);
	check(OwnIdx == Own.Names.Num());
	check(OwnInnerIdx == Own.LoweredInners.Num());

	return Declare({SchemaDecl.Id, SchemaDecl.Super, SchemaDecl.Version, EMemberPresence::AllowSparse, Names, Specs, {MakeMemoryView(Metadata), MetadataSize, MetadataAlignment}});
}

////////////////////////////////////////////////////////////////////////////////////////////////

// Mirrors TMemberLoader::LoadMemberLeaf()
static void LoadLeaf(uint8* Member, FLeafView Src, FUnpackedLeafBindType Leaf)
{
	switch (Leaf.Type)
	{
		case ELeafBindType::Bool:
			reinterpret_cast<bool&>(*Member) = Src.AsBool();
			break;
		case ELeafBindType::BitfieldBool:
			*Member = static_cast<uint8>((*Member & ~(1u << Leaf.BitfieldIdx)) | (uint32(Src.AsBool()) << Leaf.BitfieldIdx));
			break;
		default:
			check(Src.Leaf.Type != ELeafType::Bool && Src.Leaf.Width == Leaf.Width);
			FMemory::Memcpy(Member, Src.Value.Ptr, SizeOf(Leaf.Width));
			break;
	}
}

void LoadSchemaMembers(void* Struct, FMemberLoader& Src, FNamedMemberVisitor& It, uint16 End)
{
	uint8* Dst = static_cast<uint8*>(Struct);
	while (It.GetNamedIndex() < End && Src.HasMore())
	{
		if (Src.PeekNameUnchecked() != It.PeekName())
		{
			It.SkipMember();
			continue;
		}

		checkf(Src.PeekKind() == It.PeekKind(), TEXT("Saved member kind differs from bound member kind"));
		switch (It.PeekKind())
		{
			case EMemberKind::Leaf:
			{
				const FLeafMemberBinding Member = It.GrabLeaf();
				LoadLeaf(Dst + Member.Offset, Src.GrabLeaf(), Member.Leaf);
				break;
			}
			case EMemberKind::Range:
			{
				const FRangeMemberBinding Member = It.GrabRange();
				LoadRange(Dst + Member.Offset, Src.GrabRange(), MakeArrayView(Member.RangeBindings, Member.NumRanges), EUniItem::Retain);
				break;
			}
			case EMemberKind::Struct:
			{
				const FStructMemberBinding Member = It.GrabStruct();
				LoadStruct(Dst + Member.Offset, Src.GrabStruct());
				break;
			}
		}
	}
}

////////////////////////////////////////////////////////////////////////////////////////////////

FBuiltStruct* FOutStructItems::SaveItem(const void* Struct) const
{
	check(Declaration);
	FOutMember& Out = Ref;
	if (bFull)
	{
		Ness::SaveStructFull(/* out */ Out.Tmp, Struct, Out.Id, Binding, *Declaration, Out.Ctx);
	}
	else
	{
		SaveStructRangeItem(/* out */ Out.Tmp, Struct, Default, Out.Id, Binding, *Declaration, Out.Ctx);
	}
	return Out.Tmp.BuildAndReset(Out.Ctx.Scratch, *Declaration, Out.Ctx.GetDebug());
}

} // namespace Ness
