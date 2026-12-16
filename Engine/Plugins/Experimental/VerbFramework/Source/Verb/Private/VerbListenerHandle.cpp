// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#include "VerbListenerHandle.h"

#include "VerbSubsystem.h"

TSet<TObjectPtr<UObject>> UVerbListenerHandle::GetParticipants() const
{
	if (const UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(this))
	{
		return VerbSubsystem->GetVerbParticipants(this);
	}
		
	return {};
}

void UVerbListenerHandle::AddParticipant(TNonNullPtr<UObject> Participant)
{
	if (UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(this))
	{
		return VerbSubsystem->AddVerbParticipant(this, Participant);
	}
}

void UVerbListenerHandle::RemoveParticipant(TNonNullPtr<UObject> Participant)
{
	if (UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(this))
	{
		return VerbSubsystem->RemoveVerbParticipant(this, Participant);
	}
}

void UVerbListenerHandle::Unregister()
{
	if (UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(this))
	{
		return VerbSubsystem->UnregisterVerbFilter(this);
	}
}

bool UVerbListenerHandle::IsRegistered() const
{
	if (const UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(this))
	{
		return VerbSubsystem->IsHandleRegistered(this);
	}
	
	return false;
}
