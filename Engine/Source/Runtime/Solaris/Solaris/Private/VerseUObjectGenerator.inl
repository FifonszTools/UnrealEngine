// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM

#include "VerseUObjectGenerator.h"
#include "SolarisRuntime.h"
#include "SolBuildDiagnostic.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseEnum.h"
#include "VerseVM/VVMVerseStruct.h"
#include "ULangUEUtils.h"
#include "uLang/Diagnostics/Diagnostics.h"
#include "uLang/SourceProject/UploadedAtFNVersion.h"

namespace Verse
{

template<typename ClassType, typename BindingDataType, typename InitFuncType>
ClassType* FUObjectGenerator::CreateUObject(BindingDataType& BindingData, UPackage* Package, const TCHAR* Name, InitFuncType&& InitFunc)
{
	static constexpr bool bIsEnum = std::is_same_v<ClassType, UVerseEnum>;

	// Create the new type
	ClassType* NewType = NewObject<ClassType>(Package, Name, bIsEnum ? RF_Public : RF_Public | RF_BeingRegenerated);

	// Save the type pointer to the binding object
	BindingData.UEObject = NewType;

	// Add to the object generator so it is bound and linked
	AddBindAndLinkTask(NewType, Verse::MakeDiagnosticLocus(BindingData.DefinitionAstNode));

	// Invoke the initialization method to at least do a partial initialization
	InitFunc(NewType);

	// Register the new type with the runtime
	AddNewType(NewType);
	return NewType;
}

template<typename ClassType, typename BindingDataType, typename InitFuncType>
ClassType* FUObjectGenerator::CreateUObjectAlternateName(BindingDataType& BindingData, UPackage* Package, const TCHAR* Name, InitFuncType&& InitFunc)
{
	const FName NewFName = MakeUniqueObjectName(Package, StaticClass<ClassType>(), Name);
	FString NewName = NewFName.ToString();
	return CreateUObject<ClassType>(BindingData, Package, *NewName, MoveTemp(InitFunc));
}

template<typename ClassType, typename BindingDataType, typename InitFuncType>
ClassType* FUObjectGenerator::FindOrCreateUObject(BindingDataType& BindingData, UPackage* Package, const TCHAR* Name, const char* ErrorTypeName, InitFuncType&& InitFunc)
{
	static constexpr bool bIsClass = std::is_same_v<ClassType, UVerseClass>;
	static constexpr bool bIsEnum = std::is_same_v<ClassType, UVerseEnum>;
	static constexpr bool bIsStruct = std::is_same_v<ClassType, UVerseStruct>;
	static_assert(bIsClass || bIsEnum || bIsStruct);

	if (Package == GetTransientPackage())
	{
		UE_LOGF(LogVerseUObjectGenerator, Warning, "The Verse type '%ls' is being created in the transient package", Name);
	}

	// Find an instance with the given name
	UObject* Existing = FindObject<UObject>(Package, Name);

	// Check to see if the type is correct
	ClassType* TypedExisting = Cast<ClassType>(Existing);

	// If we are compiling a unit that is external, verify it exists and is of the right type
	if (bCurrentCompilationUnitIsExternal)
	{

		// Must always exists
		if (Existing == nullptr)
		{
			Diagnostics->AppendGlitch(
				{
					uLang::EDiagnostic::ErrAssembler_UnresolvedLinking,
					uLang::CUTF8String("Cannot find %s in %s: `%s`.", *FULangConversionUtils::TCharToULangStr(Name), *FULangConversionUtils::FStringToULangStr(Package->GetFullName()), ErrorTypeName)
				},
				{ BindingData.DefinitionAstNode });
			return nullptr; // always return null for external compilation units
		}

		// If it is of the wrong type, then we have a problem
		if (TypedExisting == nullptr)
		{
			Diagnostics->AppendGlitch(
				{
					uLang::EDiagnostic::ErrAssembler_UnresolvedLinking,
					uLang::CUTF8String("Found existing type '%s' in %s but it isn't a %s.", *FULangConversionUtils::TCharToULangStr(Name), *FULangConversionUtils::FStringToULangStr(Package->GetFullName()), ErrorTypeName)
				},
				{ BindingData.DefinitionAstNode });
			return nullptr; // always return null for external compilation units
		}

		// Should be good to use
		BindingData.UEObject = TypedExisting;
		return TypedExisting;
	}

	// If we have an existing type with the given name
	if (Existing != nullptr)
	{

		// If we found something and it has already been created this cycle, then this is a huge problem
		if (VerseFN::UploadedAtFNVersion::EnforceUECaseInsensitiveNames(UploadedAtFNVersion) && IsGeneratingType(Existing))
		{
			Diagnostics->AppendGlitch(
				{
					uLang::EDiagnostic::ErrAssembler_UnresolvedLinking,
					uLang::CUTF8String("Found existing type '%s' that is already being created this compile. Please rename the %s to be case insensitive unique.",
						*FULangConversionUtils::TCharToULangStr(Name), ErrorTypeName)
				},
				{ BindingData.DefinitionAstNode });
			return CreateUObjectAlternateName<ClassType>(BindingData, Package, Name, MoveTemp(InitFunc));
		}

		// If we are doing an enumeration
		if constexpr (bIsEnum)
		{
			// Since we reuse the same memory for enumerations, we must verify that if we found an existing type, it is the correct type
			if (TypedExisting == nullptr)
			{
				Diagnostics->AppendGlitch(
					{
						uLang::EDiagnostic::ErrAssembler_UnresolvedLinking,
						uLang::CUTF8String("Found existing type '%s' that needs to be reused but it isn't a %s.",
							*FULangConversionUtils::TCharToULangStr(Name), ErrorTypeName)
					},
					{ BindingData.DefinitionAstNode });
				return CreateUObjectAlternateName<ClassType>(BindingData, Package, Name, MoveTemp(InitFunc));
			}
		}

		// If this is a UHT tuple, then change the binding data and return this type
		if constexpr (bIsStruct)
		{
			if (TypedExisting->IsUHTNative() && TypedExisting->IsTuple())
			{
				BindingData.ImportType = ESolarisImportType::UHT;
				BindingData.UEObject = TypedExisting;
				return TypedExisting;
			}
		}

		// For classes and structures, we rename any existing value
		if constexpr (!bIsEnum)
		{
			RenameStaleType(Existing);
		}
	}

	// Create the new instance
	ClassType* NewType = CreateUObject<ClassType>(BindingData, Package, Name, MoveTemp(InitFunc));

	// If we need to handle re-instancing
	if constexpr (bIsClass)
	{
		if (TargetRuntime)
		{
#if WITH_EDITORONLY_DATA
			// In editor / non-cooked builds allow finding dead classes that still have active instances.
			// This may happen if someone renames a class that has an instance in a level and then decides to
			// undo the rename and recompile again. In this scenario the user may expect the dead class to be reinstantiated again.
			if (Existing == nullptr)
			{
				Existing = TypedExisting = TargetRuntime->FindActiveDeadClass(NewType->GetPathName());
			}
#endif // WITH_EDITORONLY_DATA
		}

		// FORT-656997: A circular reference leaves some UVerseClass types unbound and thus in a bad state such that they can't be reinstanced.
		//  This eventually crashes as we attempt to recreate the non-existent CDO with a non-existent ClassConstructor.
		if (TypedExisting)//&& TypedExisting->GetDefaultObject(false) && TypedExisting->ClassConstructor)
		{
			SetExistingObject(NewType, TypedExisting);
		}
	}

	return NewType;
}

} // namespace Verse

#endif // WITH_VERSE_COMPILER && WITH_VERSE_BPVM
