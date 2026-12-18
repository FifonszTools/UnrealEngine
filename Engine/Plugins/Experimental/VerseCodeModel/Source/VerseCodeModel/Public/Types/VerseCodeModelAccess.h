// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "UObject/ObjectMacros.h"

#include "VerseCodeModelAccess.generated.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModelClass;
class FVerseCodeModelField;
class FVerseCodeModelFunction;
class FVerseCodeModelMember;

UENUM(BlueprintType)
enum class EVerseCodeModelAccess : uint8
{
	Public,
	/** Reachable from the enclosing module. */
	Internal,
	/** Reachable from the declaring class and its subclasses. */
	Protected,
	/** Reachable from the declaring class alone. */
	Private,
	/** Reachable from the modules the declaration names: see FVerseCodeModelAccessSpecifier. */
	Scoped,
	EpicInternal,

	/** Not a level. Anything that has to handle every level counts against this. */
	Count UMETA(Hidden)
};

UE_API const TCHAR* LexToString(EVerseCodeModelAccess Access);

/**
 * A module named as the compiler spells it. FVersePath lowercases a path's domain and the compiler does not accept it
 * lowercased, so a module path that goes back into source, as the scopes of an access level do, keeps its spelling here.
 */
struct FVerseCodeModelModulePath
{
	/** Names no module: what a container holds before Make fills it. */
	FVerseCodeModelModulePath() = default;

	/** Unset for text that is not a Verse path. */
	UE_API static TOptional<FVerseCodeModelModulePath> Make(const FString& InSpelling);

	/** Every spelling as a module path, or false with none when one of them is not a Verse path. */
	UE_API static bool MakeEach(const TArray<FString>& Spellings, TArray<FVerseCodeModelModulePath>& OutModulePaths);

	const FString& GetSpelling() const { return Spelling; }

	UE_API UE::Core::FVersePath ToVersePath() const;

	/** On the spelling: two spellings of one module are two names in source. */
	bool operator==(const FVerseCodeModelModulePath&) const = default;

private:
	FString Spelling;
};

/** An access level as a declaration spells it: a keyword, or `scoped` with the modules it names. Equal when the text would be. */
struct FVerseCodeModelAccessSpecifier
{
	/** `internal`: what a class member stating nothing reads as. */
	FVerseCodeModelAccessSpecifier() = default;

	/** A keyword level. Scoped names modules, so it is built from them; passing it here is a programming error. */
	UE_API FVerseCodeModelAccessSpecifier(EVerseCodeModelAccess KeywordLevel);

	/** `scoped` over InScopes, which name at least one module; an empty list is a programming error. */
	UE_API explicit FVerseCodeModelAccessSpecifier(TArray<FVerseCodeModelModulePath> InScopes);

	EVerseCodeModelAccess GetLevel() const { return Level; }

	/** The modules a Scoped level names; empty for every other level. */
	const TArray<FVerseCodeModelModulePath>& GetScopes() const { return Scopes; }

	UE_API FString ToText() const;

	bool operator==(const FVerseCodeModelAccessSpecifier&) const = default;

private:
	EVerseCodeModelAccess Level = EVerseCodeModelAccess::Internal;

	TArray<FVerseCodeModelModulePath> Scopes;
};

/** The access specifier of a declaration and what the source states, shared by members, classes, class constructors and the `var` of a field. */
struct FVerseCodeModelAccess
{
	const FVerseCodeModelAccessSpecifier& GetSpecifier() const { return Specifier; }

	const FVerseCodeModelAccessSpecifier& GetSourceSpecifier() const { return SourceSpecifier; }

	EVerseCodeModelAccess GetLevel() const { return Specifier.GetLevel(); }

	EVerseCodeModelAccess GetSourceLevel() const { return SourceSpecifier.GetLevel(); }

	bool IsExplicit() const { return bExplicit; }

	bool IsExplicitInSource() const { return bSourceExplicit; }

	/** The modules a Scoped level names; empty for every other level. */
	const TArray<FVerseCodeModelModulePath>& GetScopes() const { return Specifier.GetScopes(); }

	bool IsChanged() const { return !(Specifier == SourceSpecifier) || bExplicit != bSourceExplicit; }

	/**
	 * Whether an access edit may give InLevel to a declaration a source file holds, or replace it there: every level
	 * but epic_internal. Not the whole answer for a declaration: FVerseCodeModelScope::CanStateAccessLevel gives it, a
	 * generated class being no source file's.
	 */
	UE_API static bool CanRewrite(EVerseCodeModelAccess InLevel);

	FString ToText() const { return Specifier.ToText(); }

	/** What the source states, taken as both the live and the source side, so nothing reads as changed. */
	UE_API void Reset(FVerseCodeModelAccessSpecifier InSpecifier, bool bInExplicit);

private:
	friend class FVerseCodeModelClass;
	friend class FVerseCodeModelField;
	friend class FVerseCodeModelFunction;
	friend class FVerseCodeModelMember;

	void SetSpecifier(FVerseCodeModelAccessSpecifier InSpecifier) { Specifier = MoveTemp(InSpecifier); }

	void SetExplicit(bool bInExplicit) { bExplicit = bInExplicit; }

	FVerseCodeModelAccessSpecifier Specifier;

	FVerseCodeModelAccessSpecifier SourceSpecifier;

	bool bExplicit = false;

	bool bSourceExplicit = false;
};

/** The answer to an access check: allowed, refused, or allowed without a verdict because the target is not built yet. */
struct FVerseCodeModelAccessCheck
{
	bool bAllowed = false;

	/**
	 * True when the compiler could not verify the check: something it involves exists only in the model so far, such as a
	 * class AddClass made, and the next build decides.
	 */
	bool bUnverified = false;

	/**
	 * Why it is refused or unverified, empty when it is allowed outright. Where Verse access rules refuse it, says who
	 * may access the target in the compiler's own words, as its diagnostics do.
	 */
	FString Reason;
};

#undef UE_API
