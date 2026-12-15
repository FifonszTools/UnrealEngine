// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePropertyStateTracking.h"

#if WITH_EDITORONLY_DATA
#include "UObject/Class.h"
#include "UObject/OverrideEventHelper.h"
#include "UObject/PropertyStateTracking.h"
#include "UObject/PropertyVisitor.h"
#include "UObject/UnrealType.h"
#include "UObject/Package.h"
#endif


namespace verse
{
#if WITH_EDITORONLY_DATA
const FProperty* GetOwnerPropertyInternal(TNotNull<const UObject*> Owner, TNotNull<const void*> Field)
{
	TNotNull<const UClass*> OwnerClass = Owner->GetClass();

	uintptr_t FieldPtr = (uintptr_t)NotNullGet(Field);
	uintptr_t OwnerPtr = (uintptr_t)NotNullGet(Owner);
	uintptr_t PropOffsetPtr = FieldPtr - OwnerPtr;

	if (ensureMsgf((FieldPtr >= OwnerPtr) && (FieldPtr < (uintptr_t)((char*)OwnerPtr + OwnerClass->GetStructureSize())), TEXT("Verse property does not belong to owner")))
	{
		int32 PropertyOffset = IntCastChecked<int32, uintptr_t>(PropOffsetPtr);

		if (const FProperty* Property = OwnerClass->FindPropertyByOffset(PropertyOffset))
		{
			// This check will be false during re-instancing for 'dead' Verse types. 
			// Skip tracking on those cases.
			if (!OwnerClass->HasAnyClassFlags(CLASS_NewerVersionExists))
			{
				return Property;
			}
		}
	}
	return nullptr;
}

thread_local int GIsAutomaticPropertyEventSuspended = 0;
FScopeSuspendAutomaticPropertyEvents::FScopeSuspendAutomaticPropertyEvents()
{
	++GIsAutomaticPropertyEventSuspended;
}

FScopeSuspendAutomaticPropertyEvents::~FScopeSuspendAutomaticPropertyEvents()
{
	--GIsAutomaticPropertyEventSuspended;
	checkf(GIsAutomaticPropertyEventSuspended >= 0, TEXT("This should never go below zero"));
}

static bool IsInPiePackage(UObject* Object)
{
	return Object->GetPackage()->HasAnyPackageFlags(PKG_PlayInEditor);;
}

void SetPropertyValuePreInitializeInternal(UObject* Owner, const void* Field)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(SetPropertyValuePreInitializeInternal);

	if (LIKELY(IsValid(Owner) && Field != nullptr))
	{
		if (!IsInPiePackage(Owner))
		{
			if (const FProperty* Property = GetOwnerPropertyInternal(Owner, Field))
			{
				// Transient values are never saved, so changing one is never an override
				if (GIsAutomaticPropertyEventSuspended == 0 && !Property->HasAnyPropertyFlags(CPF_Transient))
				{
					UE::SendPreOverridePropertyEvent(Owner, FPropertyVisitorPath(FPropertyVisitorInfo(Property)));
				}
			}
		}
	}
}

void SetPropertyValueInitializedInternal(UObject* Owner, const void* Field)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(SetPropertyValueInitializedInternal);

	if (LIKELY(IsValid(Owner) && Field != nullptr))
	{
		if (!IsInPiePackage(Owner))
		{
			if (const FProperty* Property = GetOwnerPropertyInternal(Owner, Field))
			{
				if (GIsAutomaticPropertyEventSuspended == 0 && !Property->HasAnyPropertyFlags(CPF_Transient))
				{
					UE::SendPostOverridePropertyEvent(Owner, FPropertyVisitorPath(FPropertyVisitorInfo(Property)));
				}

				UE::FInitializedPropertyValueState(Owner->GetClass(), (void*)Owner).Set(Property);
			}
		}
	}
}
#endif // WITH_EDITORONLY_DATA

} // namespace verse