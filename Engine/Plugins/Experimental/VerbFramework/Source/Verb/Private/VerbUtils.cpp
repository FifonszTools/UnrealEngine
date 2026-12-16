// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#include "VerbUtils.h"
#include "GameFramework/Controller.h"
#include "GameFramework/Pawn.h"
#include "GameFramework/PlayerState.h"
#include "Templates/Casts.h"
#include "UObject/Class.h"
#include "UObject/Object.h"
#include "VerbFilter.h"
#include "VerbMessages/VerbMessageBase.h"

namespace VerbUtils
{
	APlayerState* GetPlayerStateFromObject(UObject* InObject)
	{
		if (!InObject)
		{
			return nullptr;
		}
		
		if (APlayerState* PlayerState = Cast<APlayerState>(InObject))
		{
			return PlayerState;
		}
	
		if (const AController* Controller = Cast<AController>(InObject))
		{
			return Controller->PlayerState;
		}
	
		if (const APawn* Pawn = Cast<APawn>(InObject))
		{
			return Pawn->GetPlayerState();
		}
		
		// Fallback to traversing the outer chain which covers things like ActorComponents
		return InObject->GetTypedOuter<APlayerState>();
	}

	AController* GetControllerFromObject(UObject* InObject)
	{
		if (!InObject)
		{
			return nullptr;
		}
		
		if (AController* Controller = Cast<AController>(InObject))
		{
			return Controller;
		}
		
		if (const APlayerState* PlayerState = Cast<APlayerState>(InObject))
		{
			return PlayerState->GetOwningController();
		}
	
		if (const APawn* Pawn = Cast<APawn>(InObject))
		{
			return Pawn->GetController();
		}
		
		// Fallback to traversing the outer chain which covers things like ActorComponents
		return InObject->GetTypedOuter<AController>();
	}

	FString GetVerbMessageDisplayName(const TConstStructView<FVerbMessageBase>& InStruct)
	{
		if (InStruct.IsValid())
		{
			FString ImplementedName = InStruct.Get().ToString();
			if (!ImplementedName.IsEmpty())
			{
				return ImplementedName;
			}
			
			return GetStructDisplayName(InStruct);
		}
	
		return FString("Unknown Message");
	}

	FString GetVerbFilterDisplayName(const TConstStructView<FVerbFilter>& InStruct)
	{
		return GetStructDisplayName(InStruct);
	}

	FString GetStructDisplayName(const FConstStructView& InStruct)
	{
		if (InStruct.IsValid())
		{
			if (const UScriptStruct* ScriptStruct = InStruct.GetScriptStruct())
			{
				// Prefix F to match the native struct name
				FString UnrealName = TEXT("F");
				ScriptStruct->AppendName(UnrealName);
				return UnrealName;
			}
		}
	
		return FString("Unknown Struct");
	}

	UObject* ResolveStandardizedObjectParticipant(UObject* InOriginalParticipant)
	{
		return GetPlayerStateFromObject(InOriginalParticipant);
	}
}

