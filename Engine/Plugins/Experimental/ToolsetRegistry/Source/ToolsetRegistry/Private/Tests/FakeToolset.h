// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Async/Future.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Dom/JsonObject.h"
#include "Misc/AutomationTest.h"
#include "Templates/SharedPointer.h"
#include "Templates/ValueOrError.h"
#include "UObject/StrongObjectPtr.h"

#include "ToolsetRegistry/ToolCallContext.h"
#include "ToolsetRegistry/Toolset.h"

#if WITH_DEV_AUTOMATION_TESTS

#define UE_API TOOLSETREGISTRY_API

namespace UE::ToolsetRegistry
{

class FFakeToolset : public FToolset
{
public:
	static const inline FString SUCCESSFUL_RESULT = FString(TEXT(R"({"result": "success"})"));

	UE_API FFakeToolset(const FString& Name);
	UE_API virtual ~FFakeToolset();

	UE_API FString GetToolsetName() const override;

	UE_API FString GetToolsetVersion() const override;
	UE_API FString GetToolsetDescription() const override;

	UE_API TSharedPtr<TPromise<TValueOrError<FString, FString>>> AddFakeToolCall(
		const FString& ToolName,
		TPromise<TValueOrError<FString, FString>>&& Promise =
			TPromise<TValueOrError<FString, FString>>());

	// Publish Annotations as the annotations of ToolName's schema entry. ToolName must be a tool
	// the fake publishes (SomeTool, or one added with AddFakeToolCall); the schema has no entry
	// to annotate otherwise.
	UE_API void SetToolAnnotations(const FString& ToolName, TSharedRef<FJsonObject> Annotations);

	// The context handed to the most recent ExecuteToolInternal call, so a test can assert what
	// dispatch passed down.
	FToolCallContext LastToolCallContext;

	// The tool name handed to the most recent ExecuteToolInternal call.
	FString LastToolName;

protected:
	UE_API virtual TFuture<TValueOrError<FString, FString>> ExecuteToolInternal(
		const FString& ToolName, const FString& JsonInput, FToolCallContext Context) override;

	UE_API virtual FToolsetJsonSchema GetJsonSchemaInternal() const override;

private:
	FString Name;
	TMap<FString, TSharedPtr<TPromise<TValueOrError<FString, FString>>>> ToolPromises;
	TMap<FString, TSharedRef<FJsonObject>> ToolAnnotations;
};

}

#undef UE_API

#endif
