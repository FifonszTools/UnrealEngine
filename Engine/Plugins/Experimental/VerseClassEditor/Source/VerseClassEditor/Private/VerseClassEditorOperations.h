// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageFactory.h"
#include "UObject/ObjectMacros.h"
#include "VerseClassEditorNames.h"

#include "VerseClassEditorOperations.generated.h"

/**
 * Registers the TEDS Open operation that shows a Verse class or interface in the Verse Class Editor. It runs after
 * opening the class's asset and before opening its .verse file.
 */
UCLASS()
class UVerseClassEditorOperationsFactory final : public UEditorDataStorageFactory
{
	GENERATED_BODY()

public:
	static constexpr const TCHAR* OperationName = UE::VerseClassEditor::OpenOperationName;

	virtual void PostRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;
	virtual void PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage) override;

private:
	UE::Editor::DataStorage::RowHandle OperationRow;
};
