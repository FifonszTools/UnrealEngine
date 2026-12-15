// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TakeRecorderRelevantSourceDefaults.h"

#if WITH_EDITOR
#include "TakeRecorderSourcesUtils.h"
#include "UObject/UnrealType.h"
#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(TakeRecorderRelevantSourceDefaults)

#if WITH_EDITOR
void UTakeRecorderRelevantSourceDefaults::PostEditChangeChainProperty(FPropertyChangedChainEvent& InPropertyChangedEvent)
{
	Super::PostEditChangeChainProperty(InPropertyChangedEvent);

	for (TPair<FName, FTakeRecorderRelevancyRuleSetDefinition>& Entry : DefaultRuleSets)
	{
		for (FTakeRecorderRelevancyEvaluatorDefinition& EvaluatorDefinition : Entry.Value.Evaluators)
		{
			EvaluatorDefinition.SyncSettingsLayout();
		}
	}

	// Slider drags fire continuously, so only save once the change is committed.
	if (InPropertyChangedEvent.ChangeType != EPropertyChangeType::Interactive)
	{
		TryUpdateDefaultConfigFile();
	}
}

FName UTakeRecorderRelevantSourceDefaults::GetNextDefaultRuleSetName() const
{
	return TakeRecorderSourcesUtils::MakeUniqueRuleSetName(DefaultRuleSets);
}
#endif // WITH_EDITOR
