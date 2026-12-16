// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "UObject/ObjectMacros.h"

#include "VerseActionOperations.generated.h"

namespace UE::UniversalSearch::VerseOperations
{
	/** Whether the editor's last Verse build compiled the function or class at VersePath, as the compiler spells it, from a source file. */
	bool CanOpenVerseDefinition(const FString& VersePath);
}

/**
 * Registers the TEDS operations for Verse path rows: Open (the default) opens the Verse asset of a class, interface or field, or else the
 * Verse source of a class, interface or function. Browse shows the definition in the Verse Content Browser, or a function's class or
 * module.
 */
UCLASS()
class UVerseActionOperationsFactory final : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	virtual void PostRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;
	virtual void PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;

private:
	TArray<UE::Editor::DataStorage::RowHandle> OperationRows;
};
