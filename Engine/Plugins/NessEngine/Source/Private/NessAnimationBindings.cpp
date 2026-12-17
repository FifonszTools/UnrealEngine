// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NessBindUE.h"
#include "NessThreadCheck.h"
#include "Animation/AnimData/AttributeIdentifier.h"
#include "Animation/AttributeCurve.h"
#include "Animation/AttributeTypes.h"

struct FAnimationAttributeIdentifier::FSerializer
{
UE_NESS_BEGIN_MEMBERS(FAnimationAttributeIdentifier)
	UE_NESS_MEMBER(Name)
	UE_NESS_MEMBER(BoneName)
	UE_NESS_MEMBER(BoneIndex)
	UE_NESS_MEMBER(ScriptStructPath)
UE_NESS_END_MEMBERS()

	UE_NESS_FINISH_LOAD(FLoadScope& Op)
	{
		Op.Dst.ScriptStruct = Cast<UScriptStruct>(Op.Dst.ScriptStructPath.ResolveObject());
	}
};
UE_NESS_REBIND_DENSE_STRUCT(FAnimationAttributeIdentifier::FSerializer); // Rebind to omit ScriptStruct

////////////////////////////////////////////////////////////////////////////////////////////////

struct FAttributeCurve::FSerializer
{
UE_NESS_BEGIN_MEMBERS(FAttributeCurve)
	UE_NESS_MEMBER(Keys)
	UE_NESS_MEMBER(ScriptStructPath)
	UE_NESS_SYNTHETIC_MEMBER(Values, TDefaultRange<FDynamicStruct>)
UE_NESS_END_MEMBERS()

	static bool DiffValues(const TArray<FAttributeKey>& A, const TArray<FAttributeKey>& B, const UScriptStruct* ScriptStruct, const Ness::FBindContext& Ctx)
	{
		if (A.Num() != B.Num())
		{
			return true;
		}
		else if (const int32 Num = A.Num())
		{
			const Ness::FBindId Id = Ctx.DynamicIds.GetStruct(ScriptStruct);
			for (int32 Idx = 0; Idx < Num; ++Idx)
			{
				if (DiffStructs(A[Idx].Value.GetMemory(), B[Idx].Value.GetMemory(), Id, Ctx))
				{
					return true;
				}
			}
		}
		return false;
	}

	static bool Diff(Values, FDiffScope& Op)
	{
		return Op.A.ScriptStruct != Op.B.ScriptStruct || DiffValues(Op.A.Keys, Op.B.Keys, Op.A.ScriptStruct, Op.Ctx);
	}
	static void Save(Values, TOutRange<FDynamicStruct> Out, FSaveScope& Op)
	{
		const Ness::FBindId Id = Op.Ctx.DynamicIds.GetStruct(Op.Src.ScriptStruct);
		Out.SaveAllFull(Op.Src.Keys, Id, [](const FAttributeKey& Key) -> const void* { return Key.Value.GetMemory(); });
	}
	static void Load(Values, TInRange<FDynamicStruct> In, FLoadScope& Op)
	{
		// The preceding Keys member created the keys, create their values like FAttributeCurve::Serialize() does
		const UScriptStruct* ValueStruct = Cast<UScriptStruct>(Op.Dst.ScriptStructPath.ResolveObject());
		In.LoadInto(Op.Dst.Keys, [ValueStruct](FAttributeKey& Key) -> void*
		{
			NESS_ASSERT_UNLOCKED();
			Key.Value.InitializeAs(ValueStruct);
			return Key.Value.GetMutableMemory();
		});
	}

	UE_NESS_FINISH_LOAD(FLoadScope& Op)
	{
		FAttributeCurve& Dst = Op.Dst;
		Dst.ScriptStruct = Cast<UScriptStruct>(Dst.ScriptStructPath.ResolveObject());
		Dst.Operator = ::UE::Anim::AttributeTypes::GetTypeOperator(Dst.ScriptStruct);
		Dst.bShouldInterpolate = ::UE::Anim::AttributeTypes::CanInterpolateType(Dst.ScriptStruct);
	}
};
UE_NESS_REBIND_DENSE_STRUCT(FAttributeCurve::FSerializer); // Rebind to omit ScriptStruct
