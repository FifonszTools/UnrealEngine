// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Internationalization/Text.h"
#include "UObject/Object.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "StreamingFilterDetails.generated.h"

class UClass;

/**
 * Read-only description of one streaming filter class, shown in the details panel of the Streaming Filters editor.
 * A filter is a Verse class with no per-world instance (unlike an actor data layer instance), so the panel shows this
 * transient object instead, with what the class declares. The outliner row already shows the name, and the Entities
 * column how many entities of the level list it.
 */
UCLASS(Transient)
class UStreamingFilterDetails : public UObject
{
	GENERATED_BODY()

public:
	/** Fills every property from the filter class. */
	void Initialize(UClass* InFilterClass);

	UClass* GetFilterClass() const
	{
		return FilterClass.Get();
	}

	UPROPERTY(VisibleAnywhere, Category = "Streaming Filter")
	FText Type;

	/** The state the data layer runtime starts the layer in, before any change: InitialState for gameplay data layers. */
	UPROPERTY(VisibleAnywhere, Category = "Data Layer", meta = (EditCondition = "bIsDataLayer", EditConditionHides))
	FText InitialState;

	/** The layers an any_data_layer or all_data_layer combines. */
	UPROPERTY(VisibleAnywhere, Category = "Data Layer", meta = (EditCondition = "bHasMemberLayers", EditConditionHides))
	TArray<FString> MemberLayers;

private:
	UPROPERTY()
	bool bIsDataLayer = false;

	UPROPERTY()
	bool bHasMemberLayers = false;

	TWeakObjectPtr<UClass> FilterClass;
};
