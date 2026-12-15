// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Map.h"
#include "CoreTypes.h"
#include "Misc/CoreMiscDefines.h"
#include "Relevancy/ITakeRecorderRelevancyMonitor.h"
#include "Relevancy/TakeRecorderRelevancyRuleSetDefinition.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"

#include "TakeRecorderRelevantSourceDefaults.generated.h"

struct FPropertyChangedChainEvent;

#define UE_API TAKERECORDERSOURCES_API

/**
 * Base class for project-wide initial values for new Relevant sources. The values are copied into a source once, when it is added,
 * so later changes here do not affect existing sources and a source can override every value.
 */
UCLASS(Abstract, MinimalAPI, config = Game, defaultconfig, Experimental)
class UE_EXPERIMENTAL(6.0, "Take Recorder Relevancy is experimental and may change in a future release.") UTakeRecorderRelevantSourceDefaults : public UObject
{
	GENERATED_BODY()

public:
	//~ Begin UObject
#if WITH_EDITOR
	UE_API virtual void PostEditChangeChainProperty(FPropertyChangedChainEvent& InPropertyChangedEvent) override;
#endif // WITH_EDITOR
	//~ End UObject

	/**
	 * Rule sets a new source starts with. An actor is relevant if any rule set accepts it.
	 * A rule set added in the editor is named RuleSet_1, RuleSet_2 and so on, using the first name not already in use.
	 */
	UPROPERTY(Config, EditAnywhere, Category = "Relevancy", meta = (GetNextKey = "GetNextDefaultRuleSetName"))
	TMap<FName, FTakeRecorderRelevancyRuleSetDefinition> DefaultRuleSets;

	/** Whether all rule set actors should be gathered by default or not. */
	UPROPERTY(Config, EditAnywhere, Category = "Relevancy")
	bool bUseAllRuleSetActors = false;

	/** Whether a new source treats every considered actor as relevant when it has no evaluators. */
	UPROPERTY(Config, EditAnywhere, Category = "Relevancy")
	bool bRelevantWhenNoEvaluators = false;

	/** How a new source records an actor once relevant. */
	UPROPERTY(Config, EditAnywhere, Category = "Relevancy")
	ETakeRecorderRelevancyMode RelevancyMode = ETakeRecorderRelevancyMode::EveryChange;

private:
#if WITH_EDITOR
	/** @return The first unused name of the form RuleSet_N. Called by the details panel to name an entry added to DefaultRuleSets. */
	UFUNCTION()
	FName GetNextDefaultRuleSetName() const;
#endif // WITH_EDITOR
};

#undef UE_API
