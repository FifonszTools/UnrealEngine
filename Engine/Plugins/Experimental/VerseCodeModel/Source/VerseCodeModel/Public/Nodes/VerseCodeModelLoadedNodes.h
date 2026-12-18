// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "HAL/Platform.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/SharedPointer.h"
#include "Types/VerseCodeModelType.h"
#include "UObject/NameTypes.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModelBlockClause;
class FVerseCodeModelClass;
class FVerseCodeModelField;
class FVerseCodeModelFunction;
class FVerseCodeModelScope;

/**
 * The members of a class or of a module as they were saved, for a loader that puts a saved one back
 * (UE::VerseCodeModel::Serialization::Load): a save holds no object. Each is made of what a member of its kind is
 * constructed with and has Owner as its parent; the loader then adds it to Owner's list and loads the rest of its state.
 * Trap: not a way to declare a member. Nothing is checked and Owner's lists are not changed;
 * FVerseCodeModelClass::AddField and the like declare one.
 */
namespace UE::VerseCodeModel::LoadedNodes
{
	UE_API TSharedRef<FVerseCodeModelField> MakeField(
		const FVerseCodeModelScope& Owner,
		FName Name,
		UE::Core::FVersePath VersePath,
		TSharedRef<FVerseCodeModelValue> Value);

	UE_API TSharedRef<FVerseCodeModelFunction> MakeFunction(const FVerseCodeModelScope& Owner, FName Name, UE::Core::FVersePath VersePath);

	UE_API TSharedRef<FVerseCodeModelBlockClause> MakeBlockClause(const FVerseCodeModelClass& Owner, FString BodyText, int32 SourceIndex);

	// The four values that hold other values, each in a state it was saved in: the constructor FVerseCodeModelValue::Make
	// reaches takes every child for one the source spells, which a value edited before it was saved does not hold to.
	// Trap: nothing is checked, and an invalid DeclaredType is kept as it is.

	UE_API TSharedRef<FVerseCodeModelArchetypeValue> MakeArchetypeValue(
		FVerseCodeModelType InstantiatedType,
		TArray<FVerseCodeModelArchetypeValue::FChild> Children,
		bool bCanInstantiate,
		FVerseCodeModelType DeclaredType);

	UE_API TSharedRef<FVerseCodeModelArrayValue> MakeArrayValue(
		TArray<FVerseCodeModelArrayValue::FElement> Elements,
		FVerseCodeModelDefaultValue DefaultElement,
		int32 SourceElementNum,
		FVerseCodeModelType DeclaredType);

	UE_API TSharedRef<FVerseCodeModelOptionValue> MakeOptionValue(
		TSharedPtr<FVerseCodeModelValue> Held,
		FVerseCodeModelDefaultValue DefaultValue,
		bool bHeldSinceConstruction,
		FVerseCodeModelType DeclaredType);

	UE_API TSharedRef<FVerseCodeModelMapValue> MakeMapValue(
		TArray<FVerseCodeModelMapValue::FEntry> Entries,
		FVerseCodeModelDefaultValue DefaultEntry,
		int32 SourceEntryNum,
		FVerseCodeModelType DeclaredType);
}

#undef UE_API
