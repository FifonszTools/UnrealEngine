// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Memory/MemoryView.h"
#include "Misc/Guid.h"

#define UE_API VERSECODEMODELSERIALIZATION_API

class FVerseCodeModelClass;
class FVerseCodeModelVerseModule;

namespace UE::VerseCodeModel::Serialization::Private
{
struct FAccess;
}

/**
 * What the saved forms of a class and of a module are made of. Never made on its own: a save is of a class or of a
 * module, and each loads only into its own kind.
 * The state is bytes any process of this version loads. A save holds no object of the class or the module: Load makes
 * every field, function, block clause and value anew.
 */
class FVerseCodeModelSavedScope
{
public:
	/** Whether both are the same state at the same path. */
	UE_API bool operator==(const FVerseCodeModelSavedScope& Other) const;

	/** The path the class or the module was saved at, which Load requires the instance to be at. */
	UE_API const UE::Core::FVersePath& GetVersePath() const;

	/**
	 * The state, for a cache to keep: the schemas name their types and members by text, and the fields, functions,
	 * block clauses and values are numbered in the order the save met them, so two classes in the same state give the
	 * same bytes.
	 */
	UE_API const TArray64<uint8>& GetBytes() const;

protected:
	FVerseCodeModelSavedScope() = default;

private:
	friend struct UE::VerseCodeModel::Serialization::Private::FAccess;

	TArray64<uint8> Bytes;

	UE::Core::FVersePath VersePath;
};

/** A class in a state it can be put back into, by this process or another. */
class FVerseCodeModelSavedClass : public FVerseCodeModelSavedScope
{
public:
	/**
	 * A saved class of the bytes another gave with GetBytes, which may come from another process. Bytes that are no
	 * save of this version give a saved class that Load refuses.
	 */
	UE_API static FVerseCodeModelSavedClass FromBytes(FMemoryView Bytes);
};

/** A module's own data members and functions, with the file of each and what its next save owes its declaration. */
class FVerseCodeModelSavedModule : public FVerseCodeModelSavedScope
{
};

namespace UE::VerseCodeModel::Serialization
{

UE_API FVerseCodeModelSavedClass Save(const FVerseCodeModelClass& Class);

/**
 * Puts Saved back into Class, an instance its code model already holds at the path the class was saved at. Never
 * creates a class: Class keeps the model it was made by, which is not part of the save.
 * Every field, function, block clause and value is made anew and what Class held is let go, so a member held from
 * before the load is no longer one of Class: look it up again.
 * False, with Class untouched, for a save of another version, of a class at another path, or of bytes that are no save.
 * Trap: an initializer held as an expression is read from its text, so what a build resolved its
 * names to is not loaded; the next build resolves them.
 */
UE_API bool Load(const FVerseCodeModelSavedClass& Saved, FVerseCodeModelClass& Class);

/** The module's own members. Its classes and submodules are not part of it: each class is saved on its own. */
UE_API FVerseCodeModelSavedModule Save(const FVerseCodeModelVerseModule& Module);

/**
 * Puts Saved back into Module, an instance its code model already holds at the path the module was saved at, as undo
 * and redo do. Never creates a module. Its members are made anew, as a class's are. False, with Module untouched, for
 * a save of a module at another path.
 */
UE_API bool Load(const FVerseCodeModelSavedModule& Saved, FVerseCodeModelVerseModule& Module);

/**
 * The version of the bytes Save writes, for the key of a cache that keeps them, the same on every platform. It changes
 * with the size of the model objects saved and with a GUID changed by hand, for a change to what is saved that keeps
 * the sizes.
 */
UE_API FGuid GetSavedFormatVersion();

} // namespace UE::VerseCodeModel::Serialization

#undef UE_API
