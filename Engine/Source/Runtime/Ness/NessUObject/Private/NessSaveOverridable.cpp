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

static void SaveRangeMember(FMemberBuilder& Out, const void* Struct, FMemberId Name, const FSaveContext& Ctx, FRangeMemberBinding Member)
{
	Out.AddRange(Name, { ToDeepType(Ctx.Scratch, Member), SaveRange(At(Struct, Member.Offset), Member, Ctx) });
}

static const FStructDeclaration& SaveStructOverrides(FMemberBuilder& Out, const void* Struct, const FOverriddenPropertyNode& Override, FBaseline Base, FBindId Id, const FSaveContext& Ctx, bool bIsRoot);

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
	static FOverriddenPropertyNode DummyReplaceOverride = []() 
	{ 
		FOverriddenPropertyNode Node; 
		ResetOverriddenPropertyNode(Node, EOverriddenPropertyOperation::Replace, {});
		return Node;
	}();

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
					SubOverride = &DummyReplaceOverride;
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
					// The default is only used for custom bindings and specifically overridable container bindings.
					// When the property operation is 'Replace' we pass no default so that the bindings for overridable
					// containers do not consider individual items but instead a single 'Assign' operation.
					const void* Default = (SubOverride->GetOperation() == EOverriddenPropertyOperation::Replace)
											? nullptr : Base.Get();

					switch (It.PeekKind())
					{
					case EMemberKind::Leaf:		SaveMember(Out, Struct, Name, Ctx, It.GrabLeaf());	break;
					case EMemberKind::Range:	SaveRangeMember(Out, Struct, Name, Ctx, It.GrabRange());	break;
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
			FSaveContext NoDefaults(Ctx);
			NoDefaults.Defaults = nullptr;
			SaveNamedMembers(Out, Struct, It, Declaration.GetMemberOrder(), NoDefaults);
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
			FSaveContext NoDefaults(Ctx);
			NoDefaults.Defaults = nullptr;
			Binding.AsMutableCustomForSave().SaveCustom(Out, Struct, Base, Base.Get() ? Ctx : NoDefaults);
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
