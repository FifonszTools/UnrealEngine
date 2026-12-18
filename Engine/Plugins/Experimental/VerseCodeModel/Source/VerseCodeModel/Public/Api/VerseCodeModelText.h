// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModelResult.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModel;
class FVerseCodeModelScope;
class FVerseCodeModelValue;

/**
 * Verse text for the model's classes and members: exported as text, imported from text, and types read from text.
 *
 * Reached through FVerseCodeModel::Text().
 */
class FVerseCodeModelText
{
public:
	UE_NONCOPYABLE(FVerseCodeModelText);

	UE_API FString ExportClassText(const UE::Core::FVersePath& VersePath) const;

	UE_API FVerseCodeModelResult ImportClassText(const FString& Text, const UE::Core::FVersePath& VersePath);

	UE_API FString GetClassNameFromText(const FString& Text) const;

	/**
	 * The class's declaration alone, regenerated whole from the model: no module wrappers, no `using` lines, every name
	 * spelled plain for a host that embeds it where those names are in scope, such as an asset manifest's module block.
	 * A generated class is printed from the model alone, so it prints the same before the first build of a session and
	 * inside a build. A function the user's class keeps from its source is reprinted from the
	 * compiled syntax tree, so a class with one prints only while the program is available. False when no class is
	 * open at VersePath, or when a member of it cannot be printed.
	 */
	UE_API bool BuildClassDeclarationText(const UE::Core::FVersePath& VersePath, FString& OutText) const;

	/**
	 * The type Verse text spells, read as a declaration in the class at ContextVersePath reads it: `int`, `[]color`,
	 * `?mesh`, `subtype(state)`. A name resolves through that class's scope and any `using` in the text; a full
	 * Verse path needs neither. A name the program does not have gives an invalid type, and text spelling a type the
	 * model has none for, a map or a function, an unsupported one carrying the text.
	 *
	 * @return Unset for text that is not a type, or when no class is at ContextVersePath
	 */
	UE_API TOptional<FVerseCodeModelType> ParseType(const FString& Text, const UE::Core::FVersePath& ContextVersePath) const;

	/**
	 * The value Verse text spells for a member declared as Type, read as an initializer in the class at ContextVersePath
	 * reads it: `3`, `"text"`, `array{1, 2}`, `color{R := 1.0}`, `(/Verse.org/Colors:)color{R := 1.0}`. A member an
	 * instance leaves out keeps the default its type declares. The value is held by nothing: a class takes it with
	 * AddField, a field with ChangeType.
	 *
	 * @return Null, with the reason logged, for text that is not a value of Type, for a type the model makes no value
	 *         of, or when no class is at ContextVersePath
	 */
	UE_API TSharedPtr<FVerseCodeModelValue> ParseValue(const FString& Text, const FVerseCodeModelType& Type, const UE::Core::FVersePath& ContextVersePath) const;

	/**
	 * The name code in the class at ContextVersePath spells for the definition at TargetVersePath: the simple name where
	 * the class's scope reaches it by name (its own and inherited members, the enclosing modules, the file's `using`
	 * lines), otherwise the name read through the nearest definition the scope does reach, `patterns.LinearSelector`,
	 * `color_kind.Red`. Access is not checked: see FVerseCodeModelValidation::CanRead. A class no build has seen is
	 * read from its enclosing module, which does not see its file's `using` lines. A target the model holds and no build
	 * has seen (an added constant, function or class) is its simple name from inside the module or class that declares
	 * it, and from elsewhere is read through that owner, `module.name`, even where a `using` would reach the bare name.
	 *
	 * @return Unset, with the reason logged, for a target neither the program nor the model has, when no class is at
	 *         ContextVersePath, for a member of a class the context is not a subtype of, which only an instance
	 *         reaches, and for a definition no name in scope leads to, which takes a `using` first
	 */
	UE_API TOptional<FString> SpellReference(const UE::Core::FVersePath& TargetVersePath, const UE::Core::FVersePath& ContextVersePath) const;

private:
	friend class FVerseCodeModel;

	explicit FVerseCodeModelText(FVerseCodeModel& InCodeModel)
		: CodeModel(InCodeModel)
	{
	}

	/** SpellReference for a target the model holds and the compiled program lacks. */
	TOptional<FString> SpellUnbuiltReference(const UE::Core::FVersePath& TargetVersePath, const FVerseCodeModelScope& Context) const;

	FVerseCodeModel& CodeModel;
};

#undef UE_API
