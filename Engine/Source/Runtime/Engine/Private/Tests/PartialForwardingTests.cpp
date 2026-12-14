// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/PartialForwardingTestTypes.h"

#include "Cooker/CookEvents.h"
#include "Misc/AutomationTest.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectPartials.h"

#if WITH_TESTS && WITH_EDITOR

void UPartialForwardingTestOwner::BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform)
{
	Super::BeginCacheForCookedPlatformData(TargetPlatform);
	UE::CoreUObject::Partials::BeginCacheForCookedPlatformData(*StaticClass(), *this, TargetPlatform);
}

bool UPartialForwardingTestOwner::IsCachedCookedPlatformDataLoaded(const ITargetPlatform* TargetPlatform)
{
	// Both are asked, since asking moves the caching forward
	const bool bSuperLoaded = Super::IsCachedCookedPlatformDataLoaded(TargetPlatform);
	const bool bPartialsLoaded = UE::CoreUObject::Partials::IsCachedCookedPlatformDataLoaded(*StaticClass(), *this, TargetPlatform);
	return bSuperLoaded && bPartialsLoaded;
}

void UPartialForwardingTestOwner::ClearCachedCookedPlatformData(const ITargetPlatform* TargetPlatform)
{
	Super::ClearCachedCookedPlatformData(TargetPlatform);
	UE::CoreUObject::Partials::ClearCachedCookedPlatformData(*StaticClass(), *this, TargetPlatform);
}

void UPartialForwardingTestOwner::ClearAllCachedCookedPlatformData()
{
	Super::ClearAllCachedCookedPlatformData();
	UE::CoreUObject::Partials::ClearAllCachedCookedPlatformData(*StaticClass(), *this);
}

void UPartialForwardingTestOwner::WillNeverCacheCookedPlatformDataAgain()
{
	Super::WillNeverCacheCookedPlatformDataAgain();
	UE::CoreUObject::Partials::WillNeverCacheCookedPlatformDataAgain(*StaticClass(), *this);
}

void UPartialForwardingTestOwner::OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext)
{
	Super::OnCookEvent(CookEvent, CookContext);
	UE::CoreUObject::Partials::OnCookEvent(*StaticClass(), *this, CookEvent, CookContext);
}

#endif // WITH_TESTS && WITH_EDITOR

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

/**
 * The owner forwards the cook functions to its partials through UE::CoreUObject::Partials, without naming them. Partials that don't declare
 * a function are skipped, IsCachedCookedPlatformDataLoaded asks every partial and is true only when all are, and a class without partials
 * does nothing.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPartialForwardingCookTest, "System.Engine.UHT.PartialForwarding.Cook", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FPartialForwardingCookTest::RunTest(const FString& Parameters)
{
	// Only compared, never called
	const ITargetPlatform* TargetPlatform = reinterpret_cast<const ITargetPlatform*>(this);

	UPartialForwardingTestOwner* Object = NewObject<UPartialForwardingTestOwner>();
	FPartialForwardingTestCookData& CookData = Object->GetPartial<FPartialForwardingTestCookData>();
	FPartialForwardingTestPollOnly& PollOnly = Object->GetPartial<FPartialForwardingTestPollOnly>();

	Object->BeginCacheForCookedPlatformData(TargetPlatform);
	TestTrue(TEXT("BeginCacheForCookedPlatformData"), CookData.Events == TArray<FString>{ TEXT("CookData.BeginCacheForCookedPlatformData") });
	TestTrue(TEXT("BeginCacheForCookedPlatformData gets the platform"), CookData.LastTargetPlatform == TargetPlatform);

	CookData.Events.Reset();
	CookData.LastTargetPlatform = nullptr;
	TestTrue(TEXT("Loaded when both partials are"), Object->IsCachedCookedPlatformDataLoaded(TargetPlatform));
	TestTrue(TEXT("IsCachedCookedPlatformDataLoaded"), CookData.Events == TArray<FString>{ TEXT("CookData.IsCachedCookedPlatformDataLoaded") });
	TestTrue(TEXT("IsCachedCookedPlatformDataLoaded gets the platform"), CookData.LastTargetPlatform == TargetPlatform);
	TestEqual(TEXT("The second partial is asked"), PollOnly.NumPolls, 1);

	CookData.bLoaded = false;
	TestFalse(TEXT("Not loaded when the first partial isn't"), Object->IsCachedCookedPlatformDataLoaded(TargetPlatform));
	TestEqual(TEXT("The second partial is still asked"), PollOnly.NumPolls, 2);
	CookData.bLoaded = true;
	PollOnly.bLoaded = false;
	CookData.Events.Reset();
	TestFalse(TEXT("Not loaded when the second partial isn't"), Object->IsCachedCookedPlatformDataLoaded(TargetPlatform));
	TestTrue(TEXT("The first partial is still asked"), CookData.Events == TArray<FString>{ TEXT("CookData.IsCachedCookedPlatformDataLoaded") });
	PollOnly.bLoaded = true;

	CookData.Events.Reset();
	CookData.LastTargetPlatform = nullptr;
	Object->ClearCachedCookedPlatformData(TargetPlatform);
	TestTrue(TEXT("ClearCachedCookedPlatformData"), CookData.Events == TArray<FString>{ TEXT("CookData.ClearCachedCookedPlatformData") });
	TestTrue(TEXT("ClearCachedCookedPlatformData gets the platform"), CookData.LastTargetPlatform == TargetPlatform);

	CookData.Events.Reset();
	Object->ClearAllCachedCookedPlatformData();
	Object->WillNeverCacheCookedPlatformDataAgain();
	TestTrue(TEXT("ClearAllCachedCookedPlatformData and WillNeverCacheCookedPlatformDataAgain"), CookData.Events ==
		TArray<FString>{ TEXT("CookData.ClearAllCachedCookedPlatformData"), TEXT("CookData.WillNeverCacheCookedPlatformDataAgain") });

	FObjectSaveContextData SaveContextData;
	UE::Cook::FCookEventContext CookContext(SaveContextData);
	CookData.Events.Reset();
	Object->OnCookEvent(UE::Cook::ECookEvent::PlatformCookDependencies, CookContext);
	TestTrue(TEXT("OnCookEvent"), CookData.Events == TArray<FString>{ TEXT("CookData.OnCookEvent") });
	TestTrue(TEXT("OnCookEvent gets the event"), CookData.LastCookEvent == UE::Cook::ECookEvent::PlatformCookDependencies);
	TestTrue(TEXT("OnCookEvent gets the context"), CookData.LastCookContext == &CookContext);

	// None of the other functions reached the partial that only declares IsCachedCookedPlatformDataLoaded
	TestEqual(TEXT("Only polled"), PollOnly.NumPolls, 3);

	// A class without partials: nothing is called and the result is the default
	UObject* NoPartials = NewObject<UPartialForwardingTestNoPartials>();
	TestFalse(TEXT("The class has no partials"), UPartialForwardingTestNoPartials::StaticClass()->HasPartials());
	UE::CoreUObject::Partials::BeginCacheForCookedPlatformData(*UPartialForwardingTestNoPartials::StaticClass(), *NoPartials, TargetPlatform);
	TestTrue(TEXT("Loaded without partials"), UE::CoreUObject::Partials::IsCachedCookedPlatformDataLoaded(*UPartialForwardingTestNoPartials::StaticClass(), *NoPartials, TargetPlatform));
	UE::CoreUObject::Partials::OnCookEvent(*UPartialForwardingTestNoPartials::StaticClass(), *NoPartials, UE::Cook::ECookEvent::PlatformCookDependencies, CookContext);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
