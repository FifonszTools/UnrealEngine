// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AsyncFunctionResult/AsyncFunctionResult.h"
#include "MetasoundFrontendDocument.h"

#include "MetasoundEditorNodeClassTypes.generated.h"

#define UE_API METASOUNDEDITOR_API

// Node class listing as scripts and agents read it.

/** A class input or output (FMetasoundFrontendClassVertex), flattened. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundNodeClassPin
{
	GENERATED_BODY()

	UPROPERTY(meta = (PythonReadOnly))
	FName Name;

	/** MetaSound data type, e.g. "Audio", "Float". None for a pin with AllowedTypeNames. ConnectNodes sets its type from the connected pin. */
	UPROPERTY(meta = (PythonReadOnly))
	FName TypeName;

	/** Data types the pin can take, e.g. ["Float", "Audio"]. Empty for a fixed-type pin. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FName> AllowedTypeNames;

	/** Value for a pin read once at construction, Reference for one read every block. */
	UPROPERTY(meta = (PythonReadOnly))
	EMetasoundFrontendVertexAccessType AccessType = EMetasoundFrontendVertexAccessType::Unset;

	/** What the pin is for, from the class author. Often the only record of its meaning. */
	UPROPERTY(meta = (PythonReadOnly))
	FString Description;

	/** Class default; what clearing an authored value restores. Empty for outputs. */
	UPROPERTY(meta = (PythonReadOnly))
	FString Default;
};

/** Every input and output pin a node class declares. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundNodeClassPins
{
	GENERATED_BODY()

	FMetaSoundNodeClassPins() = default;
	UE_API explicit FMetaSoundNodeClassPins(const FMetasoundFrontendClassInterface& InInterface);

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FMetaSoundNodeClassPin> Inputs;

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FMetaSoundNodeClassPin> Outputs;
};

/** A registered node class at its highest version, as GetAllNodeClasses lists it. */
USTRUCT(MinimalAPI, meta = (PythonType))
struct FMetaSoundNodeClassInfo
{
	GENERATED_BODY()

	/** In the form AddNode and DescribeNodeClass take. An asset's Name is a GUID. */
	UPROPERTY(meta = (PythonReadOnly))
	FMetasoundFrontendClassName ClassName;

	UPROPERTY(meta = (PythonReadOnly))
	int32 MajorVersion = 0;

	UPROPERTY(meta = (PythonReadOnly))
	int32 MinorVersion = 0;

	/** Editor label. For an asset, its asset name. */
	UPROPERTY(meta = (PythonReadOnly))
	FString DisplayName;

	UPROPERTY(meta = (PythonReadOnly))
	FString Description;

	/** Palette category path, outermost first. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FString> Category;

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FString> Keywords;

	/** One data type per input, in pin order. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FName> InputTypeNames;

	/** One data type per output, in pin order. */
	UPROPERTY(meta = (PythonReadOnly))
	TArray<FName> OutputTypeNames;

	/**
	 * False for what AddNode refuses: Input / Output / Literal / Variable / Template scaffolding, and
	 * MetaSounds that aren't Referenceable.
	 */
	UPROPERTY(meta = (PythonReadOnly))
	bool bIsAddable = false;
};

/** Pending node class listing. On a cold editor, completes only once the asset scan settles. */
UCLASS(MinimalAPI)
class UMetaSoundNodeClassListAsyncResult : public UAsyncFunctionResult
{
	GENERATED_BODY()

public:
	// The base resolves schema and payload by this name.
	bool SetValue(TArray<FMetaSoundNodeClassInfo>&& InValue)
	{
		return MaybeBroadcastSuccessfulCompletion(MoveTemp(InValue), Value);
	}

	UPROPERTY(meta = (PythonReadOnly))
	TArray<FMetaSoundNodeClassInfo> Value;
};

#undef UE_API
