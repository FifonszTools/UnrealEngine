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
