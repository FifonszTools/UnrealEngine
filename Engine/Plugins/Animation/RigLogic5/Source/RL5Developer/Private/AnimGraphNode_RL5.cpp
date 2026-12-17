// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AnimGraphNode_RL5.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AnimGraphNode_RL5)

#define LOCTEXT_NAMESPACE "AnimGraphNode_RL5"

FText UAnimGraphNode_RL5::GetTooltipText() const
{
	return LOCTEXT("Tooltip", "Evaluates the RigLogic 5 rig of the DNA3 asset attached to the skeletal mesh: raw controls and mesh region masks in from curves, joints, morph target curves and animated map curves out.");
}

FText UAnimGraphNode_RL5::GetNodeTitle(ENodeTitleType::Type TitleType) const
{
	return LOCTEXT("Title", "RigLogic 5");
}

FString UAnimGraphNode_RL5::GetNodeCategory() const
{
	return TEXT("RigLogic 5");
}

#undef LOCTEXT_NAMESPACE
