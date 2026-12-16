// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Object.h"
#include "VerbListenerHandle.generated.h"

#define UE_API VERB_API

/**
 * Caller-owned token for one listener registration. The subsystem holds it only weakly: keep a strong reference while the
 * listener should receive messages. Once it is garbage collected the listener stops receiving and is unregistered at the next validation pass.
 */
UCLASS()
class UVerbListenerHandle : public UObject
{
	GENERATED_BODY()
	
public:
	/** This listener's participants, as stored (after IVerbParticipant redirection). Empty if unregistered */
	UE_API TSet<TObjectPtr<UObject>> GetParticipants() const;
	/** Adds an author this listener accepts, after IVerbParticipant redirection. No effect once unregistered */
	UE_API void AddParticipant(TNonNullPtr<UObject> Participant);
	/** Removes an author, after IVerbParticipant redirection. No effect once unregistered */
	UE_API void RemoveParticipant(TNonNullPtr<UObject> Participant);
	/** Unregisters the listener and removes its participants. No effect if already unregistered */
	UE_API void Unregister();
	/** True while the listener for this handle is registered */
	UE_API bool IsRegistered() const;
};

#undef UE_API