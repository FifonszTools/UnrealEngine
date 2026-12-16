// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "StructUtils/StructView.h"

#include "VerbMessageBase.generated.h"

#define UE_API VERB_API

/** Base message data used for broadcasting messages from native code or through a bridge module */
USTRUCT(MinimalAPI)
struct FVerbMessageBase
{
	GENERATED_BODY()
	virtual ~FVerbMessageBase() = default;
	
	/** If true, this message can be processed against native listeners */
	virtual bool SupportNativeListeners() const { return true; }
	
	/** If true, native listeners receive ResolveVerbMessage()'s result instead of this message */
	virtual bool WithVerbMessageResolver() const { return false; }
	
	/** The message native listeners receive, resolved once per broadcast. Empty reaches no native listener; the result must also support native listeners */
	UE_API virtual TInstancedStruct<FVerbMessageBase> ResolveVerbMessage() const;
	
	/** For bridge listeners that take an object rather than a struct (the object `ResolveEventObject()` returns). The core dispatch never calls it */
	virtual bool SupportEventObjectListeners() const { return false; }

	/**
	 * For bridge modules; the core dispatch never calls this either. May return nullptr.
	 * A bridge may call it once per listener it reaches, so keep it cheap and return the same object each time.
	 */
	UE_API virtual UObject* ResolveEventObject() const;
	
	/** Used to convert this message into a string */
	virtual FString ToString() const { return FString(); }
};

#undef UE_API