// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/TVariant.h"
#include "UObject/NameTypes.h"

/** What the runtime could tell about a member's value. */
enum class EVerseRuntimeValueStatus : uint8
{
	/**
	 * The runtime has nothing for this member, or holds it as a property type this does not read, so
	 * the model falls back to its type's default.
	 */
	NoRuntime,

	/** Value holds the member's runtime value. */
	Value,

	/** The runtime holds the member behind <getter> or <setter> accessors, which are not safe to call on the default object. */
	Unreadable,
};

/** A `rational` as the runtime holds it: a fraction of two integers, which need not be reduced. */
struct FVerseRuntimeRational
{
	int64 Numerator = 0;

	int64 Denominator = 1;
};

/** A member's value as the runtime holds it. */
struct FVerseRuntimeValue
{
	EVerseRuntimeValueStatus Status = EVerseRuntimeValueStatus::NoRuntime;

	/** Set only when Status is Value. */
	TVariant<bool, int64, double, FString, FVerseRuntimeRational> Value;
};

/** One member reached through the value before it. */
struct FVerseRuntimeMemberStep
{
	FName Name;

	/** The class or struct that declares the member. Empty when the step is not a member, such as an array element. */
	UE::Core::FVersePath OwnerTypeVersePath;
};

/**
 * A member of a Verse type, named by Verse paths alone so that nothing of the compiler's is needed to find it in
 * the running program.
 */
struct FVerseRuntimeMemberPath
{
	/** The class or struct whose objects hold the member. A write reaches the instances of its subclasses too. */
	UE::Core::FVersePath TypeVersePath;

	/** The root member's declaration: its name under the type that declares it, which may be a supertype of TypeVersePath. */
	UE::Core::FVersePath MemberVersePath;

	/** Members reached through the root member's value, outermost first. */
	TArray<FVerseRuntimeMemberStep> Steps;
};

/**
 * What only the running Verse program knows about a member: the values a digest spells `external{}`, the
 * accessors a digest drops, and where a value set in the editor has to go. Read from and written to the types
 * the Verse VM generates: a class's default object for a class member, and a default-constructed instance for a
 * struct member, which runs a native struct's C++ initializers.
 */
namespace UE::VerseCodeModelVM
{
/** A member's value as the runtime holds it by default. */
VERSECODEMODELVM_API FVerseRuntimeValue GetRuntimeValue(const FVerseRuntimeMemberPath& MemberPath);

/**
 * Whether the runtime knows <getter> or <setter> accessors for the member that its declaration does not show.
 *
 * Only the BPVM records these on the class. Under the Verse VM this is false for every member, so a
 * digest-backed accessor field reads as a plain value there.
 *
 * @param MemberVersePath The member's declaration: its name under the class that declares it.
 */
VERSECODEMODELVM_API bool HasAccessors(const UE::Core::FVersePath& MemberVersePath);

/**
 * Writes a member's value into the runtime: into the class's default object, its archetypes, and every instance that
 * has not overridden it. Instances are edited the way the editor edits a property - PreEditChange, the write,
 * PostEditChange - which is what makes each refresh what it draws; they are left inheriting the new value.
 *
 * Only BPVM is supported; elsewhere nothing is written.
 *
 * No transaction is opened, so nothing reaches the undo buffer: undo belongs to a layer above, which replays old
 * values through this same call. PreEditChange does mark each edited instance's package dirty.
 *
 * @return How many objects were written.
 */
VERSECODEMODELVM_API int32 SetRuntimeValue(const FVerseRuntimeMemberPath& MemberPath, const FVerseRuntimeValue& Value);

/**
 * Drops every generated type found so far; the next read sweeps for them again. Call after each Verse build, once
 * its types are generated: until then a type the build added resolves to nothing.
 */
VERSECODEMODELVM_API void ForgetGeneratedTypes();
}
