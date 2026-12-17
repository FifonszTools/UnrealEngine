// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessSaveOverridableInternal.h"
#include "NessRestoreOverridableInternal.h"
#include "NessInternalPrivateMemberPtr.h"
#include "NessSave.h"
#include "NessSaveMember.h"
#include "NessVisitMember.h"
#include "NessUObjectRuntime.h"
#include "UObject/OverriddenPropertySet.h"

NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_BEGIN(FOverriddenPropertyNodeID_Private)
NESS_DEFINE_PRIVATE_MEMBER_FUNCTION_PTR(FOverriddenPropertyNodeID, GetObject, const UObject*() const);
NESS_DEFINE_PRIVATE_MEMBER_FUNCTION_PTR(FOverriddenPropertyNodeID, GetPropertyName, FName() const);
NESS_DEFINE_PRIVATE_MEMBER_NAMESPACE_END()

namespace Ness::UE
{

// Todo: This should be moved to an appropriate context that we can pass around.
thread_local const FOverriddenPropertySet* TlsSaveOverrides = nullptr;

FName GetOverrideIdPropertyName(const FOverriddenPropertyNodeID& Id)
{
	return (Id.*FOverriddenPropertyNodeID_Private::_GetPropertyName)();
}

const UObject* GetOverrideIdObject(const FOverriddenPropertyNodeID& Id)
{
	return (Id.*FOverriddenPropertyNodeID_Private::_GetObject)();
}

inline const FOverriddenPropertyNode* FindSubOverride(const FOverriddenPropertyNode& Override, FName MemberName)
{
	for (const FOverriddenPropertyNode& SubNode : Override.GetSubPropertyNodes())
	{
		FName IdName = GetOverrideIdPropertyName(SubNode.GetNodeID());
		if (IdName == MemberName)
		{
			return &SubNode;
		}
	}
	return nullptr;
}

inline const uint8* At(const void* Ptr, SSIZE_T Offset)
{
	return static_cast<const uint8*>(Ptr) + Offset;
}

inline bool IsOverridden(const FOverriddenPropertyNode& Override)
{
	EOverriddenPropertyOperation Op = Override.GetOperation();
	return (Op != EOverriddenPropertyOperation::None) && (Op != EOverriddenPropertyOperation::SubObjectsShadowing);
}

inline void SaveNamedMembers(FMemberBuilder& Out, const void* Struct, FMemberVisitor It, TConstArrayView<FMemberId> Names, const FSaveContext& Ctx)
{
	for (FMemberId Name : Names)
	{
		switch (It.PeekKind())
		{
		case EMemberKind::Leaf:		SaveMember(Out, Struct, Name, Ctx, It.GrabLeaf());		break;
		case EMemberKind::Range:	SaveMember(Out, Struct, Name, Ctx, It.GrabRange());		break;
		case EMemberKind::Struct:	SaveMember(Out, Struct, Name, Ctx, It.GrabStruct());	break;
		}
	}
	checkSlow(!It.HasMore());
}

static const FOverriddenPropertyNode& GetReplaceOverride()
{
	static FOverriddenPropertyNode ReplaceOverride = []() 
	{ 
		FOverriddenPropertyNode Node; 
		ResetOverriddenPropertyNode(Node, EOverriddenPropertyOperation::Replace, {});
		return Node;
	}();
	return ReplaceOverride;
}

static const FStructDeclaration& SaveStructOverrides(FMemberBuilder& Out, const void* Struct, const FOverriddenPropertyNode& Override, FBaseline Base, FBindId Id, const FSaveContext& Ctx, bool bIsRoot);

static const FStructDeclaration* FindDeclaration(FBindId Id, const FSaveContext& Ctx)
{
	const FStructDeclaration* Out = nullptr;
	Ctx.FindStruct(Id, /* out */ Out);
	return Out;
}

// Whether the innermost struct of a range, or one of its super structs, declares a member with this name
static bool DeclaresInnermostMember(FRangeMemberBinding Member, FName Name, const FSaveContext& Ctx)
{
	if (Member.InnerTypes[Member.NumRanges - 1].GetKind() != EMemberKind::Struct)
	{
		return false;
	}

	const FStructDeclaration* Declaration = FindDeclaration(Member.InnermostId.Get().AsStructBindId(), Ctx);
	while (Declaration)
	{
		for (FMemberId MemberId : Declaration->GetMemberOrder())
		{
			if (GIds.Indexer.ResolveName(MemberId.Id).ToName() == Name)
			{
				return true;
			}
		}
		Declaration = Declaration->Super ? FindDeclaration(UpCast(Declaration->Super.Get()), Ctx) : nullptr;
	}
	return false;
}

// The override node of an optional's value is the only sub-node of the optional's node
static const FOverriddenPropertyNode& FindValueOverride(const FOverriddenPropertyNode& Override, FRangeMemberBinding Member, 
														 FName OptionalName, const FSaveContext& Ctx)
{
	// UHT names the value property after the optional, other value properties can have any name
	TConstArrayView<FOverriddenPropertyNode> SubNodes = Override.GetSubPropertyNodes();
	if (SubNodes.Num() == 1)
	{
		const FName Name = GetOverrideIdPropertyName(SubNodes[0].GetNodeID());
		if (Name == OptionalName || !DeclaresInnermostMember(Member, Name, Ctx))
		{
			return SubNodes[0];
		}
	}

	// The override path skipped the value property, so the sub-nodes are members of the struct value
	return Override;
}

static bool SaveUniStructRangeOverrides(FBuiltRange*& Out, const void* Range, const void* BaseRange, const FOverriddenPropertyNode& Override, 
								  FRangeMemberBinding Member, FName Name, const FSaveContext& Ctx);

// @param BaseItem value of the baseline optional or null to save the value in full
static bool SaveUniItemOverrides(FBuiltRange*& Out, const void* Item, const void* BaseItem, const FOverriddenPropertyNode& ItemOverride, 
								 FRangeMemberBinding Member, FName Name, const FSaveContext& Ctx)
{
	if (Member.InnerTypes[0].GetKind() == EMemberKind::Struct)
	{
		FMemberBuilder Builder;
		FBindId Id = Member.InnermostId.Get().AsStructBindId();
		const FStructDeclaration& Declaration = SaveStructOverrides(Builder, Item, ItemOverride, FBaseline(BaseItem), Id, Ctx, false);
		if (BaseItem && Builder.IsEmpty())
		{
			return false;
		}

		// A retained item that was saved without members is left as it is, so a null value must be saved explicitly
		checkf(!Builder.IsEmpty() || Declaration.NumMembers == 0 || !Ctx.GetStruct(Id).IsCustom(),
			TEXT("The custom binding of '%s' saved no members of an optional value that is saved in full"), *Ctx.GetDebug().Print(Id));
		Out = BuildUniRange(Ctx.Scratch, Builder.BuildAndReset(Ctx.Scratch, Declaration, Ctx.GetDebug()));
		return true;
	}

	FBuiltRange* BuiltItem = nullptr;
	if (!SaveUniStructRangeOverrides(/* out */ BuiltItem, Item, BaseItem, ItemOverride, GetInnerRange(Member), Name, Ctx))
	{
		return false;
	}
	Out = BuildUniRange(Ctx.Scratch, BuiltItem);
	return true;
}

// Saves the overridden members of an optional's struct value, or the whole value if the optional is replaced or the baseline's is unset
// @return false if no member of the value is overridden
static bool SaveUniStructRangeOverrides(FBuiltRange*& Out, const void* Range, const void* BaseRange, const FOverriddenPropertyNode& Override, 
								  FRangeMemberBinding Member, FName Name, const FSaveContext& Ctx)
{
	FRangeBinding Binding = Member.RangeBindings[0];
	const void* Item = ReadUniItem(Range, Binding);
	if (!Item)
	{
		Out = nullptr;
		return true;
	}

	// Like other ranges, the whole optional is saved unless its node holds overrides of the value
	const void* BaseItem = BaseRange ? ReadUniItem(BaseRange, Binding) : nullptr;
	const bool bReplace = !BaseItem || Override.GetOperation() != EOverriddenPropertyOperation::Modified;
	const FOverriddenPropertyNode& ItemOverride = bReplace ? GetReplaceOverride() : FindValueOverride(Override, Member, Name, Ctx);
	if (ItemOverride.GetOperation() != EOverriddenPropertyOperation::Replace)
	{
		return SaveUniItemOverrides(Out, Item, BaseItem, ItemOverride, Member, Name, Ctx);
	}

	// Custom bindings and nested structs must not omit what equals a default instance either
	return SaveUniItemOverrides(Out, Item, nullptr, ItemOverride, Member, Name, Ctx.WithoutDefaults());
}

// @param Default baseline struct or null if the member is replaced or there's no baseline
static void SaveRangeMember(FMemberBuilder& Out, const void* Struct, const FOverriddenPropertyNode& Override, 
							const void* Default, FMemberId Name, const FSaveContext& Ctx, FRangeMemberBinding Member)
{
	const void* Range = At(Struct, Member.Offset);
	FBuiltRange* Values = nullptr;
	if (IsUniStructRange(Member))
	{
		const void* BaseRange = Default ? At(Default, Member.Offset) : nullptr;
		FName MemberFName = GIds.Indexer.ResolveName(Name.Id).ToName();
		if (!SaveUniStructRangeOverrides(/* out */ Values, Range, BaseRange, Override, Member, MemberFName, Ctx))
		{
			return;
		}
	}
	else
	{
		Values = SaveRange(Range, Member, Ctx);
	}
	Out.AddRange(Name, { ToDeepType(Ctx.Scratch, Member), Values });
}

static void SaveStructMember(FMemberBuilder& Out, const void* Struct, const FOverriddenPropertyNode& Override, 
							 const void* Default, FMemberId Name, const FSaveContext& Ctx, FStructMemberBinding Member)
{
	FMemberBuilder TempBuilder;
	const void* MemberDefault = Default ? At(Default, Member.Offset) : nullptr;
	const FStructDeclaration& Declaration = SaveStructOverrides(TempBuilder, At(Struct, Member.Offset), Override, FBaseline(MemberDefault), Member.Id, Ctx, false);

	FBuiltStruct* Result = TempBuilder.IsEmpty() ? nullptr : TempBuilder.BuildAndReset(Ctx.Scratch, Declaration, Ctx.GetDebug());

	if (Result)
	{
		Out.AddStruct(Name, Member.Id, Result);
	}
}

static EMemberFlags GetMemberFlags(const FStructDeclaration& Declaration, int32 MemberIdx)
{
	check(MemberIdx >= 0 && MemberIdx < Declaration.NumMembers);
	TConstArrayView<EMemberFlags> Flags = Declaration.GetMetadata<EMemberFlags>();
	return Flags.IsEmpty() ? EMemberFlags::None : Flags[MemberIdx];
}

static void SaveSchemaBoundStructOverrides(FMemberBuilder& Out, const void* Struct, const FOverriddenPropertyNode& Override,
											FBaseline Base, const FSchemaBinding& Schema, FBindId StructId, const FStructDeclaration& Declaration, 
											const FSaveContext& Ctx, bool bIsRoot)
{
	FMemberVisitor It(Schema);
	if (Declaration.Super)
	{
		FBindId SuperId = It.GrabSuper();
		checkSlow(SuperId == ToOptionalStruct(Declaration.Super));
		const FStructDeclaration& SuperDecl = SaveStructOverrides(Out, Struct, Override, Base.Super(), SuperId, Ctx, bIsRoot);
		Out.BuildSuperStruct(Ctx.Scratch, SuperDecl, Ctx.GetDebug());
	}

	// The override operation for root object doesn't cover always overridden properties, hence the bIsRoot check
	if (IsOverridden(Override) || bIsRoot)
	{
		if (Declaration.Occupancy == EMemberPresence::AllowSparse)
		{
			TConstArrayView<FMemberId> MemberNames = Declaration.GetMemberOrder();
			for (int32 Index = 0; Index < MemberNames.Num(); ++Index)
			{
				EMemberFlags Flags = GetMemberFlags(Declaration, Index);
				
				if (EnumHasAnyFlags(Flags, EMemberFlags::NeverOverriden))
				{
					It.SkipMember();
					continue;
				}

				FMemberId Name = MemberNames[Index];
				const FOverriddenPropertyNode* SubOverride = nullptr;
				if (EnumHasAnyFlags(Flags, EMemberFlags::AlwaysOverriden))
				{
					SubOverride = &GetReplaceOverride();
				}
				else if (Override.GetOperation() == EOverriddenPropertyOperation::Replace)
				{
					// Keep using the same override since a replace operation implies no sub-nodes.
					SubOverride = &Override;
				}
				else
				{
					FName MemberFName = GIds.Indexer.ResolveName(Name.Id).ToName();
					SubOverride = FindSubOverride(Override, MemberFName);
				}

				if (SubOverride)
				{
					// The default is only used for optionals and for custom bindings, specifically overridable container bindings.
					// When the property operation is 'Replace' we pass no default so that the bindings for overridable
					// containers do not consider individual items but instead a single 'Assign' operation.
					const void* Default = (SubOverride->GetOperation() == EOverriddenPropertyOperation::Replace)
											? nullptr : Base.Get();

					switch (It.PeekKind())
					{
					case EMemberKind::Leaf:		SaveMember(Out, Struct, Name, Ctx, It.GrabLeaf());	break;
					case EMemberKind::Range:	SaveRangeMember(Out, Struct, *SubOverride, Default, Name, Ctx, It.GrabRange());	break;
					case EMemberKind::Struct:	SaveStructMember(Out, Struct, *SubOverride, Default, Name, Ctx, It.GrabStruct()); break;
					}
				}
				else
				{
					It.SkipMember();
				}
			}
			checkSlow(!It.HasMore());
		}
		else
		{
			// Loaded on top of archetype values, not default instances
			SaveNamedMembers(Out, Struct, It, Declaration.GetMemberOrder(), Ctx.WithoutDefaults());
		}
	}
}

static const FStructDeclaration& SaveStructOverrides(FMemberBuilder& Out, const void* Struct, const FOverriddenPropertyNode& Override,
													 FBaseline Base, FBindId Id, const FSaveContext& Ctx, bool bIsRoot)
{
	const FStructDeclaration* Declaration = nullptr;
	FStructBinding Binding = Ctx.GetStruct(Id, /* out */ Declaration);
	if (Binding.IsCustom())
	{
		if (IsOverridden(Override))
		{
			// Without baseline it's loaded on top of archetype values, not default instances
			const FSaveContext NoDefaults = Ctx.WithoutDefaults();
			Binding.AsCustom().SaveCustom(Out, Struct, Base, Base.Get() ? Ctx : NoDefaults);
		}
	}
	else
	{
		SaveSchemaBoundStructOverrides(Out, Struct, Override, Base, Binding.AsSchema(), Id, *Declaration, Ctx, bIsRoot);
	}

	return *Declaration;
}

static FBuiltStruct* SaveStructOverrides(const void* Struct, const FOverriddenPropertyNode& Override, FBaseline Base, FBindId Id, const FSaveContext& Ctx, bool bIsRoot)
{
	FMemberBuilder Out;
	const FStructDeclaration& Declaration = SaveStructOverrides(Out, Struct, Override, Base, Id, Ctx, bIsRoot);
	return Out.BuildAndReset(Ctx.Scratch, Declaration, Ctx.GetDebug());
}

FBuiltStruct* SaveStructOverrides(const FOverriddenPropertySet& Overrides, 
								  FBaseline Base, FBindId BindId, const FSaveContext& Ctx)
{
	const FOverriddenPropertySet* PrevOverrides = TlsSaveOverrides;
	TlsSaveOverrides = &Overrides;
	
	const FOverriddenPropertyNode& RootOverride = Overrides.GetRootOverriddenPropertyNode();

	FBuiltStruct* Result = SaveStructOverrides(Overrides.GetOwner(), RootOverride, Base, BindId, Ctx, true);

	TlsSaveOverrides = PrevOverrides;

	return Result;
}

const FOverriddenPropertySet* GetSaveOverrides()
{
	return TlsSaveOverrides;
}

bool IsExternalizedArray(const FOverriddenPropertyNode* ArrayNode)
{
	if (ArrayNode)
	{
		for (const FOverriddenPropertyNode& SubNode : ArrayNode->GetSubPropertyNodes())
		{
			if (SubNode.GetOperation() == EOverriddenPropertyOperation::Externalized)
			{
				return true;
			}
		}
	}
	return false;
}

} // namespace Ness::UE
