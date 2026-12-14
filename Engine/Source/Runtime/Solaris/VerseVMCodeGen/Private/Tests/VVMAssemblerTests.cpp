// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AutoRTFM/Defines.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/ScopeExit.h"
#include "UObject/Class.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "VVMAssembler.h"

namespace UE::VerseVMCodeGen::Private::Tests
{
static UClass* NewTransientClass(UClass* SuperClass, const TCHAR* BaseName)
{
	UPackage* Package = GetTransientPackage();
	UClass* Class = NewObject<UClass>(Package, MakeUniqueObjectName(Package, UClass::StaticClass(), FName(BaseName)), RF_Transient);
	Class->SetSuperStruct(SuperClass);
	Class->Bind();
	Class->StaticLink(true);
	return Class;
}
} // namespace UE::VerseVMCodeGen::Private::Tests

// VerseVMCodeGen can default to AUTORTFM_DISABLE, but the test class's accessor overrides must match the AUTORTFM_ENABLE
// virtuals of FAutomationTestBase. RunTest keeps the AUTORTFM_DISABLE_IF the macro gives it.
#if UE_AUTORTFM_ENABLED
#pragma clang attribute AutoRTFM_Enable.push (AUTORTFM_ENABLE, apply_to = record)
#endif
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVerseExcludedDefaultSubobjectIsNotArchetypeTest, "System.Core.Cooker.Verse.ExcludedDefaultSubobjectIsNotArchetype", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
#if UE_AUTORTFM_ENABLED
#pragma clang attribute AutoRTFM_Enable.pop
#endif
bool FVerseExcludedDefaultSubobjectIsNotArchetypeTest::RunTest(const FString& Parameters)
{
	using namespace UE::VerseVMCodeGen::Private::Tests;

	// New classes give each default object fresh unique-name counters, so an unnamed subobject of a given class gets the
	// same <Class>_N name under either default object on every run.
	UClass* BaseClass = NewTransientClass(UObject::StaticClass(), TEXT("VerseExcludedSubobjectTestBase"));
	UClass* DerivedClass = NewTransientClass(BaseClass, TEXT("VerseExcludedSubobjectTestDerived"));
	UClass* PayloadClass = NewTransientClass(UObject::StaticClass(), TEXT("VerseExcludedSubobjectTestPayload"));
	UObject* BaseDefaultObject = BaseClass->GetDefaultObject();
	UObject* DerivedDefaultObject = DerivedClass->GetDefaultObject();
	UObject* PayloadDefaultObject = PayloadClass->GetDefaultObject();

	TArray<UObject*> CreatedObjects = { BaseClass, DerivedClass, PayloadClass };
	ON_SCOPE_EXIT
	{
		for (UObject* Object : CreatedObjects)
		{
			if (Object)
			{
				Object->MarkAsGarbage();
			}
		}
	};

	if (!TestNotNull(TEXT("The base class has a default object"), BaseDefaultObject)
		|| !TestNotNull(TEXT("The derived class has a default object"), DerivedDefaultObject)
		|| !TestNotNull(TEXT("The payload class has a default object"), PayloadDefaultObject))
	{
		return true;
	}
	CreatedObjects.Append({ BaseDefaultObject, DerivedDefaultObject, PayloadDefaultObject });
	if (!TestTrue(TEXT("The derived default object's archetype is the base default object"), DerivedDefaultObject->GetArchetype() == BaseDefaultObject))
	{
		return true;
	}

	// Stands in for a default subobject that a Verse class default initializer replaced.
	const FName ExcludedName(TEXT("ReplacedDefault"));
	UObject* Excluded = NewObject<UObject>(BaseDefaultObject, PayloadClass, ExcludedName, RF_Public);
	if (!TestNotNull(TEXT("The excluded subobject was created"), Excluded))
	{
		return true;
	}
	CreatedObjects.Add(Excluded);
	Excluded->SetFlags(RF_Transient);
	Verse::RenameExcludedDefaultSubobject(Excluded);

	TestTrue(TEXT("The excluded subobject keeps its outer"), Excluded->GetOuter() == BaseDefaultObject);
	TestNull(TEXT("The excluded subobject's original name is free under its outer"), StaticFindObjectFast(PayloadClass, BaseDefaultObject, ExcludedName));

	// Stands in for an unnamed instance subobject of a derived class, such as a blueprint component's subobject.
	UObject* Instance = NewObject<UObject>(DerivedDefaultObject, PayloadClass, NAME_None);
	if (!TestNotNull(TEXT("The derived instance subobject was created"), Instance))
	{
		return true;
	}
	CreatedObjects.Add(Instance);
	UObject* Archetype = Instance->GetArchetype();
	if (!TestNotNull(*FString::Printf(TEXT("%s has an archetype"), *Instance->GetPathName()), Archetype))
	{
		return true;
	}
	if (Archetype != PayloadDefaultObject)
	{
		AddError(FString::Printf(TEXT("The archetype of %s is %s%s, expected the class default object %s. The excluded subobject is %s."),
			*Instance->GetPathName(),
			*Archetype->GetPathName(),
			Archetype->HasAnyFlags(RF_Transient) ? TEXT(" (transient)") : TEXT(""),
			*PayloadDefaultObject->GetPathName(),
			*Excluded->GetPathName()));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
