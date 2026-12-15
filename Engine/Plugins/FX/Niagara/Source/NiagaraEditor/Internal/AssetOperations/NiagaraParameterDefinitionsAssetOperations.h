// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

#define UE_API NIAGARAEDITOR_API

class FText;
class INiagaraParameterDefinitionsSubscriber;
class UNiagaraParameterDefinitions;
struct FGuid;

/** Parameter definitions subscriptions of a system, emitter or versioned script; each change broadcasts the subscriber's OnSubscribedParameterDefinitionsChanged once. */
namespace UE::Niagara::AssetOperations
{
	/** Whether AddParameterDefinitionsToSubscriber would subscribe Subscriber to Definitions: a subscriber whose object and source graphs resolve, not yet subscribed to them. */
	bool CanAddParameterDefinitionsToSubscriber(INiagaraParameterDefinitionsSubscriber& Subscriber, const UNiagaraParameterDefinitions& Definitions, FText& OutReason);

	/** Subscribes Subscriber to Definitions without linking any parameter. False, with nothing changed and OutReason saying why, when CanAddParameterDefinitionsToSubscriber refuses it. */
	UE_API bool AddParameterDefinitionsToSubscriber(INiagaraParameterDefinitionsSubscriber& Subscriber, UNiagaraParameterDefinitions& Definitions, FText* OutReason = nullptr, bool bShouldTransact = true);

	/** Whether RemoveParameterDefinitionsFromSubscriber would remove the subscription: a subscriber that, with the subscribers it owns, resolves, subscribed to definitions with this id. */
	bool CanRemoveParameterDefinitionsFromSubscriber(INiagaraParameterDefinitionsSubscriber& Subscriber, const FGuid& DefinitionsUniqueId, FText& OutReason);

	/** Removes the subscription and synchronizes for it alone, in the subscriber and those it owns, unlinking parameters no definitions asset has. False, with nothing changed and OutReason saying why, when refused. */
	bool RemoveParameterDefinitionsFromSubscriber(INiagaraParameterDefinitionsSubscriber& Subscriber, const FGuid& DefinitionsUniqueId, FText* OutReason = nullptr, bool bShouldTransact = true);
}

#undef UE_API
