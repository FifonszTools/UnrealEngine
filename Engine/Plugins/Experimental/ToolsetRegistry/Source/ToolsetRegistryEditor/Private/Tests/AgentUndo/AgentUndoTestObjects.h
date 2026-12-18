// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/ITransactionObjectAnnotation.h"
#include "Templates/SharedPointer.h"
#include "UObject/Object.h"
#include "UObject/ObjectPtr.h"

#include "AgentUndoTestObjects.generated.h"

// Object with a representative property mix (value, string, container, object
// reference) for exercising agent undo record capture and restore.
UCLASS()
class UAgentUndoTestObject : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY()
	int32 IntValue = 0;

	UPROPERTY()
	FString StringValue;

	UPROPERTY()
	TArray<int32> IntArray;

	UPROPERTY()
	TObjectPtr<UObject> ObjectRef;

	UPROPERTY()
	FName NameValue;
};

// Annotation carrying one value of the object it was made for.
class FAgentUndoTestAnnotation final : public ITransactionObjectAnnotation
{
public:
	FAgentUndoTestAnnotation(int32 InAnnotatedValue, int32 InPayloadBytes)
		: AnnotatedValue(InAnnotatedValue)
	{
		Payload.SetNumZeroed(InPayloadBytes);
	}

	virtual void AddReferencedObjects(FReferenceCollector& Collector) override
	{
	}

	virtual void Serialize(FArchive& Ar) override
	{
		Ar << AnnotatedValue;
		Ar << Payload;
	}

private:
	int32 AnnotatedValue = 0;
	TArray<uint8> Payload;
};

// Object that keeps part of its state in a transaction annotation rather than its
// properties, as some imported assets keep their source data.
UCLASS()
class UAgentUndoTestAnnotatedObject : public UObject
{
	GENERATED_BODY()

public:
	// Not a property, so only the annotation carries it.
	int32 AnnotatedValue = 0;

	// Size of an opaque blob the annotation carries alongside AnnotatedValue.
	int32 AnnotationPayloadBytes = 0;

protected:
	virtual TSharedPtr<ITransactionObjectAnnotation> FactoryTransactionAnnotation(
		const ETransactionAnnotationCreationMode InCreationMode) const override
	{
		return MakeShared<FAgentUndoTestAnnotation>(
			AnnotatedValue, AnnotationPayloadBytes);
	}
};

class UAgentUndoTestChildObject;

// Object that lists child objects it is the outer of, as a Scene Graph entity
// lists its owned entities.
UCLASS()
class UAgentUndoTestParentObject : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY()
	TArray<TObjectPtr<UAgentUndoTestChildObject>> Children;
};

// Child that leaves its parent's list in PreEditUndo, as a Scene Graph entity
// does, and records the state each undo notification found it in.
UCLASS()
class UAgentUndoTestChildObject : public UObject
{
	GENERATED_BODY()

public:
	bool bPreEditUndoCalled = false;
	bool bValidAtPreEditUndo = false;
	const UObject* OuterAtPreEditUndo = nullptr;
	bool bPostEditUndoCalled = false;
	bool bValidAtPostEditUndo = false;

	virtual void PreEditUndo() override
	{
		Super::PreEditUndo();
		bPreEditUndoCalled = true;
		bValidAtPreEditUndo = IsValid(this);
		OuterAtPreEditUndo = GetOuter();
		if (UAgentUndoTestParentObject* Parent = Cast<UAgentUndoTestParentObject>(GetOuter()))
		{
			Parent->Children.Remove(this);
		}
	}

	virtual void PostEditUndo() override
	{
		Super::PostEditUndo();
		bPostEditUndoCalled = true;
		bValidAtPostEditUndo = IsValid(this);
	}
};

class UAgentUndoTestLinkedChildObject;

// Object that lists children pointing back at it, as an AI graph node lists its
// subnodes.
UCLASS()
class UAgentUndoTestListOwnerObject : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY()
	TArray<TObjectPtr<UAgentUndoTestLinkedChildObject>> Listed;
};

// Child that points back at the object listing it and joins that list again in
// PostEditUndo, as an AI graph subnode does with its parent node.
UCLASS()
class UAgentUndoTestLinkedChildObject : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(Transient)
	TObjectPtr<UAgentUndoTestListOwnerObject> ListOwner;

	virtual void PostEditUndo() override
	{
		Super::PostEditUndo();
		if (ListOwner)
		{
			ListOwner->Listed.AddUnique(this);
		}
	}
};

class UAgentUndoTestOwnerObject;

// Part that forwards its undo notifications to the owner it is an inner of, as a
// Scene Graph component does to its entity.
UCLASS()
class UAgentUndoTestPartObject : public UObject
{
	GENERATED_BODY()

public:
	virtual void PreEditUndo() override;
	virtual void PostEditUndo() override;
};

// Owner that lists its parts, as a Scene Graph entity lists its components, and
// records how many of them were still valid when it was first told of an undo:
// an entity tears down only the components that are valid at that point.
UCLASS()
class UAgentUndoTestOwnerObject : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY()
	TArray<TObjectPtr<UAgentUndoTestPartObject>> Parts;

	int32 NumPreEditUndoCalls = 0;
	int32 NumValidPartsAtFirstPreEditUndo = INDEX_NONE;

	virtual void PreEditUndo() override
	{
		Super::PreEditUndo();
		if (NumPreEditUndoCalls++ == 0)
		{
			NumValidPartsAtFirstPreEditUndo = 0;
			for (const TObjectPtr<UAgentUndoTestPartObject>& Part : Parts)
			{
				if (IsValid(Part))
				{
					++NumValidPartsAtFirstPreEditUndo;
				}
			}
		}
	}
};

inline void UAgentUndoTestPartObject::PreEditUndo()
{
	Super::PreEditUndo();
	if (UAgentUndoTestOwnerObject* Owner = Cast<UAgentUndoTestOwnerObject>(GetOuter()))
	{
		Owner->PreEditUndo();
	}
}

inline void UAgentUndoTestPartObject::PostEditUndo()
{
	Super::PostEditUndo();
	if (UAgentUndoTestOwnerObject* Owner = Cast<UAgentUndoTestOwnerObject>(GetOuter()))
	{
		Owner->PostEditUndo();
	}
}

// Stand-in for the layout of UAgentUndoTestObject after a class
// edit: IntValue is unchanged, StringValue was renamed, IntArray was retyped,
// ObjectRef was removed, and bBoolValue was added. Only IntValue should match
// a UAgentUndoTestObject pre-state by name during a tagged restore.
UCLASS()
class UAgentUndoTestReinstancedObject : public UObject
{
	GENERATED_BODY()

public:
	/** Unchanged: same name and type as UAgentUndoTestObject::IntValue. */
	UPROPERTY()
	int32 IntValue = 0;

	/** Renamed from StringValue. */
	UPROPERTY()
	FString RenamedStringValue;

	/** Retyped: was TArray<int32> in the original layout. */
	UPROPERTY()
	int32 IntArray = 0;

	/** Added: has no counterpart in the original layout. */
	UPROPERTY()
	bool bBoolValue = false;
};
