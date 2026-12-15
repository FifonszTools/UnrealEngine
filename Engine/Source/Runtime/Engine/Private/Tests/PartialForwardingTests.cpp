// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/PartialForwardingTestTypes.h"

#include "Cooker/CookEvents.h"
#include "Hash/Blake3.h"
#include "Misc/AutomationTest.h"
#include "Misc/ITransactionObjectAnnotation.h"
#include "Templates/Function.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectPartials.h"
#include "UObject/UnrealType.h"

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

void UPartialForwardingTestOwner::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	UE::CoreUObject::Partials::PostEditChangeProperty(*StaticClass(), *this, PropertyChangedEvent);
}

void UPartialForwardingTestOwner::PreEditChange(FProperty* PropertyAboutToChange)
{
	Super::PreEditChange(PropertyAboutToChange);
	UE::CoreUObject::Partials::PreEditChange(*StaticClass(), *this, PropertyAboutToChange);
}

void UPartialForwardingTestOwner::PostEditUndo()
{
	Super::PostEditUndo();
	UE::CoreUObject::Partials::PostEditUndo(*StaticClass(), *this);
}

void UPartialForwardingTestOwner::PostEditUndo(TSharedPtr<ITransactionObjectAnnotation> TransactionAnnotation)
{
	// UObject's overload calls UObject::PostEditUndo(), not the override above, so this one forwards too
	Super::PostEditUndo(TransactionAnnotation);
	UE::CoreUObject::Partials::PostEditUndo(*StaticClass(), *this);
}

EDataValidationResult UPartialForwardingTestOwner::IsDataValid(FDataValidationContext& Context) const
{
	return CombineDataValidationResults(Super::IsDataValid(Context), UE::CoreUObject::Partials::IsDataValid(*StaticClass(), *this, Context));
}

#endif // WITH_TESTS && WITH_EDITOR

#if WITH_TESTS && WITH_EDITORONLY_DATA

void UPartialForwardingTestOwner::AppendToClassSchema(FAppendToClassSchemaContext& Context)
{
	Super::AppendToClassSchema(Context);
	UE::CoreUObject::Partials::AppendToClassSchema(*StaticClass(), Context);
}

void UPartialForwardingTestDerivedOwner::AppendToClassSchema(FAppendToClassSchemaContext& Context)
{
	Super::AppendToClassSchema(Context);
	UE::CoreUObject::Partials::AppendToClassSchema(*StaticClass(), Context);
}

void UPartialForwardingTestOwner::DeclareConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass)
{
	Super::DeclareConstructClasses(OutConstructClasses, SpecificSubclass);
	UE::CoreUObject::Partials::DeclareConstructClasses(*StaticClass(), OutConstructClasses, SpecificSubclass);
}

void UPartialForwardingTestDerivedOwner::DeclareConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass)
{
	Super::DeclareConstructClasses(OutConstructClasses, SpecificSubclass);
	UE::CoreUObject::Partials::DeclareConstructClasses(*StaticClass(), OutConstructClasses, SpecificSubclass);
}

#endif // WITH_TESTS && WITH_EDITORONLY_DATA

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

/**
 * The owner forwards PreEditChange, PostEditChangeProperty, PostEditUndo and its static AppendToClassSchema to its partials through
 * UE::CoreUObject::Partials. Partials that don't declare a function are skipped, and a class without partials does nothing.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPartialForwardingEditTest, "System.Engine.UHT.PartialForwarding.Edit", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FPartialForwardingEditTest::RunTest(const FString& Parameters)
{
	UPartialForwardingTestOwner* Object = NewObject<UPartialForwardingTestOwner>();
	FPartialForwardingTestCookData& CookData = Object->GetPartial<FPartialForwardingTestCookData>();
	FPartialForwardingTestPollOnly& PollOnly = Object->GetPartial<FPartialForwardingTestPollOnly>();

	FPropertyChangedEvent PropertyChangedEvent(nullptr);
	Object->PostEditChangeProperty(PropertyChangedEvent);
	TestTrue(TEXT("PostEditChangeProperty"), CookData.Events == TArray<FString>{ TEXT("CookData.PostEditChangeProperty") });
	TestTrue(TEXT("PostEditChangeProperty gets the event"), CookData.LastPropertyChangedEvent == &PropertyChangedEvent);

	// UObject's PostEditChangeChainProperty calls PostEditChangeProperty, so an edit through a property chain reaches the partials too
	FEditPropertyChain PropertyChain;
	FPropertyChangedChainEvent PropertyChangedChainEvent(PropertyChain, PropertyChangedEvent);
	CookData.Events.Reset();
	Object->PostEditChangeChainProperty(PropertyChangedChainEvent);
	TestTrue(TEXT("PostEditChangeChainProperty"), CookData.Events == TArray<FString>{ TEXT("CookData.PostEditChangeProperty") });

	// Any property: UObject's PreEditChange only reads its flags
	FProperty* PropertyAboutToChange = TBaseStructure<FVector>::Get()->FindPropertyByName(TEXT("X"));
	TestNotNull(TEXT("The property exists"), PropertyAboutToChange);
	CookData.Events.Reset();
	Object->PreEditChange(PropertyAboutToChange);
	// UObject's PostEditUndo calls PostEditChangeProperty, which the owner forwards too, before the owner forwards PostEditUndo
	Object->PostEditUndo();
	TestTrue(TEXT("PreEditChange and PostEditUndo"), CookData.Events ==
		TArray<FString>{ TEXT("CookData.PreEditChange"), TEXT("CookData.PostEditChangeProperty"), TEXT("CookData.PostEditUndo") });
	TestTrue(TEXT("PreEditChange gets the property"), CookData.LastPropertyAboutToChange == PropertyAboutToChange);

	// The overload taking a transaction annotation reaches the partials only because the owner forwards from it too
	CookData.Events.Reset();
	Object->PostEditUndo(TSharedPtr<ITransactionObjectAnnotation>());
	TestTrue(TEXT("PostEditUndo with an annotation"), CookData.Events ==
		TArray<FString>{ TEXT("CookData.PostEditChangeProperty"), TEXT("CookData.PostEditUndo") });

	TestEqual(TEXT("Not reached the partial that doesn't declare them"), PollOnly.NumPolls, 0);

	// The owner's schema is UObject's with the partial's data appended: the partial without AppendToClassSchema adds nothing
	auto HashClassSchema = [](TFunctionRef<void(FAppendToClassSchemaContext&)> Append)
	{
		FBlake3 Hasher;
		FAppendToClassSchemaContext Context(&Hasher);
		Append(Context);
		return Hasher.Finalize();
	};
	const FBlake3Hash OwnerHash = HashClassSchema([](FAppendToClassSchemaContext& Context) { UPartialForwardingTestOwner::StaticClass()->CallAppendToClassSchema(Context); });
	const FBlake3Hash ExpectedHash = HashClassSchema([](FAppendToClassSchemaContext& Context)
	{
		UObject::AppendToClassSchema(Context);
		Context.Update(FPartialForwardingTestCookData::SchemaData, sizeof(FPartialForwardingTestCookData::SchemaData));
	});
	const FBlake3Hash ObjectHash = HashClassSchema([](FAppendToClassSchemaContext& Context) { UObject::AppendToClassSchema(Context); });
	TestTrue(TEXT("AppendToClassSchema appends the partial's data"), OwnerHash == ExpectedHash);
	TestTrue(TEXT("The partial's data changes the schema"), OwnerHash != ObjectHash);

	// The subclass's schema has the overridden partial's data, appended by the base class's forwarding, then the overriding partial's
	const FBlake3Hash DerivedHash = HashClassSchema([](FAppendToClassSchemaContext& Context) { UPartialForwardingTestDerivedOwner::StaticClass()->CallAppendToClassSchema(Context); });
	const FBlake3Hash ExpectedDerivedHash = HashClassSchema([](FAppendToClassSchemaContext& Context)
	{
		UObject::AppendToClassSchema(Context);
		Context.Update(FPartialForwardingTestCookData::SchemaData, sizeof(FPartialForwardingTestCookData::SchemaData));
		Context.Update(FPartialForwardingTestCookDataOverride::OverrideSchemaData, sizeof(FPartialForwardingTestCookDataOverride::OverrideSchemaData));
	});
	TestTrue(TEXT("AppendToClassSchema of the subclass appends the overriding partial's data after the overridden one's"), DerivedHash == ExpectedDerivedHash);

	// The base class's forwarding doesn't reach the overriding partial
	const FBlake3Hash BaseForwardingHash = HashClassSchema([](FAppendToClassSchemaContext& Context) { UE::CoreUObject::Partials::AppendToClassSchema(*UPartialForwardingTestOwner::StaticClass(), Context); });
	const FBlake3Hash BasePartialOnlyHash = HashClassSchema([](FAppendToClassSchemaContext& Context)
	{
		Context.Update(FPartialForwardingTestCookData::SchemaData, sizeof(FPartialForwardingTestCookData::SchemaData));
	});
	TestTrue(TEXT("The base class's forwarding appends only its own partial's data"), BaseForwardingHash == BasePartialOnlyHash);

	// A class without partials: nothing is called
	UObject* NoPartials = NewObject<UPartialForwardingTestNoPartials>();
	UE::CoreUObject::Partials::PostEditChangeProperty(*UPartialForwardingTestNoPartials::StaticClass(), *NoPartials, PropertyChangedEvent);
	UE::CoreUObject::Partials::PreEditChange(*UPartialForwardingTestNoPartials::StaticClass(), *NoPartials, PropertyAboutToChange);
	UE::CoreUObject::Partials::PostEditUndo(*UPartialForwardingTestNoPartials::StaticClass(), *NoPartials);
	const FBlake3Hash NoPartialsHash = HashClassSchema([](FAppendToClassSchemaContext& Context) { UE::CoreUObject::Partials::AppendToClassSchema(*UPartialForwardingTestNoPartials::StaticClass(), Context); });
	const FBlake3Hash EmptyHash = HashClassSchema([](FAppendToClassSchemaContext&) {});
	TestTrue(TEXT("AppendToClassSchema without partials appends nothing"), NoPartialsHash == EmptyHash);
	return true;
}

/**
 * The owner forwards IsDataValid to its partials through UE::CoreUObject::Partials and folds their results with its own. Every partial
 * that declares it is asked, and a class without partials leaves the result NotValidated.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPartialForwardingIsDataValidTest, "System.Engine.UHT.PartialForwarding.IsDataValid", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FPartialForwardingIsDataValidTest::RunTest(const FString& Parameters)
{
	UPartialForwardingTestOwner* Object = NewObject<UPartialForwardingTestOwner>();
	FPartialForwardingTestCookData& CookData = Object->GetPartial<FPartialForwardingTestCookData>();
	const FPartialForwardingTestPollOnly& PollOnly = Object->GetPartial<FPartialForwardingTestPollOnly>();

	{
		FDataValidationContext Context;
		TestEqual(TEXT("Valid when one partial is valid and the others didn't validate"), Object->IsDataValid(Context), EDataValidationResult::Valid);
		TestEqual(TEXT("No errors"), Context.GetNumErrors(), 0u);
		TestEqual(TEXT("The partial is asked"), PollOnly.NumValidations, 1);
	}

	CookData.bValid = false;
	{
		FDataValidationContext Context;
		TestEqual(TEXT("Invalid when a partial is invalid"), Object->IsDataValid(Context), EDataValidationResult::Invalid);
		TestEqual(TEXT("The partial's error is in the context"), Context.GetNumErrors(), 1u);
		TestTrue(TEXT("The partial's message"), Context.GetIssues().Num() == 1 && Context.GetIssues()[0].Message.ToString() == FPartialForwardingTestCookData::InvalidMessage);
		TestEqual(TEXT("The other partial is still asked"), PollOnly.NumValidations, 2);
	}

	// The subclass's overriding partial inherits IsDataValid and is called in place of the partial it overrides
	UPartialForwardingTestDerivedOwner* DerivedObject = NewObject<UPartialForwardingTestDerivedOwner>();
	DerivedObject->GetPartial<FPartialForwardingTestCookData>().bValid = false;
	{
		FDataValidationContext Context;
		TestEqual(TEXT("The overriding partial is asked"), DerivedObject->IsDataValid(Context), EDataValidationResult::Invalid);
		TestEqual(TEXT("The overriding partial's error is in the context"), Context.GetNumErrors(), 1u);
	}

	// A class without partials: nothing is called
	UObject* NoPartials = NewObject<UPartialForwardingTestNoPartials>();
	{
		FDataValidationContext Context;
		TestEqual(TEXT("NotValidated without partials"), UE::CoreUObject::Partials::IsDataValid(*UPartialForwardingTestNoPartials::StaticClass(), *NoPartials, Context), EDataValidationResult::NotValidated);
	}
	return true;
}

/**
 * The owner forwards its static DeclareConstructClasses to its partials, so a partial can declare the classes it constructs without the
 * owner's module naming them. The subclass's forwarding adds the overriding partial's classes after the overridden one's.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FPartialForwardingDeclareConstructClassesTest, "System.Engine.UHT.PartialForwarding.DeclareConstructClasses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FPartialForwardingDeclareConstructClassesTest::RunTest(const FString& Parameters)
{
	const FTopLevelAssetPath CookDataClass = UPartialForwardingTestNoPartials::StaticClass()->GetClassPathName();
	const FTopLevelAssetPath OverrideClass = UPartialForwardingTestOwner::StaticClass()->GetClassPathName();

	TArray<FTopLevelAssetPath> OwnerClasses;
	UPartialForwardingTestOwner::StaticClass()->CallDeclareConstructClasses(OwnerClasses);
	TestTrue(TEXT("The owner declares its partial's class"), OwnerClasses == TArray<FTopLevelAssetPath>{ CookDataClass });

	TArray<FTopLevelAssetPath> DerivedClasses;
	UPartialForwardingTestDerivedOwner::StaticClass()->CallDeclareConstructClasses(DerivedClasses);
	TestTrue(TEXT("The subclass declares the overriding partial's class after the overridden one's"), DerivedClasses == TArray<FTopLevelAssetPath>{ CookDataClass, OverrideClass });

	TArray<FTopLevelAssetPath> BaseForwardingClasses;
	UE::CoreUObject::Partials::DeclareConstructClasses(*UPartialForwardingTestDerivedOwner::StaticClass(), BaseForwardingClasses, UPartialForwardingTestDerivedOwner::StaticClass());
	TestTrue(TEXT("The subclass's forwarding declares only the overriding partial's class"), BaseForwardingClasses == TArray<FTopLevelAssetPath>{ OverrideClass });

	TArray<FTopLevelAssetPath> NoPartialsClasses;
	UE::CoreUObject::Partials::DeclareConstructClasses(*UPartialForwardingTestNoPartials::StaticClass(), NoPartialsClasses, UPartialForwardingTestNoPartials::StaticClass());
	TestTrue(TEXT("A class without partials declares nothing"), NoPartialsClasses.IsEmpty());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
