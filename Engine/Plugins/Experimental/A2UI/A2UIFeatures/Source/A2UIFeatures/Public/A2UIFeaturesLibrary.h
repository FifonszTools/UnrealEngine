// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"

#include "A2UIFeaturesLibrary.generated.h"

/**
 * A2UI Features for scripts: its MCP tools and where its files are, with JSON text in and out, so a surface plugin can
 * test its features and spaces from Python (unreal.A2UIFeaturesLibrary).
 */
UCLASS()
class A2UIFEATURES_API UA2UIFeaturesLibrary : public UObject
{
	GENERATED_BODY()

public:
	/**
	 * Runs one of the MCP tools of features and spaces (a2ui_features, a2ui_feature, a2ui_publish_feature, a2ui_spaces,
	 * a2ui_space, a2ui_publish_space) with a JSON params object; the whole result object as JSON, empty for an unknown tool.
	 */
	UFUNCTION(BlueprintCallable, Category = "A2UI|Features")
	static FString RunTool(const FString& ToolName, const FString& ParamsJson);

	/** Whether a surface's features and spaces are registered. */
	UFUNCTION(BlueprintCallable, Category = "A2UI|Features")
	static bool IsSurfaceRegistered(FName SurfaceId);

	/** Where features published for a surface are kept. */
	UFUNCTION(BlueprintCallable, Category = "A2UI|Features")
	static FString GetPublishedFeaturesDirectory(FName SurfaceId);

	/** The folder of a surface's space files; empty when it isn't registered. */
	UFUNCTION(BlueprintCallable, Category = "A2UI|Features")
	static FString GetSpacesDirectory(FName SurfaceId);
};
