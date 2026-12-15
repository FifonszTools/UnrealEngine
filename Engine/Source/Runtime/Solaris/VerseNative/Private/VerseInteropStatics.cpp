// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseInteropStatics.h"
#include "VerseInteropTypes.h"
#include "UObject/LinkerLoad.h"
#include "UObject/ObjectInstancingGraph.h"
#include "Containers/StringConv.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMPackageName.h"

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
#include "VerseVM/VVMNativeProcedure.h"
#endif

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
Verse::VValue _Verse_Private___::FInteropUtils::FindDefinition(FUtf8StringView VersePackageName, FUtf8StringView DecoratedDefinitionName)
{
	check(Verse::GlobalProgram);
	Verse::VPackage* Package = Verse::GlobalProgram->LookupPackage(VersePackageName);
	check(Package);
	return Package->LookupDefinition(DecoratedDefinitionName);
}
#endif

void _Verse_Private___::FInteropUtils::BindDataProperty(const UStruct* Struct, const char* InVersePropertyName, const char* InCrcVersePropertyName, const int32 NativeOffset)
{
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	// Module data member binding is not yet implemented.
	if (!Struct) { return; }
#endif

	FString VersePropertyName = FString(StringCast<TCHAR>(InVersePropertyName));
	FString CrcVersePropertyName = FString(StringCast<TCHAR>(InCrcVersePropertyName));
	const FName UEPropertyName = Verse::Names::VersePropToUEFName(VersePropertyName, CrcVersePropertyName);

	FProperty* Property = Struct->FindPropertyByName(UEPropertyName);
	if (ensureAlwaysMsgf(Property, TEXT("Missing the generated property: `%s`"), *VersePropertyName))
	{
		// Offsets are from the start of the object, which sits after any partial memory of a class (negative PropertiesStartOffset)
		const UClass* Class = Cast<UClass>(Struct);
		const int32 ObjectSize = Struct->GetPropertiesSize() + (Class ? Class->GetPropertiesStartOffset() : 0);
		checkf(NativeOffset + Property->GetSize() <= ObjectSize, TEXT("Property %s::%s has native offset %d and size %d that overflows the object's allocated size (%d)!"),
			*Struct->GetName(), *VersePropertyName, NativeOffset, Property->GetSize(), ObjectSize);

		UEProperty_Private::FProperty_DoNotUse::Unsafe_AlterOffset(*Property, NativeOffset);
	}
}

void _Verse_Private___::FInteropUtils::AddPropertyToSubobjectExclusionList(FObjectInstancingGraph* InstancingGraph, const UStruct* Struct, const TCHAR* VersePropertyName, const TCHAR* CrcVersePropertyName)
{
	const FName UEPropertyName = Verse::Names::VersePropToUEFName(VersePropertyName, CrcVersePropertyName);
	FProperty* Property = Struct->FindPropertyByName(UEPropertyName);
	if (ensureAlwaysMsgf(Property, TEXT("Missing the generated property: `%s`"), VersePropertyName))
	{
		InstancingGraph->AddPropertyToSubobjectExclusionList(Property);
	}
}

TSet<FTopLevelAssetPath>& _Verse_Private___::FInteropUtils::GetDeferredCppStructOps()
{
	static TSet<FTopLevelAssetPath> DeferredCppStructOps;
	return DeferredCppStructOps;
}
