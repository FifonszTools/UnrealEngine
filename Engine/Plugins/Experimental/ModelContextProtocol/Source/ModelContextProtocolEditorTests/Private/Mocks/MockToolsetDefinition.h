// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "ToolsetCore/ToolsetPermissionProvider.h"
#include "ToolsetRegistry/ToolsetDefinition.h"

#include "MockToolsetDefinition.generated.h"

/**
 * Mock UToolsetDefinition subclass for testing ToolsetRegistry integration with MCP.
 */
UCLASS()
class UMockToolsetDefinition : public UToolsetDefinition
{
	GENERATED_BODY()

public:
	/** Greets a person by name */
	UFUNCTION(meta = (AICallable))
	static FString Greet(const FString& Name);

	/** Adds two numbers together */
	UFUNCTION(meta = (AICallable, AIAccessMode = "Read"))
	static int32 Add(int32 A, int32 B);

	static inline TArray<FName> ToolsToHide;

	virtual TArray<FName> GetToolsToHide_Implementation(const TScriptInterface<IToolsetPermissionProvider>&) const override { return ToolsToHide; }
};

UCLASS(Hidden)
class UMockModelContextProtocolPermissionProvider : public UObject, public IToolsetPermissionProvider
{
	GENERATED_BODY()

public:
	virtual TArray<FString> GetGrantedRoles() const override { return {}; }
	virtual bool IsRestricted() const override { return false; }
};
