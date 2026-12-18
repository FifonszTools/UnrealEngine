// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "A2UIFeaturesLibrary.h"

#include "A2UIFeatureRegistry.h"
#include "A2UIFeatureTools.h"
#include "Dom/JsonObject.h"
#include "ModelContextProtocolSession.h"
#include "ModelContextProtocolToolResults.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(A2UIFeaturesLibrary)

FString UA2UIFeaturesLibrary::RunTool(const FString& ToolName, const FString& ParamsJson)
{
	for (const TSharedRef<IModelContextProtocolTool>& Tool : UE::A2UIFeatures::MakeTools())
	{
		if (Tool->GetName() != ToolName)
		{
			continue;
		}

		TSharedPtr<FJsonObject> Params;
		if (!FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(ParamsJson), Params) || !Params.IsValid())
		{
			Params = MakeShared<FJsonObject>();
		}

		// The tools run on the game thread, where scripts are, so the result is back before this returns.
		FString ResultText;
		Tool->RunAsync(FModelContextProtocolToolRequestId(), Params, [&ResultText](const FModelContextProtocolToolResult& Result)
		{
			if (Result.JsonObject.IsValid())
			{
				const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer = TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&ResultText);
				FJsonSerializer::Serialize(Result.JsonObject.ToSharedRef(), Writer);
			}
		});
		return ResultText;
	}
	return FString();
}

bool UA2UIFeaturesLibrary::IsSurfaceRegistered(FName SurfaceId)
{
	return UE::A2UIFeatures::IsSurfaceRegistered(SurfaceId);
}

FString UA2UIFeaturesLibrary::GetPublishedFeaturesDirectory(FName SurfaceId)
{
	return UE::A2UIFeatures::GetPublishedFeaturesDirectory(SurfaceId);
}

FString UA2UIFeaturesLibrary::GetSpacesDirectory(FName SurfaceId)
{
	return UE::A2UIFeatures::GetSpacesDirectory(SurfaceId);
}
