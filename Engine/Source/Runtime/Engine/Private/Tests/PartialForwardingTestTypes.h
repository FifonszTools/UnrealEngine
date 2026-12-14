// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"

#include "PartialForwardingTestTypes.generated.h"

class ITargetPlatform;

#if WITH_TESTS

// Forwards the cook functions to its partials through UE::CoreUObject::Partials. Engine/Private/Tests/PartialForwardingTests.cpp
// checks them. Test builds only.
UCLASS(Partial, Transient)
class UPartialForwardingTestOwner : public UObject
{
	GENERATED_BODY()

public:
#if WITH_EDITOR
	virtual void BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform) override;
	virtual bool IsCachedCookedPlatformDataLoaded(const ITargetPlatform* TargetPlatform) override;
	virtual void ClearCachedCookedPlatformData(const ITargetPlatform* TargetPlatform) override;
	virtual void ClearAllCachedCookedPlatformData() override;
	virtual void WillNeverCacheCookedPlatformDataAgain() override;
	virtual void OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext) override;
#endif
};

// Has no partials
UCLASS(Transient)
class UPartialForwardingTestNoPartials : public UObject
{
	GENERATED_BODY()
};

// Declares the cook functions inside WITH_EDITOR, so game targets compile the partial without them
UPARTIAL(UPartialForwardingTestOwner)
struct FPartialForwardingTestCookData
{
	GENERATED_BODY()

#if WITH_EDITOR
	void BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform)
	{
		Events.Add(TEXT("CookData.BeginCacheForCookedPlatformData"));
		LastTargetPlatform = TargetPlatform;
	}

	bool IsCachedCookedPlatformDataLoaded(const ITargetPlatform* TargetPlatform)
	{
		Events.Add(TEXT("CookData.IsCachedCookedPlatformDataLoaded"));
		LastTargetPlatform = TargetPlatform;
		return bLoaded;
	}

	void ClearCachedCookedPlatformData(const ITargetPlatform* TargetPlatform)
	{
		Events.Add(TEXT("CookData.ClearCachedCookedPlatformData"));
		LastTargetPlatform = TargetPlatform;
	}

	void ClearAllCachedCookedPlatformData()
	{
		Events.Add(TEXT("CookData.ClearAllCachedCookedPlatformData"));
	}

	void WillNeverCacheCookedPlatformDataAgain()
	{
		Events.Add(TEXT("CookData.WillNeverCacheCookedPlatformDataAgain"));
	}

	void OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext)
	{
		Events.Add(TEXT("CookData.OnCookEvent"));
		LastCookEvent = CookEvent;
		LastCookContext = &CookContext;
	}

	TArray<FString> Events;
	const ITargetPlatform* LastTargetPlatform = nullptr;
	UE::Cook::ECookEvent LastCookEvent = {};
	const UE::Cook::FCookEventContext* LastCookContext = nullptr;
	bool bLoaded = true;
#endif // WITH_EDITOR
};

// Only declares IsCachedCookedPlatformDataLoaded, so the other functions skip it and the owner's result is true only when both partials are loaded
UPARTIAL(UPartialForwardingTestOwner)
struct FPartialForwardingTestPollOnly
{
	GENERATED_BODY()

#if WITH_EDITOR
	bool IsCachedCookedPlatformDataLoaded(const ITargetPlatform* TargetPlatform)
	{
		++NumPolls;
		return bLoaded;
	}

	int32 NumPolls = 0;
	bool bLoaded = true;
#endif // WITH_EDITOR
};

#endif // WITH_TESTS
