// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"

class FVerseCodeModelProgramReader;
class FVerseCodeModelClass;
class FVerseCodeModelScope;
class FVerseCodeModelField;
class FVerseCodeModelFunction;
class FVerseCodeModelValue;
struct FVerseCodeModelType;

namespace UE::VerseCodeModel::Private
{
class FRefusalReasons;
}

namespace UE::VerseCodeModel
{

struct FImporter
{
	static bool ImportValueText(const FString& Text, FVerseCodeModelValue& Value, Private::FRefusalReasons& OutReasons);

	static bool CanImportValueText(const FString& Text, const FVerseCodeModelValue& Value, Private::FRefusalReasons& OutReasons);

	static TWeakPtr<FVerseCodeModelField> ImportFieldVerseText(
		const FVerseCodeModelProgramReader& Reader,
		const FString& Text,
		FVerseCodeModelScope& Class,
		Private::FRefusalReasons& OutReasons);

	static bool CanImportFieldVerseText(
		const FVerseCodeModelProgramReader& Reader,
		const FString& Text,
		const FVerseCodeModelScope& Class,
		Private::FRefusalReasons& OutReasons);

	static bool ImportMembersVerseText(
		const FVerseCodeModelProgramReader& Reader,
		const FString& Text,
		FVerseCodeModelClass& Class,
		Private::FRefusalReasons& OutReasons);

	static bool CanImportMembersVerseText(
		const FVerseCodeModelProgramReader& Reader,
		const FString& Text,
		const FVerseCodeModelClass& Class,
		Private::FRefusalReasons& OutReasons);

	static TOptional<FVerseCodeModelType> ParseTypeText(
		const FVerseCodeModelProgramReader& Reader,
		const FString& Text,
		const FVerseCodeModelScope& Scope,
		Private::FRefusalReasons& OutReasons);

	static TSharedPtr<FVerseCodeModelValue> ParseValueText(
		const FVerseCodeModelProgramReader& Reader,
		const FString& Text,
		const FVerseCodeModelType& DeclaredType,
		const FVerseCodeModelScope& Scope,
		Private::FRefusalReasons& OutReasons);

	static TWeakPtr<FVerseCodeModelFunction> ImportFunctionVerseText(
		const FVerseCodeModelProgramReader& Reader,
		const FString& Text,
		FVerseCodeModelScope& Class,
		Private::FRefusalReasons& OutReasons);

	static bool CanImportFunctionVerseText(
		const FVerseCodeModelProgramReader& Reader,
		const FString& Text,
		const FVerseCodeModelScope& Class,
		Private::FRefusalReasons& OutReasons);

	static FString GetClassNameFromText(const FString& Text);

	static bool ImportClassText(
		const FVerseCodeModelProgramReader& Reader,
		const FString& Text,
		FVerseCodeModelClass& Class,
		Private::FRefusalReasons& OutReasons);
};

} // namespace UE::VerseCodeModel
