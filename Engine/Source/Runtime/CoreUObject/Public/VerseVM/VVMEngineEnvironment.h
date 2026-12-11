// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/StringFwd.h"
#include "Serialization/StructuredArchive.h"
#include "VerseVM/VVMPersistence.h"
#include "VerseVM/VVMVerseClass.h"

class FString;
class UPackage;
class UStruct;
class UEnum;
struct FTopLevelAssetPath;

class FOutputDevice;
namespace UE::Verse
{
struct FRuntimeType;
}

namespace uLang
{
class CTypeBase;
class CScope;
struct SBuildParams;
} // namespace uLang

namespace Verse
{
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
struct FAllocationContext;
struct VClass;
struct VPackage;
struct VTupleType;
class CSymbolToResult;
#endif

// This interface must be implemented if Verse needs to create UObject instances.
class IEngineEnvironment
{
public:
	virtual TSharedRef<IVersePersistence> GetPersistence() = 0;

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	virtual bool FitsInPlayerMap(VValue Value) = 0;

	virtual bool IsValidWeakMapKey(VValue Value) = 0;

	// Return the FRuntimeType representing the given VValue for FDynamicallyTypedValue storage, or nullptr if unsupported.
	AUTORTFM_DISABLE virtual UE::Verse::FRuntimeType* GetRuntimeTypeForVValue(FAllocationContext Context, VValue Value) = 0;
#endif

	virtual void ArchiveType(FStructuredArchive::FSlot Slot, UE::Verse::FRuntimeType*& Type) = 0;
	virtual UE::Verse::FRuntimeType* ImportRuntimeTypeFromText(const TCHAR*& InputCursor, FOutputDevice* ErrorText) = 0;
	virtual void ExportRuntimeTypeToText(FString& OutputString, UE::Verse::FRuntimeType& Type) = 0;

#if WITH_VERSE_BPVM
	virtual void TryBindVniType(UField* Type) = 0;

	// Called by UVerseClass::PostLoad for a class loaded from a package (a cooked _Verse package in a game), once its
	// functions have been post-loaded and bound. Lets the environment do to a loaded class what its class generator does
	// to the classes it links, so a loaded class behaves like a generated one.
	virtual void PostLoadVerseClass(UVerseClass* Class) {}
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	// Create a property
	AUTORTFM_DISABLE virtual FProperty* CreateProperty(FAllocationContext Context, UPackage* Package, UStruct* Struct, FUtf8StringView PropertyName, FUtf8StringView CRCPropertyName, VValue Type, bool bIsNative, bool bIsInstanced) = 0;
	AUTORTFM_DISABLE virtual FProperty* CreateLegacyProperty(FAllocationContext Context, FVRestValueProperty* Property) = 0;

	// Validate property information during code generation
	AUTORTFM_DISABLE virtual bool ValidateProperty(FAllocationContext Context, const FName& Name, VType* Type, const FProperty* ExistingProperty, bool bIsNative, bool bIsInstanced) = 0;

	// Bind a native structure
	virtual void TryBindVniType(VPackage* Scope, UStruct* Struct) = 0;

	// Bind a native module
	virtual void TryBindVniModule(VPackage* Scope, const FTopLevelAssetPath& Path) = 0;

	// Create a new UPackage with the given package name
	virtual UPackage* CreateUPackage(FAllocationContext Context, const TCHAR* PackageName) = 0;
#endif // WITH_VERSE_VM
};
} // namespace Verse
