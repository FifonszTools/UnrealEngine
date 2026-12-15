// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "AnimGraphNode_Base.h"
#include "AnimGraphNode_IdentityPose.h"
#include "Animation/AnimNodeBase.h"
#include "AnimBlueprintDslNodeClassTestFixtures.generated.h"

/**
 * Test-only anim graph node whose class name does not start with AnimGraphNode_, as the Fortnite and community nodes.
 * The overrides stand in for virtuals the identity pose node does not export.
 */
UCLASS(Hidden, NotBlueprintable)
class UDslTestPlainAnimNode : public UAnimGraphNode_IdentityPose
{
	GENERATED_BODY()

public:
	virtual FText GetTooltipText() const override { return FText::GetEmpty(); }
	virtual FText GetNodeTitle(ENodeTitleType::Type TitleType) const override { return FText::GetEmpty(); }
	virtual FLinearColor GetNodeTitleColor() const override { return FLinearColor::White; }
	virtual FString GetNodeCategory() const override { return FString(); }
};

/** Test-only node with the AnimGraphNode_ prefix, whose short name another test class shares. */
UCLASS(Hidden, NotBlueprintable)
class UAnimGraphNode_DslTestShadow : public UDslTestPlainAnimNode
{
	GENERATED_BODY()
};

/** Test-only node named like the prefixed one without the prefix. */
UCLASS(Hidden, NotBlueprintable)
class UDslTestShadow : public UDslTestPlainAnimNode
{
	GENERATED_BODY()
};

/** Test-only anim node with properties whose value only a pin holds: one Blueprint visible but not editable, one editable but transient. */
USTRUCT(BlueprintInternalUseOnly)
struct FDslTestPinOnlyAnimNode : public FAnimNode_Base
{
	GENERATED_BODY()

	UPROPERTY(BlueprintReadWrite, Category = Settings, meta = (PinShownByDefault))
	float Gain = 0.0f;

	/** Editable but transient, as the inputs of Steering and Orientation Warping: shown as a pin, outside the dialect's properties. */
	UPROPERTY(EditAnywhere, Transient, Category = Settings, meta = (PinShownByDefault))
	float Weight = 0.0f;

	/** Whether the node shows the Gain pin, as the expression source of Remap Curves shows its data asset pin. */
	UPROPERTY(EditAnywhere, Category = Settings)
	bool bUseGain = true;
};

/** Test-only editor node of FDslTestPinOnlyAnimNode. */
UCLASS(Hidden, NotBlueprintable)
class UAnimGraphNode_DslTestPinOnly : public UAnimGraphNode_Base
{
	GENERATED_BODY()

public:
	UPROPERTY(EditAnywhere, Category = Settings)
	FDslTestPinOnlyAnimNode Node;

	virtual FText GetNodeTitle(ENodeTitleType::Type TitleType) const override { return FText::GetEmpty(); }
	virtual FString GetNodeCategory() const override { return FString(); }

	virtual void CustomizePinData(UEdGraphPin* Pin, FName SourcePropertyName, int32 ArrayIndex) const override
	{
		Super::CustomizePinData(Pin, SourcePropertyName, ArrayIndex);
		if (Pin->PinName == GET_MEMBER_NAME_CHECKED(FDslTestPinOnlyAnimNode, Gain))
		{
			Pin->bHidden = !Node.bUseGain;
		}
	}
};
