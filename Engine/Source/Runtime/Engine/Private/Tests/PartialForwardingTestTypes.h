// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/DataValidation.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"

#include "PartialForwardingTestTypes.generated.h"

class ITargetPlatform;

#if WITH_TESTS

// Forwards the cook and editor functions to its partials through UE::CoreUObject::Partials. Engine/Private/Tests/PartialForwardingTests.cpp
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
	virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	using Super::PreEditChange;
	virtual void PreEditChange(FProperty* PropertyAboutToChange) override;
	virtual void PostEditUndo() override;
	virtual void PostEditUndo(TSharedPtr<ITransactionObjectAnnotation> TransactionAnnotation) override;
	virtual EDataValidationResult IsDataValid(FDataValidationContext& Context) const override;
#endif
#if WITH_EDITORONLY_DATA
	static void AppendToClassSchema(FAppendToClassSchemaContext& Context);
	static void DeclareConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass);
#endif
};

// Overrides FPartialForwardingTestCookData with FPartialForwardingTestCookDataOverride and forwards its static AppendToClassSchema and
// DeclareConstructClasses after the base class did
UCLASS(Partial, Transient)
class UPartialForwardingTestDerivedOwner : public UPartialForwardingTestOwner
{
	GENERATED_BODY()

public:
#if WITH_EDITORONLY_DATA
	static void AppendToClassSchema(FAppendToClassSchemaContext& Context);
	static void DeclareConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass);
#endif
};

// Has no partials
UCLASS(Transient)
class UPartialForwardingTestNoPartials : public UObject
{
	GENERATED_BODY()
};

// Declares the cook and editor functions inside WITH_EDITOR and AppendToClassSchema and DeclareConstructClasses inside WITH_EDITORONLY_DATA,
// so game targets compile the partial without them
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

	void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
	{
		Events.Add(TEXT("CookData.PostEditChangeProperty"));
		LastPropertyChangedEvent = &PropertyChangedEvent;
	}

	void PreEditChange(FProperty* PropertyAboutToChange)
	{
		Events.Add(TEXT("CookData.PreEditChange"));
		LastPropertyAboutToChange = PropertyAboutToChange;
	}

	void PostEditUndo()
	{
		Events.Add(TEXT("CookData.PostEditUndo"));
	}

	EDataValidationResult IsDataValid(FDataValidationContext& Context) const
	{
		if (!bValid)
		{
			Context.AddError(FText::FromString(InvalidMessage));
			return EDataValidationResult::Invalid;
		}
		return EDataValidationResult::NotValidated;
	}

	static constexpr const TCHAR* InvalidMessage = TEXT("FPartialForwardingTestCookData is invalid");

	TArray<FString> Events;
	const ITargetPlatform* LastTargetPlatform = nullptr;
	UE::Cook::ECookEvent LastCookEvent = {};
	const UE::Cook::FCookEventContext* LastCookContext = nullptr;
	const FPropertyChangedEvent* LastPropertyChangedEvent = nullptr;
	const FProperty* LastPropertyAboutToChange = nullptr;
	bool bLoaded = true;
	bool bValid = true;
#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
	// Static like the owner's, so it can only hash data that is the same for every object of the class
	static void AppendToClassSchema(FAppendToClassSchemaContext& Context)
	{
		Context.Update(SchemaData, sizeof(SchemaData));
	}

	// Declares a class the owner's module doesn't have to name
	static void DeclareConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass)
	{
		OutConstructClasses.Add(UPartialForwardingTestNoPartials::StaticClass()->GetClassPathName());
	}

	static constexpr uint8 SchemaData[4] = { 'P', 'F', 'T', '1' };
#endif // WITH_EDITORONLY_DATA
};

// Only declares IsCachedCookedPlatformDataLoaded and IsDataValid, so the other functions skip it, the owner's result is true only when both
// partials are loaded, and its Valid is folded with the other partial's result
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

	EDataValidationResult IsDataValid(FDataValidationContext& Context) const
	{
		++NumValidations;
		return EDataValidationResult::Valid;
	}

	int32 NumPolls = 0;
	mutable int32 NumValidations = 0;
	bool bLoaded = true;
#endif // WITH_EDITOR
};

// Constructed in place of FPartialForwardingTestCookData in objects of the subclass. Its static AppendToClassSchema and DeclareConstructClasses
// are called by the subclass's forwarding, after the base class's forwarding called the ones of FPartialForwardingTestCookData
UPARTIAL(UPartialForwardingTestDerivedOwner)
struct FPartialForwardingTestCookDataOverride : public FPartialForwardingTestCookData
{
	GENERATED_BODY()

#if WITH_EDITORONLY_DATA
	static void AppendToClassSchema(FAppendToClassSchemaContext& Context)
	{
		Context.Update(OverrideSchemaData, sizeof(OverrideSchemaData));
	}

	static void DeclareConstructClasses(TArray<FTopLevelAssetPath>& OutConstructClasses, const UClass* SpecificSubclass)
	{
		OutConstructClasses.Add(UPartialForwardingTestOwner::StaticClass()->GetClassPathName());
	}

	static constexpr uint8 OverrideSchemaData[4] = { 'P', 'F', 'T', '2' };
#endif // WITH_EDITORONLY_DATA
};

#endif // WITH_TESTS
