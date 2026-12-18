// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Internationalization/Text.h"
#include "Misc/Optional.h"
#include "Nodes/VerseCodeModelNode.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#define UE_API VERSECODEMODELTRANSACTIONS_API

class FVerseCodeModelClass;
class FVerseCodeModelField;
class FVerseCodeModelTransactionContext;
class FVerseCodeModelValue;
class FVerseEditScope;

/** What a value handle's read or write came to. */
enum class EVerseHandleResult : uint8
{
	Ok,
	/** The path names no value now: its class is gone, or an edit above it took it away. */
	Stale,
	/** The value is of another kind than the call reads or writes. */
	WrongKind,
	/** The model takes no write there now: see IsEditable. */
	ReadOnly,
	/** The model refused the write; the refusal says why. */
	Refused
};

UE_API const TCHAR* LexToString(EVerseHandleResult Result);

/**
 * A value of a class, addressed by its node path from the class: a field's value, an archetype member, an array element,
 * to any depth. Holds no node, so it survives a Verse build and an undo; every call resolves the path again.
 *
 * Paths are positional: a handle to element 2 names whatever is at 2 after an insertion before it. A client that keeps
 * handles to elements across its own inserts and moves takes them again from the array's handle.
 *
 * Each write is one edit scope: one undo entry and one OnModelEdited, or, inside an FVerseEditScope already open on the
 * same transactions, part of that scope's action, failing it when the write is refused. A write to a field the class
 * inherits overrides the field in the class first, so the write lands in this class and not in its supertype.
 */
class FVerseValueHandle
{
public:
	/** Names nothing; every read answers Stale. */
	FVerseValueHandle() = default;

	/** @param InPath	From a class: its RootVersePath is the class, its first step a field. */
	UE_API FVerseValueHandle(const TSharedRef<FVerseCodeModelTransactionContext>& InTransactions, FVerseCodeModelNodePath InPath);

	/** The value of the field FieldName of the class at ClassVersePath. */
	UE_API static FVerseValueHandle MakeField(const TSharedRef<FVerseCodeModelTransactionContext>& InTransactions, const UE::Core::FVersePath& ClassVersePath, FName FieldName);

	const FVerseCodeModelNodePath& GetPath() const { return Path; }

	/** Whether the path names a value now. */
	UE_API bool IsValid() const;

	/** The kind of the value named now; unset when it is Stale. */
	UE_API TOptional<EVerseCodeModelNodeKind> GetKind() const;

	/** The value as the details of a row show it; empty when it is Stale. */
	UE_API FString GetDisplayString() const;

	/**
	 * Whether a write may be tried: the value is there, the model can spell it, the model is not between builds, and its
	 * field is one a write can name. Whether the class's file may be written is left to whoever saves.
	 */
	UE_API bool IsEditable() const;

	UE_API EVerseHandleResult GetValue(bool& OutValue) const;
	UE_API EVerseHandleResult GetValue(int64& OutValue) const;
	UE_API EVerseHandleResult GetValue(double& OutValue) const;
	UE_API EVerseHandleResult GetValue(FString& OutValue) const;

	/** The definition a reference value names: an enumerator, or the class a `subtype(t)` field holds. */
	UE_API EVerseHandleResult GetValue(UE::Core::FVersePath& OutValue) const;

	/** @param OutRefusal	Why, for any result but Ok. */
	UE_API EVerseHandleResult SetValue(bool NewValue, FText* OutRefusal = nullptr) const;
	UE_API EVerseHandleResult SetValue(int64 NewValue, FText* OutRefusal = nullptr) const;
	UE_API EVerseHandleResult SetValue(double NewValue, FText* OutRefusal = nullptr) const;
	UE_API EVerseHandleResult SetValue(const FString& NewValue, FText* OutRefusal = nullptr) const;
	UE_API EVerseHandleResult SetValue(const UE::Core::FVersePath& NewValue, FText* OutRefusal = nullptr) const;

	/** Without it, a string literal would convert to bool. */
	EVerseHandleResult SetValue(const TCHAR* NewValue, FText* OutRefusal = nullptr) const { return SetValue(FString(NewValue), OutRefusal); }

	/**
	 * Whether the class sets this value itself rather than taking the one its supertype declares: the field is an
	 * override and the value differs from the overridden field's at the same path. The only default the model knows
	 * is the inherited one, so a value under a field the class declares itself never differs: its initializer is
	 * its own default.
	 */
	UE_API bool DiffersFromDefault() const;

	/**
	 * Puts the inherited value back: for the field itself, the override is cleared; for a value under it, the
	 * supertype's literal at the same path is written. Refused for a value under a field the class declares itself,
	 * which has no default but its initializer, and for a composite value under an override.
	 */
	UE_API EVerseHandleResult ResetToDefault(FText* OutRefusal = nullptr) const;

	/** The member MemberName of the archetype this handle names. Not checked until used. */
	UE_API FVerseValueHandle GetChild(FName MemberName) const;

	/** The element at Index of the array this handle names. Not checked until used. */
	UE_API FVerseValueHandle GetElement(int32 Index) const;

	/** The elements of an array or the members of an archetype; INDEX_NONE for a scalar or a Stale handle. */
	UE_API int32 GetNumElements() const;

	/** The name of the archetype member at Index, for GetChild; None for an array, a scalar, or an index out of range. */
	UE_API FName GetChildName(int32 Index) const;

	/** A default element at Index of the array, which may be the element count. */
	UE_API EVerseHandleResult InsertElement(int32 Index, FText* OutRefusal = nullptr) const;

	UE_API EVerseHandleResult AddElement(FText* OutRefusal = nullptr) const;

	UE_API EVerseHandleResult RemoveElement(int32 Index, FText* OutRefusal = nullptr) const;

	/** @param ToIndex	Where the element ends up, counted after it is taken out. */
	UE_API EVerseHandleResult MoveElement(int32 FromIndex, int32 ToIndex, FText* OutRefusal = nullptr) const;

private:
	/** The value the path names now, with the class holding it kept alive for the caller. */
	struct FResolved
	{
		TSharedPtr<const FVerseCodeModelClass> Class;

		const FVerseCodeModelValue* Value = nullptr;
	};

	FResolved Resolve() const;

	/** The value inside Scope, the field overridden first when the class only inherits it; null with Scope failed when that is refused. */
	FVerseCodeModelValue* ResolveMutable(FVerseEditScope& Scope) const;

	/** The field's value in the supertype the field overrides, at the same steps; null for a field the class declares. */
	const FVerseCodeModelValue* FindInheritedCounterpart(const FResolved& Resolved) const;

	/**
	 * Runs Write on the value inside an edit scope named Description. Write answers Ok, or another result having
	 * failed the scope with the reason; a check that finds the handle Stale, WrongKind or ReadOnly fails nothing.
	 */
	EVerseHandleResult Edit(const FText& Description, EVerseCodeModelNodeKind ExpectedKind, TFunctionRef<bool(FVerseCodeModelValue&, FVerseEditScope&)> Write, FText* OutRefusal) const;

	/** Answers Result, with Reason as the refusal when the caller asked for one. */
	static EVerseHandleResult Report(EVerseHandleResult Result, const FText& Reason, FText* OutRefusal);

	TWeakPtr<FVerseCodeModelTransactionContext> Transactions;

	FVerseCodeModelNodePath Path;
};

#undef UE_API
