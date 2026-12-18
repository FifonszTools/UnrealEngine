// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Logging/LogMacros.h"
#include "UObject/NameTypes.h"
#include "VerseRuntimeValue.h"

class FProperty;
class UStruct;
class UVerseClass;

DECLARE_LOG_CATEGORY_EXTERN(LogVerseCodeModelVM, Log, All);

namespace UE::VerseCodeModelVM::Private
{

/** The last step of a path: the name of the member or type it ends in. */
FString GetLeafName(const UE::Core::FVersePath& Path);

const UStruct* FindGeneratedType(const UE::Core::FVersePath& Path);

const UVerseClass* FindVerseClass(const UE::Core::FVersePath& Path);

UE::Core::FVersePath GetParentPath(const UE::Core::FVersePath& Path);

/** How a UE property or accessor name relates to the Verse member being looked for. */
enum class EMemberNameMatch : uint8
{
	None,

	/** The member's plain name: what a member a class declares compiles to. */
	Plain,

	/** The member's name qualified by the type that declares it: what a member an interface declares compiles to. */
	Declared,
};

/**
 * A class-declared member keeps its Verse name, or a CRC-prefixed form of it that CoreUObject strips back off. An
 * interface-declared member is the encoded "(/Scope:)Name" instead, which is how two interfaces can each declare one,
 * and only a scope equal to the declaring type is a match. Case-sensitive, as Verse is and FName is not.
 */
EMemberNameMatch MatchVerseMemberName(FName UEName, const FString& MemberText, const UE::Core::FVersePath& DeclaringType);

/**
 * The property a member compiles to. A match on the declaring type wins over one on the plain name: a class can declare
 * a member and inherit an interface's of the same name, and only the declaring type tells which one is meant.
 */
const FProperty* FindPropertyByVerseName(const UStruct& Type, FName MemberName, const UE::Core::FVersePath& DeclaringType);

FName GetMemberName(const FVerseRuntimeMemberPath& MemberPath, int32 Index);

UE::Core::FVersePath GetDeclaringType(const FVerseRuntimeMemberPath& MemberPath, int32 Index);

int32 GetMemberNum(const FVerseRuntimeMemberPath& MemberPath);

/**
 * Implemented once per Verse VM, in VerseRuntimeValue_BPVM.cpp or VerseRuntimeValue_NewVM.cpp.
 *
 * Whether the member is read and written through accessors, so has no property holding its value.
 */
bool HasClassAccessors(const UVerseClass& Class, FName MemberName, const UE::Core::FVersePath& DeclaringType);

} // namespace UE::VerseCodeModelVM::Private
