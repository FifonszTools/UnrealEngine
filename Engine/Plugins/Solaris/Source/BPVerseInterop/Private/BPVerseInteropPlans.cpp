// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BPVerseInteropPlans.h"

#include "BPVerseInteropConversions.h"
#include "UObject/Class.h"
#include "UObject/UnrealType.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseStruct.h"

#include "SolarisCoreDelegates.h"

namespace Verse::BPVerseInterop
{

bool FReflectedParameter::IsByReference() const
{
	return Property->HasAnyPropertyFlags(CPF_OutParm);
}

bool FReflectedParameter::IsDelegate() const
{
	return Property->IsA<FDelegateProperty>();
}

TArray<FProperty*, TInlineAllocator<4>> FReflectedCallPlan::GetResults() const
{
	TArray<FProperty*, TInlineAllocator<4>> Results;
	if (FProperty* ReturnResult = GetReturnResult())
	{
		Results.Add(ReturnResult);
	}

	for (const FReflectedParameter& Parameter : Parameters)
	{
		if (Parameter.bIsOutput)
		{
			Results.Add(Parameter.Property);
		}
	}

	return Results;
}

const FReflectedParameter* FReflectedCallPlan::FindWorldContextParameter() const
{
	return Parameters.FindByPredicate([](const FReflectedParameter& Parameter) { return Parameter.Hidden == EHiddenParameter::WorldContext; });
}

FReflectedCallPlan FReflectedCallPlan::Make(UFunction& Function)
{
	FReflectedCallPlan Plan;
	Plan.Function = &Function;
	
	for (TFieldIterator<FProperty> ParamIt(&Function, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
	{
		if (ParamIt->HasAnyPropertyFlags(CPF_ReturnParm))
		{
			continue;
		}

		FReflectedParameter& Parameter = Plan.Parameters.Emplace_GetRef();
		Parameter.Property = *ParamIt;
		Parameter.bIsInput = IsInputParameter(*ParamIt);
		Parameter.bIsOutput = IsOutputParameter(*ParamIt);
		Parameter.Hidden = Parameter.bIsInput ? GetHiddenParameter(Function, **ParamIt) : EHiddenParameter::None;
		Parameter.Conversion = FindTypeConversion(*ParamIt);
		Plan.NumArguments += Parameter.IsArgument() ? 1 : 0;
		Plan.NumOutputs += Parameter.bIsOutput ? 1 : 0;
	}

	Plan.ReturnProperty = Function.GetReturnProperty();
	Plan.ReturnConversion = Plan.ReturnProperty ? FindTypeConversion(Plan.ReturnProperty) : nullptr;
	Plan.bDecides = IsDecidesFunction(Function);
	Plan.bStripped = IsDevelopmentOnlyStripped(Function);
	Plan.bStatic = Function.HasAnyFunctionFlags(FUNC_Static);
	Plan.bLatent = IsLatentFunction(Function);

	return Plan;
}

TArray<const FReflectedParameter*, TInlineAllocator<8>> FReflectedOverridePlan::GetArguments() const
{
	TArray<const FReflectedParameter*, TInlineAllocator<8>> Arguments;
	for (const FReflectedParameter& Parameter : Parameters)
	{
		if (Parameter.IsArgument())
		{
			Arguments.Add(&Parameter);
		}
	}

	return Arguments;
}

TArray<const FReflectedParameter*, TInlineAllocator<4>> FReflectedOverridePlan::GetResults() const
{
	TArray<const FReflectedParameter*, TInlineAllocator<4>> Results;
	if (ReturnValue.Property)
	{
		Results.Add(&ReturnValue);
	}

	for (const FReflectedParameter& Parameter : Parameters)
	{
		if (Parameter.bIsOutput)
		{
			Results.Add(&Parameter);
		}
	}

	return Results;
}

FReflectedOverridePlan FReflectedOverridePlan::Make(UFunction& Parent, UFunction* Override)
{
	FReflectedOverridePlan Plan;
	Plan.Parent = &Parent;
	Plan.Name = Parent.GetFName();
	Plan.FunctionFlags = FUNC_Public | (Parent.FunctionFlags & InheritedFunctionFlags);
	UFunction& Shape = Override ? *Override : Parent;

	for (TFieldIterator<FProperty> ParamIt(&Shape, EFieldIterationFlags::None); ParamIt && ParamIt->HasAnyPropertyFlags(CPF_Parm); ++ParamIt)
	{
		if (ParamIt->HasAnyPropertyFlags(CPF_OutParm))
		{
			Plan.FunctionFlags |= FUNC_HasOutParms;
		}

		const bool bReturn = ParamIt->HasAnyPropertyFlags(CPF_ReturnParm);
		FReflectedParameter& Parameter = bReturn ? Plan.ReturnValue : Plan.Parameters.Emplace_GetRef();
		Parameter.Property = *ParamIt;
		Parameter.bIsInput = IsInputParameter(*ParamIt);
		Parameter.bIsOutput = bReturn || IsOutputParameter(*ParamIt);
		Parameter.Hidden = Parameter.bIsInput ? GetHiddenParameter(Parent, **ParamIt) : EHiddenParameter::None;
		Parameter.Conversion = FindTypeConversion(*ParamIt);

		Plan.NumArguments += Parameter.IsArgument() ? 1 : 0;
		Plan.NumOutputs += !bReturn && Parameter.bIsOutput ? 1 : 0;
	}

	return Plan;
}

bool FReflectedPropertyPlan::IsGetterUsable() const
{
	const FProperty* ReturnProperty = Getter ? Getter->GetReturnProperty() : nullptr;
	return ReturnProperty != nullptr && Getter->NumParms == 1 && ReturnProperty->SameType(Property);
}

bool FReflectedPropertyPlan::IsSetterUsable() const
{
	if (Setter == nullptr)
	{
		return false;
	}
	const FProperty* Parameter = nullptr;
	
	for (TFieldIterator<FProperty> It(Setter, EFieldIterationFlags::None); It && It->HasAnyPropertyFlags(CPF_Parm); ++It)
	{
		if (!It->HasAnyPropertyFlags(CPF_ReturnParm))
		{
			Parameter = Parameter ? nullptr : *It;
			if (!Parameter)
			{
				break;
			}
		}
	}
	
	return Parameter != nullptr && !Setter->GetReturnProperty() && Parameter->SameType(Property) && !IsOutputParameter(Parameter);
}

FReflectedPropertyPlan FReflectedPropertyPlan::Make(FProperty& Property)
{
	FReflectedPropertyPlan Plan;
	Plan.Property = &Property;
	Plan.Conversion = FindPropertyConversion(Property);
	Plan.Getter = FindBlueprintAccessor(Property, /*bSetter*/ false);
	Plan.Setter = FindBlueprintAccessor(Property, /*bSetter*/ true);

	if (!Verse::FBPVerseRuntimeDelegates::PopulateReplicatedPropertyPlan.ExecuteIfBound(Property, Plan.FlushNetDormancy, Plan.MarkPropertyDirty, Plan.RepNotify))
	{
#if WITH_ENGINE
		ensureMsgf(false, TEXT("FBPVerseRuntimeDelegates::PopulateReplicatedPropertyPlan is not bound, so writes to `%s` skip replication."), *Property.GetPathName());
#endif
	}

	return Plan;
}

const FTypeConversion* FindPropertyConversion(const FProperty& Property)
{
	const UStruct* Owner = Property.GetOwnerStruct();
	if (Owner == nullptr || Owner->IsA<UVerseClass>() || Owner->IsA<UVerseStruct>())
	{
		return nullptr;
	}

	return FindTypeConversion(&Property);
}

} // namespace Verse::BPVerseInterop
