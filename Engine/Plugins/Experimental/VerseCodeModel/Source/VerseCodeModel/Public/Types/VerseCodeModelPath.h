// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "VerseCodeModelPath.generated.h"

#define UE_API VERSECODEMODEL_API

/**
 * What a Verse path declares: one member per kind of compiler definition, and Unknown for a path the program does
 * not declare or the code model cannot classify.
 */
UENUM(BlueprintType)
enum class EVersePathKind : uint8
{
	Unknown = 0,
	Class,
	Interface,
	Struct,
	Data,
	Enumeration,
	Enumerator,
	Function,
	Module,
	ModuleAlias,
	TypeAlias,
	TypeVariable,
	Union,
	UnionVariant
};

/**
 * Orders Verse paths.
 *
 * FVersePath offers Compare and no operator<, so every sort of one needs a predicate - TArray::Sort
 * with no argument reaches TLess and fails to compile.
 */
struct FVersePathLess
{
	bool operator()(const UE::Core::FVersePath& Lhs, const UE::Core::FVersePath& Rhs) const
	{
		return Lhs.Compare(Rhs) < 0;
	}
};

/**
 * A Verse path built from text, or an empty one where the text is not a Verse path.
 *
 * Every path the code model holds comes through here, so text that FVersePath cannot spell drops out as
 * invalid at the point it enters the model rather than as a string that only fails later.
 */
UE_API UE::Core::FVersePath MakeVersePath(const FString& PathText);

/**
 * The path of something declared inside something else, which FVersePath has no operation for.
 *
 * @return An empty path where the parent is empty or the name is not a legal Verse identifier.
 */
UE_API UE::Core::FVersePath MakeChildVersePath(const UE::Core::FVersePath& Parent, const FString& Name);

UE_API UE::Core::FVersePath MakeChildVersePath(const UE::Core::FVersePath& Parent, FName Name);

/**
 * Literal overload.
 *
 * Without it a `const TCHAR*` reaches both of the above through a user-defined conversion and neither
 * wins, so every call with a literal name is ambiguous.
 */
UE_API UE::Core::FVersePath MakeChildVersePath(const UE::Core::FVersePath& Parent, const TCHAR* Name);

/**
 * The last step of a Verse path, which is how a declaration spells the thing it names.
 *
 * @return Empty for an empty path.
 */
UE_API FString GetVersePathLeaf(const UE::Core::FVersePath& VersePath);

/**
 * Everything but the last step: the path of whatever declares it.
 *
 * @return An empty path where there is no enclosing scope to name.
 */
UE_API UE::Core::FVersePath GetVersePathParent(const UE::Core::FVersePath& VersePath);

#undef UE_API
