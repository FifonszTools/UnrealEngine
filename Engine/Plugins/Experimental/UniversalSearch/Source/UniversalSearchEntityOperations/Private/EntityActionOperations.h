// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "DataStorage/CommonTypes.h"
#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "TaggedOperationSystem.h"
#include "UObject/ObjectMacros.h"

#include "EntityActionOperations.generated.h"

/** Verb tag for operations that copy the file path of an entity's package. */
USTRUCT(meta = (DisplayName = "Copy Entity File Path Operation"))
struct FEntityCopyFilePathOperationTag final : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

/** Verb tag for operations that copy an entity's object path. */
USTRUCT(meta = (DisplayName = "Copy Entity Object Path Operation"))
struct FEntityCopyObjectPathOperationTag final : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

/** Verb tag for operations that open an entity's package in the Reference Viewer. */
USTRUCT(meta = (DisplayName = "Entity Reference Viewer Operation"))
struct FEntityReferenceViewerOperationTag final : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

UCLASS()
class UEntityCopyFilePathOperationSystem final : public UTaggedOperationSystem
{
	GENERATED_BODY()

public:
	virtual const UScriptStruct* GetOperationTag() const override { return FEntityCopyFilePathOperationTag::StaticStruct(); }
};

UCLASS()
class UEntityCopyObjectPathOperationSystem final : public UTaggedOperationSystem
{
	GENERATED_BODY()

public:
	virtual const UScriptStruct* GetOperationTag() const override { return FEntityCopyObjectPathOperationTag::StaticStruct(); }
};

UCLASS()
class UEntityReferenceViewerOperationSystem final : public UTaggedOperationSystem
{
	GENERATED_BODY()

public:
	virtual const UScriptStruct* GetOperationTag() const override { return FEntityReferenceViewerOperationTag::StaticStruct(); }
};

/** Entity actions besides the standard ones. Universal Search lists them by these names. */
namespace UE::Editor::DataStorage::Actions::Entity
{
	inline const FName CopyFilePath = TEXT("CopyEntityFilePath");
	inline const FName CopyObjectPath = TEXT("CopyEntityObjectPath");
	inline const FName ReferenceViewer = TEXT("OpenEntityInReferenceViewer");
}

/**
 * Registers the TEDS operations for Scene Graph entities in the level: Focus frames the entity, Select selects it, and
 * Copy File Path, Copy Object Path and Reference Viewer do what the entity's context menu items do.
 */
UCLASS()
class UEntityActionOperationsFactory final : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	virtual void PostRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;
	virtual void PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;

private:
	TArray<UE::Editor::DataStorage::RowHandle> OperationRows;
};
