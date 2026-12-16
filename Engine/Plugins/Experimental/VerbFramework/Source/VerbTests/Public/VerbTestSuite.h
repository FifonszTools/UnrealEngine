// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "GameFramework/DefaultPawn.h"
#include "VerbFilter.h"
#include "VerbMessages/VerbMessageBase.h"
#include "IVerbParticipant.h"
#include "VerbTestSuite.generated.h"

USTRUCT(MinimalAPI)
struct FTestVerbFilter : public FVerbFilter
{
	GENERATED_BODY()

public:
	VERBTESTS_API virtual bool Evaluate(const TConstStructView<FVerbMessageBase>& MessageData) const override;

	bool bShouldFailEvaluation = false;
};

USTRUCT(MinimalAPI)
struct FTestVerbFilter_Failing : public FTestVerbFilter
{
	GENERATED_BODY()

	FTestVerbFilter_Failing()
	{
		bShouldFailEvaluation = true;
	}
};

USTRUCT(MinimalAPI)
struct FTestVerbMessage : public FVerbMessageBase
{
	GENERATED_BODY()
};

/** Opts into message resolution but resolves to nothing, so no native listener may receive it */
USTRUCT()
struct FTestVerbMessage_InvalidResolver : public FTestVerbMessage
{
	GENERATED_BODY()

	virtual bool WithVerbMessageResolver() const override { return true; }
	virtual TInstancedStruct<FVerbMessageBase> ResolveVerbMessage() const override { return {}; }
};

UCLASS(MinimalAPI)
class ATestPawn : public ADefaultPawn, public IVerbParticipant
{
	GENERATED_BODY()

public:
	VERBTESTS_API virtual UObject* GetVerbParticipant() const override;
};

/** A plain object with no PlayerState or controller behind it, used where a test needs fresh participant keys */
UCLASS()
class UVerbTestParticipant : public UObject
{
	GENERATED_BODY()
};
