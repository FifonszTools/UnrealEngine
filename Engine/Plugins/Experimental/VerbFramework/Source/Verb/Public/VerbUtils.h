// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once
#include "VerbTypes.h"
#include "StructUtils/StructView.h"

struct FVerbFilter;
class APlayerState;
class UObject;
class AController;

#define UE_API VERB_API

namespace VerbUtils
{
	/** PlayerState of a PlayerState, controller, pawn or object outered to a PlayerState; nullptr otherwise */
	[[nodiscard]] UE_API APlayerState* GetPlayerStateFromObject(UObject* InObject);
	/** Controller of a controller, PlayerState, pawn or object outered to a controller; nullptr otherwise */
	[[nodiscard]] UE_API AController* GetControllerFromObject(UObject* InObject);
		
	/** Helper to resolve a display name from the provided verb message */
	UE_API FString GetVerbMessageDisplayName(const TConstStructView<FVerbMessageBase>& InStruct);
	
	/** Helper to resolve a display name from the provided Verb Filter */
	UE_API FString GetVerbFilterDisplayName(const TConstStructView<FVerbFilter>& InStruct);
	
	/** Helper to resolve a display name from the provided struct */
	UE_API FString GetStructDisplayName(const FConstStructView& InStruct);
	
	/** The PlayerState of an object tied to a player (PlayerState, controller or pawn with a PlayerState, or object outered to a PlayerState); nullptr otherwise */
	UE_API UObject* ResolveStandardizedObjectParticipant(UObject* InOriginalParticipant);
}

#undef UE_API