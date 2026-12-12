// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialExpressionRerouteBase.h"

#include "MaterialShared.h"
#include "Materials/MaterialExpressionInputLoop.h"
#include "Materials/MaterialExpressionKey.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialExpressionRerouteBase)

#if WITH_EDITOR
UMaterialExpression* UMaterialExpressionRerouteBase::TraceInputsToRealExpression(int32& OutputIndex) const
{
	TSet<FMaterialExpressionKey> VisitedExpressions;
	FExpressionInput RealInput = TraceInputsToRealExpressionInternal(VisitedExpressions);
	OutputIndex = RealInput.OutputIndex;
	return RealInput.Expression;
}

FExpressionInput UMaterialExpressionRerouteBase::TraceInputsToRealInput() const
{
	TSet<FMaterialExpressionKey> VisitedExpressions;
	FExpressionInput RealInput = TraceInputsToRealExpressionInternal(VisitedExpressions);
	return RealInput;
}

FExpressionInput UMaterialExpressionRerouteBase::TraceInputsToRealExpressionInternal(TSet<FMaterialExpressionKey>& VisitedExpressions) const
{
	FExpressionInput Input;
	if (GetRerouteInput(Input))
	{
		// First check to see if this is a terminal node, if it is then we have a reroute to nowhere.
		if (Input.Expression != nullptr)
		{
			// Now check to see if we're also connected to another reroute. If we are, then keep going unless we hit a loop condition.
			UMaterialExpressionRerouteBase* RerouteInput = Cast<UMaterialExpressionRerouteBase>(Input.Expression);
			if (RerouteInput != nullptr)
			{
				FMaterialExpressionKey InputExpressionKey(Input.Expression, Input.OutputIndex);
				// prevent recurring visits to expressions we've already checked
				if (VisitedExpressions.Contains(InputExpressionKey))
				{
					// We have a loop! This should result in not finding the value!
					return FExpressionInput();
				}
				else
				{
					VisitedExpressions.Add(InputExpressionKey);
					FExpressionInput OutputExpressionInput = RerouteInput->TraceInputsToRealExpressionInternal(VisitedExpressions);
					return OutputExpressionInput;
				}
			}
			else
			{
				// We aren't connected to another Reroute, so we are good.
				return Input;
			}
		}
	}
	// We went to nowhere, so bail out.
	return FExpressionInput();
}

EMaterialValueType UMaterialExpressionRerouteBase::GetInputValueType(int32 InputIndex)
{
	FExpressionInput Input;
	if (GetRerouteInput(Input))
	{
		// Our input type should match the node that we are ultimately connected to, no matter how many reroute nodes lie between us.
		if (InputIndex == 0 && Input.IsConnected() && Input.Expression != nullptr)
		{
			int32 RealExpressionOutputIndex = -1;
			UMaterialExpression* RealExpression = TraceInputsToRealExpression(RealExpressionOutputIndex);

			// If we found a valid connection to a real output, then our type becomes that type.
			if (RealExpression != nullptr && RealExpressionOutputIndex != -1 && RealExpression->Outputs.Num() > RealExpressionOutputIndex && RealExpressionOutputIndex >= 0)
			{
				return RealExpression->GetOutputValueType(RealExpressionOutputIndex);
			}
		}
	}
	return MCT_Unknown;
}

EMaterialValueType UMaterialExpressionRerouteBase::GetOutputValueType(int32 OutputIndex)
{
	// Our node is a passthrough so input and output types must match.
	return GetInputValueType(0);
}

UMaterialExpression* UMaterialExpressionRerouteBase::ResolveRerouteTarget(int32 OutputIndex, int32& OutRealOutputIndex)
{
	FExpressionInput Input;
	if (GetRerouteInput(Input))
	{
		if (Input.IsConnected() && Input.Expression != nullptr && OutputIndex == 0)
		{
			// Guard against cycles that pass through non-reroute expressions (e.g. Reroute -> StaticSwitch -> Reroute).
			if (UE::Materials::ContainsInputLoop(*this))
			{
				return nullptr;
			}

			OutRealOutputIndex = -1;
			return TraceInputsToRealExpression(OutRealOutputIndex);
		}
	}
	return nullptr;
}

bool UMaterialExpressionRerouteBase::IsResultMaterialAttributes(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard)
{
	if (RecursionGuard.Contains(this))
	{
		return false;
	}
	RecursionGuard.Set(this);

	int32 RealOutputIndex = -1;
	if (UMaterialExpression* RealExpression = ResolveRerouteTarget(OutputIndex, RealOutputIndex))
	{
		return RealExpression->IsResultMaterialAttributes(RealOutputIndex, RecursionGuard);
	}
	return false;
}

bool UMaterialExpressionRerouteBase::IsResultSubstrateMaterial(int32 OutputIndex, TMaterialRecursionGuard<UMaterialExpression> RecursionGuard)
{
	if (RecursionGuard.Contains(this))
	{
		return false;
	}
	RecursionGuard.Set(this);

	int32 RealOutputIndex = -1;
	if (UMaterialExpression* RealExpression = ResolveRerouteTarget(OutputIndex, RealOutputIndex))
	{
		return RealExpression->IsResultSubstrateMaterial(RealOutputIndex, RecursionGuard);
	}
	return false;
}

void UMaterialExpressionRerouteBase::GatherSubstrateMaterialInfo(FSubstrateMaterialInfo& SubstrateMaterialInfo, int32 OutputIndex)
{
	int32 RealOutputIndex = -1;
	if (UMaterialExpression* RealExpression = ResolveRerouteTarget(OutputIndex, RealOutputIndex))
	{
		RealExpression->GatherSubstrateMaterialInfo(SubstrateMaterialInfo, RealOutputIndex);
	}
}

FSubstrateOperator* UMaterialExpressionRerouteBase::SubstrateGenerateMaterialTopologyTree(struct FSubstrateTranslatorDataInterface& SubstrateTranslatorData, class UMaterialExpression* Parent, int32 OutputIndex)
{
	int32 RealOutputIndex = -1;
	if (UMaterialExpression* RealExpression = ResolveRerouteTarget(OutputIndex, RealOutputIndex))
	{
		return RealExpression->SubstrateGenerateMaterialTopologyTree(SubstrateTranslatorData, Parent, RealOutputIndex);
	}
	return nullptr;
}

#endif // WITH_EDITOR
