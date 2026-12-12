// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialAggregate.h"
#include "Materials/IMaterialBuildEngineHost.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialAggregate)

bool UMaterialAggregate::IsEditorOnly() const
{
	return true;
}

#if WITH_EDITOR

static bool ContainsCyclicReference(const UMaterialAggregate* Aggregate, TArray<const UMaterialAggregate*>& Stack)
{
	if (!Aggregate)
	{
		return false;
	}

	// Check if Current is already in the stack (i.e., a cycle)
	if (Stack.Contains(Aggregate))
	{
		return true;
	}

	Stack.Push(Aggregate);

	// Look for cycles in any attribute of this aggregate
	for (const FMaterialAggregateAttribute& Attr : Aggregate->Attributes)
	{
		if (Attr.Type == EMaterialAggregateAttributeType::Aggregate && Attr.Aggregate)
		{
			if (ContainsCyclicReference(Attr.Aggregate, Stack))
			{
				return true;
			}
		}
	}

	Stack.Pop();
	return false;
}

// Makes sure that all attributes with an aggregate type don't reference back to this creating a cyclic dependency.
static void ClearCyclicDependencies(UMaterialAggregate* Aggregate, bool bDisplayNotifications)
{
	TArray<const UMaterialAggregate*> Stack;
	for (FMaterialAggregateAttribute& Attr : Aggregate->Attributes)
	{
		Stack.Empty(Stack.Num());
		if (Attr.Type == EMaterialAggregateAttributeType::Aggregate && ContainsCyclicReference(Aggregate, Stack))
		{
			if (bDisplayNotifications)
			{
				UE::MaterialBuild::GetEngineHost().OnMaterialAggregateCycleCleared(*Aggregate, Attr.Name);
			}

			// Reset the attribute to null.
			Attr.Aggregate = nullptr;
		}
	}
}

void UMaterialAggregate::PostLoad()
{
	ClearCyclicDependencies(this, false);

	Super::PostLoad();
}

void UMaterialAggregate::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (!(PropertyChangedEvent.ChangeType & EPropertyChangeType::ValueSet))
	{
		return;
	}

	const FName PropertyName = PropertyChangedEvent.Property ? PropertyChangedEvent.Property->GetFName() : NAME_None;

	if (PropertyName == GET_MEMBER_NAME_CHECKED(FMaterialAggregateAttribute, Type))
	{
		for (FMaterialAggregateAttribute& Attr : Attributes)
		{
			if (Attr.Type != EMaterialAggregateAttributeType::Aggregate)
			{
				Attr.Aggregate = nullptr;
			}
		}
	}
	else if (PropertyName == GET_MEMBER_NAME_CHECKED(FMaterialAggregateAttribute, Aggregate))
	{
		ClearCyclicDependencies(this, true);
	}
}

#endif // #if WITH_EDITOR
