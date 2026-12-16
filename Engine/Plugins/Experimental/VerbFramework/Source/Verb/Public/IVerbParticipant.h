// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/Interface.h"
#include "IVerbParticipant.generated.h"

#define UE_API VERB_API

UINTERFACE(MinimalAPI, NotBlueprintable)
class UVerbParticipant : public UInterface
{
	GENERATED_BODY()
};

/** Interface used to allow objects to decide who will represent them as a participant in a verb */
class IVerbParticipant
{
	GENERATED_BODY()

public:
	/** 
	 * Returns the object that stands for this one as a verb participant and author. Return nullptr to use this object itself.
	 * Applied on add, remove and broadcast, but a stored participant is not re-resolved: keep the result stable while registered,
	 * or RemoveParticipant misses it and this object's broadcasts stop matching.
	 **/
	virtual UObject* GetVerbParticipant() const = 0;
};

#undef UE_API