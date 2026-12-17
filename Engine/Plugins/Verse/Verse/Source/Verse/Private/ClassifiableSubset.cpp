// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ClassifiableSubset.h"
#include "VerseDiagnostic.h"
#include "VerseType.h"
#include "VerseValue.h"

namespace verse
{

TNonNullPtr<diagnostic> classifiable_subset::GetDiagnostic()
{
	// TODO: Is the output from FVerseValue::GetDiagnosticString really so nice? It is arguably too verbose for most cases. 

	TStringBuilder<512> DiagnosticStringBuilder;

	DiagnosticStringBuilder.Append(FStringToVerseString(GetFullNameSafe(this)));
	DiagnosticStringBuilder.Append("{");
	for (const auto& ElementPair : Elements.Get())
	{
		DiagnosticStringBuilder.Append("{");
		DiagnosticStringBuilder.Append(ElementPair.Value.GetDiagnosticString());
		DiagnosticStringBuilder.Append("}");
	}
	DiagnosticStringBuilder.Append("}");

	return diagnostic::New(FStringToVerseString(*DiagnosticStringBuilder));
}

TNonNullPtr<diagnostic> classifiable_subset_key::GetDiagnostic()
{
	return diagnostic::New(FStringToVerseString(GetFullNameSafe(this)));
}

void classifiable_subset_var::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);

	classifiable_subset_var* ClassifiableSubsetVar = (classifiable_subset_var*)InThis;

	if (ClassifiableSubsetVar->TheActualSubset.Get().IsInitialized())
	{
		TObjectPtr<classifiable_subset> C = ClassifiableSubsetVar->TheActualSubset.Get();
		Collector.AddReferencedObject(C, ClassifiableSubsetVar);
	}
}

TNonNullPtr<classifiable_subset> classifiable_subset_var::Read()
{
	return TheActualSubset.Get();
}

void classifiable_subset_var::Write(TNonNullPtr<classifiable_subset> InSet)
{
	TheActualSubset.Set(InSet, this);
}

namespace Verse
{

static bool IsOfTypeInternal(FVerseValue const& InInstance, castable_type query_type)
{
	if (!InInstance)
	{
		return false;
	}

#if WITH_VERSE_VM
	verse::FExecutionContext ExecutionContext = verse::FExecutionContext::GetActiveContext();
	return InInstance.IsTypeOf(ExecutionContext, query_type);
#else
	if (ensureAlways(InInstance.IsUObject()) == false)
	{
		return false;
	}

	return query_type.IsTypeOf(InInstance.AsUObjectChecked());
#endif
}

TOptional<EVerseTrue> operator_U_2eIsOfType_U(FVerseValue const& InInstance, castable_type query_type)
{
	if (IsOfTypeInternal(InInstance, query_type))
	{
		return { EVerseTrue::Value };
	}

	return {};
}

TNonNullPtr<classifiable_subset> MakeClassifiableSubset(TArray<FVerseValue> const& InElements)
{
	TNonNullPtr<classifiable_subset> SubsetOut = NewObject<classifiable_subset>(GetInstantiationOuter(), NAME_None, GetInstantiationFlags());

	classifiable_subset::ElementKeyMap TempElements;

	TempElements.Reserve(InElements.Num());
	for (const FVerseValue& Element : InElements)
	{
		TNonNullPtr<classifiable_subset_key> NewKey = NewObject<classifiable_subset_key>(SubsetOut, NAME_None, RF_Public);
		TempElements.Add(NewKey, Element);
	}

	SubsetOut->Elements.Init(MoveTemp(TempElements), SubsetOut);
	return SubsetOut;
}

// TODO: remove once `ref` keyword exists, https://jira.it.epicgames.com/browse/SOL-7982.
TNonNullPtr<verse::classifiable_subset_var> MakeClassifiableSubsetVar(TArray<FVerseValue> const& InElements)
{
	TNonNullPtr<classifiable_subset_var> SubsetOut = NewObject<classifiable_subset_var>(GetInstantiationOuter(), NAME_None, GetInstantiationFlags());

	TNonNullPtr<classifiable_subset> NewActualSubset = MakeClassifiableSubset(InElements);
	SubsetOut->Write(NewActualSubset);

	return SubsetOut;
}

// TODO: make this operate on `classifiable_subset` once the `ref` keyword exists, https://jira.it.epicgames.com/browse/SOL-7982.
TNonNullPtr<classifiable_subset_key> operator_U_2eAdd_U(TNonNullPtr<verse::classifiable_subset_var> InSet, FVerseValue const& InElement)
{
	TNonNullPtr<classifiable_subset> NewActualSubset = NewObject<classifiable_subset>(InSet, NAME_None, RF_Public);
	TNonNullPtr<classifiable_subset_key> NewKey = NewObject<classifiable_subset_key>(NewActualSubset, NAME_None, RF_Public);

	classifiable_subset::ElementKeyMap TempElements = InSet->Read()->Elements.Get();
	TempElements.Add(NewKey, InElement);
	
	NewActualSubset->Elements.Init(MoveTemp(TempElements), NewActualSubset);
	InSet->Write(NewActualSubset);

	return NewKey;
}

// TODO: make this operate on `classifiable_subset` once the `ref` keyword exists, https://jira.it.epicgames.com/browse/SOL-7982.
TOptional<EVerseTrue> operator_U_2eRemove_U(TNonNullPtr<verse::classifiable_subset_var> InSet, TNonNullPtr<classifiable_subset_key> InKey)
{
	TNonNullPtr<classifiable_subset> OldActualSubset = InSet->Read();
	if (OldActualSubset->Elements.Get().Find(InKey) == nullptr)
	{
		return {};
	}

	classifiable_subset::ElementKeyMap TempElements = OldActualSubset->Elements;
	TempElements.Remove(InKey);

	TNonNullPtr<classifiable_subset> NewActualSubset = NewObject<classifiable_subset>(InSet, NAME_None, RF_Public);
	NewActualSubset->Elements.Init(MoveTemp(TempElements), NewActualSubset);
	InSet->Write(NewActualSubset);

	return { EVerseTrue::Value };
}

TNonNullPtr<classifiable_subset> operator_U_2b_U(TNonNullPtr<classifiable_subset> InSetL, TNonNullPtr<classifiable_subset> InSetR)
{
	classifiable_subset::ElementKeyMap TempElements;
	TempElements.Reserve(InSetL->Elements.Get().Num() + InSetR->Elements.Get().Num());
	TempElements.Append(InSetL->Elements.Get());
	TempElements.Append(InSetR->Elements.Get());

	TNonNullPtr<classifiable_subset> NewSet = NewObject<classifiable_subset>(GetTransientPackage(), NAME_None, RF_Public);
	NewSet->Elements.Init(MoveTemp(TempElements), NewSet);
	return NewSet;
}

TNonNullPtr<classifiable_subset> operator_U_2eFilterByType_U(TNonNullPtr<classifiable_subset> InSet, castable_type element_type)
{
	classifiable_subset::ElementKeyMap TempElements;

	for (const auto& ElementPair : InSet->Elements.Get())
	{
		if (IsOfTypeInternal(ElementPair.Value, element_type))
		{
			TempElements.Add(ElementPair.Key, ElementPair.Value);
		}
	}

	TNonNullPtr<classifiable_subset> NewSet = NewObject<classifiable_subset>(GetTransientPackage(), NAME_None, RF_Public);
	NewSet->Elements.Init(MoveTemp(TempElements), NewSet);
	return NewSet;
}

} // namespace Verse

} // namespace verse


