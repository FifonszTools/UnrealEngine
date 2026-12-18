// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"

#include "A2UIVerseLibrary.generated.h"

/** The Verse layout bindings for a surface that builds its own data model in Python (unreal.A2UIVerseLibrary). */
UCLASS()
class A2UIVERSE_API UA2UIVerseLibrary : public UObject
{
	GENERATED_BODY()

public:
	/**
	 * The rows of a library shape on a class, as JSON: the `shape` binding of a Verse layout, {shape, valid, hasContainer,
	 * error, holes, choices {hole: [{label, value}]}, rows [{index, key, opaque, text, canMoveUp, canMoveDown, canRemove,
	 * error, cells {hole: {text, items, error}}}]}. The stock verse.shape actions edit the rows given the shape and
	 * classPath in their context. Reads the code model a test points the tools at, else the editor's; "{}" with neither.
	 */
	UFUNCTION(BlueprintCallable, Category = "A2UI")
	static FString BuildShapeBinding(const FString& ClassVersePath, const FString& ShapeName);
};
