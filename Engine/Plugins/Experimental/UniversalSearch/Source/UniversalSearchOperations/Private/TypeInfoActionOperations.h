// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "UObject/ObjectMacros.h"

#include "TypeInfoActionOperations.generated.h"

/** Registers the TEDS Open operation for native class and struct type rows: it opens the type's source file in the code IDE. */
UCLASS()
class UTypeInfoActionOperationsFactory final : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	virtual void PostRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;
	virtual void PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;

private:
	UE::Editor::DataStorage::RowHandle OpenSourceRow;
};
