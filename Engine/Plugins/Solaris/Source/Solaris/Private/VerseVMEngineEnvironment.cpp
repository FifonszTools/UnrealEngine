// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseVMEngineEnvironment.h"
#if !WITH_VERSE_BPVM || defined(__INTELLISENSE__)
#include "Containers/StringConv.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticScope.h"
#include "ULangUEUtils.h"
#include "UObject/Package.h"
#include "VerseVM/Inline/VVMShapeInline.h"
#include "VerseVM/VVMClass.h"
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMPackage.h"
#include "VerseVM/VVMPackageName.h"
#include "VersePersistentVarWeakMapKey.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseStruct.h"
#include "VerseVM/VVMTupleType.h"
#include "VersePropertyGenerator.h"
#include "VVMCodeGenerator.h"
#endif
#include "VerseRuntimeType.h"

#include "VerseVM/VVMPersistence.h"
#include "VerseVM/VVMSession.h"
#include "ISolarisModule.h"
#include "SolarisRuntime.h"
#include "SolarisLogging.h"
#include "SolarisCoreDelegates.h"
#include "VerseVM/VVMVerse.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseVMEnvironment, Log, All);

FVerseVMEngineEnvironment::FVerseVMEngineEnvironment()
{
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	FitsInPlayerMapPredicate = GetPersistence()->GetPersistablePredicate();
#endif
	using namespace Verse;
	Verse::VerseVM::SetEngineEnvironment(this);
}

FVerseVMEngineEnvironment::~FVerseVMEngineEnvironment()
{
	using namespace Verse;
	Verse::VerseVM::SetEngineEnvironment(nullptr);
}

void FVerseVMEngineEnvironment::ArchiveType(FStructuredArchive::FSlot Slot, UE::Verse::FRuntimeType*& Type)
{
	Slot << Type;
}

UE::Verse::FRuntimeType* FVerseVMEngineEnvironment::ImportRuntimeTypeFromText(const TCHAR*& InputCursor, FOutputDevice* ErrorText)
{
	return UE::Verse::ImportRuntimeTypeFromText(InputCursor, ErrorText);
}

void FVerseVMEngineEnvironment::ExportRuntimeTypeToText(FString& OutputString, UE::Verse::FRuntimeType& Type)
{
	return UE::Verse::ExportRuntimeTypeToText(OutputString, Type);
}

TSharedRef<Verse::IVersePersistence> FVerseVMEngineEnvironment::GetPersistence()
{
	return ISolarisModule::Get().GetPersistence();
}

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
bool FVerseVMEngineEnvironment::FitsInPlayerMap(Verse::VValue Value) 
{
	return FitsInPlayerMapPredicate(Value);
}
	
bool FVerseVMEngineEnvironment::IsValidWeakMapKey(Verse::VValue Value)
{
	UObject* Obj = Value.ExtractUObject();
	IVersePersistentVarWeakMapKey* Key = Cast<IVersePersistentVarWeakMapKey>(Obj);
	return Key && Key->IsValidWeakMapKey();
}
#endif

#if WITH_VERSE_BPVM
void FVerseVMEngineEnvironment::TryBindVniType(UField* Type)
{
	const TSharedRef<ISolarisRuntime>& Runtime = ISolarisModule::Get().GetRuntime();
	if (!IVerseNativeModule::Get().TryBindVniType(Runtime, Type))
	{
		UE_LOGF(LogVerseVMEnvironment, Error, "Failed to bind Verse struct: %ls", *Type->GetPathName());
	}
}

void FVerseVMEngineEnvironment::PostLoadVerseClass(UVerseClass* Class)
{
	// A class loaded from a cooked _Verse package never goes through FUObjectGenerator::Link, which is where generated
	// classes get the BPVerse dialect entry thunks. VCLASS_BPVerseDialect is serialized with SolClassFlags, so the
	// same data-driven decision applies here; a no-op for any other class.
	if (!Verse::FBPVerseRuntimeDelegates::InstallEntryThunks.ExecuteIfBound(Class))
	{
		ensureMsgf(!Class->IsBPVerseDialect(), TEXT("FBPVerseRuntimeDelegates::InstallEntryThunks is not bound, so `%s` gets no BPVerse entry thunk."), *Class->GetPathName());
	}
}
#endif
#if !WITH_VERSE_BPVM || defined(__INTELLISENSE__)
FProperty* FVerseVMEngineEnvironment::CreateProperty(Verse::FAllocationContext Context, UPackage* Package, UStruct* Struct, FUtf8StringView PropertyName, FUtf8StringView CRCPropertyName, Verse::VValue Type, bool bIsNative, bool bIsInstanced)
{
	uLang::CUTF8StringView Name = FULangConversionUtils::FUtf8StringViewToULangStringView(PropertyName);
	uLang::CUTF8StringView CRCName = FULangConversionUtils::FUtf8StringViewToULangStringView(CRCPropertyName);
	return Verse::FPropertyGenerator(Context, Package, bIsInstanced).GenerateProperty(Name, CRCName, Type, CPF_None, Struct, bIsNative);
}

FProperty* FVerseVMEngineEnvironment::CreateLegacyProperty(Verse::FAllocationContext Context, FVRestValueProperty* Property)
{
	UPackage* Package = Property->GetOwnerStruct()->GetPackage();
	const bool bIsInstanced = Property->HasAnyPropertyFlags(CPF_InstancedReference);
	return Verse::FPropertyGenerator(Context, Package, bIsInstanced).GenerateLegacyProperty(Property);
}

bool FVerseVMEngineEnvironment::ValidateProperty(Verse::FAllocationContext Context, const FName& Name, Verse::VType* Type, const FProperty* ExistingProperty, bool bIsNative, bool bIsInstanced)
{
	return Verse::FPropertyGenerator(Context, nullptr, bIsInstanced).ValidateProperty(Name, Type, ExistingProperty, bIsNative);
}

void FVerseVMEngineEnvironment::TryBindVniType(Verse::VPackage* Scope, UStruct* Struct)
{
	if (!IVerseNativeModule::Get().TryBindVniType(*Scope, Struct))
	{
		UE_LOGF(LogVerseVMEnvironment, Error, "Failed to bind script class: %ls", *Struct->GetPathName());
	}
}

void FVerseVMEngineEnvironment::TryBindVniModule(Verse::VPackage* Scope, const FTopLevelAssetPath& Path)
{
	if (!IVerseNativeModule::Get().TryBindVniModule(*Scope, Path))
	{
		UE_LOGF(LogVerseVMEnvironment, Error, "Failed to bind script module: %ls", *Path.ToString());
	}
}

UPackage* FVerseVMEngineEnvironment::CreateUPackage(Verse::FAllocationContext Context, const TCHAR* PackageName)
{
	// NOTE: The existing engine code will return an existing package if it already exists.
	const TSharedRef<ISolarisRuntime>& Runtime = ISolarisModule::Get().GetRuntime();
	return Runtime->CreateUClassPackage(PackageName);
}

UE::Verse::FRuntimeType* FVerseVMEngineEnvironment::GetRuntimeTypeForVValue(Verse::FAllocationContext Context, Verse::VValue Value)
{
	return UE::Verse::GetRuntimeTypeForVValue(Context, Value);
}

#endif
