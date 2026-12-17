// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "RigMapperDefinitionScriptTypes.h"

#include "RigMapperAssetScriptTypes.generated.h"

class URigMapperDefinition;

/** Which side wins when unapplied graph edits conflict with a definition changed outside the graph. */
UENUM(BlueprintType)
enum class ERigMapperScriptConflictResolution : uint8
{
	/** Write the graph over the external definition change. */
	KeepGraph,
	/** Rebuild the graph from the definition, discarding its unapplied edits. */
	KeepDefinition,
};

/** Result of a definition asset operation (create/open/save/close/duplicate/delete). */
USTRUCT(MinimalAPI, BlueprintType)
struct FRigMapperScriptAssetInfo
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	bool bSucceeded = false;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	FString Status;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	TObjectPtr<URigMapperDefinition> Definition;

	/** Object path (`/Game/Folder/Name.Name`). For DeleteDefinition this is the path the asset had. */
	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	FString AssetPath;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	bool bEditorOpen = false;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	bool bPackageDirty = false;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	FRigMapperScriptDocumentInfo Document;
};

/** Definitions found by ListDefinitions. */
USTRUCT(MinimalAPI, BlueprintType)
struct FRigMapperScriptAssetList
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	bool bSucceeded = false;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	FString Status;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	TArray<FRigMapperScriptAssetInfo> Assets;
};

/** One named sample value for EvaluateDefinition. */
USTRUCT(MinimalAPI, BlueprintType)
struct FRigMapperScriptSample
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadWrite, Category = "RigMapperDefinition")
	FString Name;

	UPROPERTY(BlueprintReadWrite, Category = "RigMapperDefinition")
	double Value = 0.0;
};

/** Named sample evaluation of the current unsaved graph (or saved definition). */
USTRUCT(MinimalAPI, BlueprintType)
struct FRigMapperScriptEvaluateResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperDefinition")
	bool bSucceeded = false;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperDefinition")
	FString Status;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperDefinition")
	bool bFromEditorGraph = false;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperDefinition")
	bool bValid = false;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperDefinition")
	TArray<FRigMapperScriptSample> Outputs;
};

/** Named inputs for one independent frame. Omitted channels remain unset. */
USTRUCT(MinimalAPI, BlueprintType)
struct FRigMapperScriptInputFrame
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadWrite, Category = "RigMapperDefinition")
	TArray<FRigMapperScriptSample> Inputs;
};

/** Ordered evaluations, or an empty array and diagnostic if the batch was rejected. */
USTRUCT(MinimalAPI, BlueprintType)
struct FRigMapperScriptFrameBatchResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperDefinition")
	bool bSucceeded = false;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperDefinition")
	FString Status;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperDefinition")
	TArray<FRigMapperScriptEvaluateResult> Frames;
};

/** Result of baking an ordered chain of RigMapper definitions into one destination definition asset. */
USTRUCT(MinimalAPI, BlueprintType)
struct FRigMapperScriptBakeResult
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	bool bSucceeded = false;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	FString Status;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	TObjectPtr<URigMapperDefinition> Definition;

	/** Object path of the baked definition (`/Game/Folder/Name.Name`). */
	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	FString AssetPath;

	/** True when a new destination asset was created; false when an existing asset was updated. */
	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	bool bCreatedNewAsset = false;

	/** Number of inputs in the baked definition. */
	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	int32 InputCount = 0;

	/** Number of features (WeightedSum, SDK, Multiply, MathOp) in the baked definition. */
	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	int32 FeatureCount = 0;

	/** Number of outputs (including NullOutputs) in the baked definition. */
	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	int32 OutputCount = 0;

	/** Validation and bake error messages. */
	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	TArray<FString> Errors;

	/** Validation and bake warning messages, including dropped or unmatched terms between layers. */
	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	TArray<FString> Warnings;

	UPROPERTY(BlueprintReadOnly, Category = "RigMapperAsset")
	FRigMapperScriptDocumentInfo Document;
};


