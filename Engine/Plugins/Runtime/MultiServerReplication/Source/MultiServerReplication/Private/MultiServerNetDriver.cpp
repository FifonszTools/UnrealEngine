// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MultiServerNetDriver.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MultiServerNetDriver)

void UMultiServerNetConnection::DestroyOwningActor()
{
	// A peer node is not a player. Its PlayerId can be this server's own account id, so the base class's PendingConnectionLost broadcast would log out that account.
	if (OwningActor != nullptr)
	{
		Super::DestroyOwningActor();
	}
}

bool UMultiServerNetDriver::InitBase(bool bInitAsClient, FNetworkNotify* InNotify, const FURL& URL, bool bReuseAddressAndPort, FString& Error)
{
	if (!Super::InitBase(bInitAsClient, InNotify, URL, bReuseAddressAndPort, Error))
	{
		return false;
	}

	NetConnectionClass = UMultiServerNetConnection::StaticClass();
	return true;
}

void UMultiServerNetDriver::SetWorld(UWorld* InWorld)
{
	Super::SetWorld(InWorld);

	// Unsubscribe from world tick events, these drivers are ticked manually outside of the normal world tick.
	UnregisterTickEvents(InWorld);
}