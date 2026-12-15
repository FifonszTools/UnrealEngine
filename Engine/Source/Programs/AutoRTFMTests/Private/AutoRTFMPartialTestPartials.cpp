// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AutoRTFMPartialTestPartials.h"
#include "AutoRTFM.h"

FAutoRTFMPartialTestState* FAutoRTFMTestPartial::State = nullptr;

FAutoRTFMTestPartial::FAutoRTFMTestPartial()
{
	if (State == nullptr) // CDO construction is outside the measured lifetime.
	{
		return;
	}

	FAutoRTFMPartialTestState* const Counts = State;
	Data = FString::ChrN(256, TEXT('P'));
	if (Counts->bAbortInConstructor)
	{
		AutoRTFM::AbortTransaction();
	}
	if (Counts->bRetryInConstructor && !Counts->bRetried)
	{
		AutoRTFM::OnRetry([Counts] AUTORTFM_ENABLE { Counts->bRetried = true; });
		AutoRTFM::CascadingRetryTransaction();
	}
	AutoRTFM::Open([Counts] { ++Counts->Completed; });
}

void FAutoRTFMTestPartial::CreateDefaultSubobjects(const FObjectInitializer& ObjectInitializer)
{
	// The CDO has the subobject too, so instances find their archetype for it
	Subobject = ObjectInitializer.CreateDefaultSubobject<UAutoRTFMPartialTestSubobject>(&GetOwner(), TEXT("PartialSubobject"));
	if (State == nullptr)
	{
		return;
	}

	FAutoRTFMPartialTestState* const Counts = State;
	UAutoRTFMPartialTestSubobject* const Created = Subobject;
	AutoRTFM::Open([Counts, Created]
	{
		++Counts->SubobjectsCreated;
		Counts->LastSubobject = Created;
	});
	if (Counts->bAbortInCreateDefaultSubobjects)
	{
		AutoRTFM::AbortTransaction();
	}
}

void FAutoRTFMTestPartial::BeginDestroy()
{
	if (State != nullptr)
	{
		AutoRTFM::Open([this] { ++State->BeginDestroys; });
	}
}

FAutoRTFMTestPartial::~FAutoRTFMTestPartial()
{
	if (State != nullptr)
	{
		AutoRTFM::Open([this] { ++State->Destructors; });
	}
}
