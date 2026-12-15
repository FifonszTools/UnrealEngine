// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "Async/Async.h"
#include "AutoRTFM.h"
#include "Graph/MovieGraphMultiValueContainer.h"
#include "Graph/MovieGraphValueContainer.h"
#include "HAL/PlatformProcess.h"
#include "Misc/AutomationTest.h"
#include "StructUtils/PropertyBag.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieGraphValueContainerDefaultPropertyIdTest, "MovieRenderPipeline.Graph.ValueContainer.DefaultPropertyIdIsFixed",
	(EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter));

bool FMovieGraphValueContainerDefaultPropertyIdTest::RunTest(const FString& Parameters)
{
	// The bag is private to the containers, so it is read through reflection rather than by widening their API.
	const FObjectProperty* MultiValueProperty = FindFProperty<FObjectProperty>(UMovieGraphValueContainer::StaticClass(), TEXT("MultiValueContainer"));
	const FStructProperty* ValuesProperty = FindFProperty<FStructProperty>(UMovieGraphMultiValueContainer::StaticClass(), TEXT("Values"));
	if (!TestTrue(TEXT("Container bag properties exist"), MultiValueProperty && ValuesProperty))
	{
		return false;
	}

	const FGuid ExpectedId = FGuid::NewDeterministicGuid(TEXTVIEW("UMovieGraphValueContainer|Value"));
	check(MultiValueProperty);
	check(ValuesProperty);
	for (int32 Index = 0; Index < 2; ++Index)
	{
		UMovieGraphValueContainer* Container = NewObject<UMovieGraphValueContainer>(GetTransientPackage());
		const UObject* MultiValueContainer = MultiValueProperty->GetObjectPropertyValue_InContainer(Container);
		const FInstancedPropertyBag* Values = MultiValueContainer ? ValuesProperty->ContainerPtrToValuePtr<FInstancedPropertyBag>(MultiValueContainer) : nullptr;
		if (TestNotNull(TEXT("Container has its value bag"), Values))
		{
			check(Values);
			if (TestEqual(TEXT("Bag has one property"), Values->GetNumPropertiesInBag(), 1))
			{
				const FPropertyBagPropertyDesc* Desc = Values->FindPropertyDescByName(Container->GetPropertyName());
				TestTrue(TEXT("Default property has the fixed ID in every container"), Desc && Desc->ID == ExpectedId);
			}
		}
		Container->MarkAsGarbage();
	}
	return true;
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMovieGraphValueTypeNotificationTest, "VirtualProduction.MovieGraph.ValueTypeNotifications", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter);
bool FMovieGraphValueTypeNotificationTest::RunTest(const FString& Parameters)
{
	UMovieGraphValueContainer* Value = NewObject<UMovieGraphValueContainer>();
	bool bContainerNotified = false;
	bool bOwnerNotified = false;
	const FDelegateHandle Handle = FCoreUObjectDelegates::OnObjectPropertyChanged.AddLambda(
		[Value, &bContainerNotified, &bOwnerNotified] AUTORTFM_ENABLE (UObject* Object, FPropertyChangedEvent&)
		{
			if (Object == Value)
			{
				bOwnerNotified = true;
			}
			else if (Object && Object->GetOuter() == Value)
			{
				bContainerNotified = true;
			}
		});

	// Async runs inline on platforms without multithreading.
	if (FPlatformProcess::SupportsMultithreading())
	{
		Async(EAsyncExecution::Thread, [Value]()
		{
			Value->InitializeValueType(EMovieGraphValueType::String);
		}).Wait();

		TestEqual(TEXT("The type is initialized off the game thread"), Value->GetValueType(), EMovieGraphValueType::String);
		TestFalse(TEXT("Initialization skips the container notification"), bContainerNotified);
		TestFalse(TEXT("Initialization skips the owner notification"), bOwnerNotified);
	}

	Value->InitializeValueType(EMovieGraphValueType::Int32);
	TestFalse(TEXT("Game thread initialization skips the container notification"), bContainerNotified);
	TestFalse(TEXT("Game thread initialization skips the owner notification"), bOwnerNotified);

	Value->SetValueType(EMovieGraphValueType::Bool);
	FCoreUObjectDelegates::OnObjectPropertyChanged.Remove(Handle);
	TestTrue(TEXT("A game thread edit notifies the container"), bContainerNotified);
	TestTrue(TEXT("A game thread edit notifies the owner"), bOwnerNotified);
	return true;
}
#endif // WITH_EDITOR

#endif // WITH_DEV_AUTOMATION_TESTS
