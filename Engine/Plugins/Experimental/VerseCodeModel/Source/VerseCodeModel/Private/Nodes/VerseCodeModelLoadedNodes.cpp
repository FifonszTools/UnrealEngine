// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Nodes/VerseCodeModelLoadedNodes.h"

#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelScope.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Templates/UnrealTemplate.h"

namespace UE::VerseCodeModel::LoadedNodes
{
	TSharedRef<FVerseCodeModelField> MakeField(
		const FVerseCodeModelScope& Owner,
		FName Name,
		UE::Core::FVersePath VersePath,
		TSharedRef<FVerseCodeModelValue> Value)
	{
		const TSharedRef<FVerseCodeModelField> Field = FModelBuilder::MakeField(Name, MoveTemp(VersePath), MoveTemp(Value));
		FModelBuilder::SetMemberOwner(Field.Get(), &Owner);
		return Field;
	}

	TSharedRef<FVerseCodeModelFunction> MakeFunction(const FVerseCodeModelScope& Owner, FName Name, UE::Core::FVersePath VersePath)
	{
		const TSharedRef<FVerseCodeModelFunction> Function = FModelBuilder::MakeFunction(Name, MoveTemp(VersePath));
		FModelBuilder::SetMemberOwner(Function.Get(), &Owner);
		return Function;
	}

	TSharedRef<FVerseCodeModelBlockClause> MakeBlockClause(const FVerseCodeModelClass& Owner, FString BodyText, int32 SourceIndex)
	{
		const TSharedRef<FVerseCodeModelBlockClause> BlockClause = FModelBuilder::MakeBlockClause(MoveTemp(BodyText), SourceIndex);
		FModelBuilder::SetBlockClauseOwner(BlockClause.Get(), &Owner);
		return BlockClause;
	}

	TSharedRef<FVerseCodeModelArchetypeValue> MakeArchetypeValue(
		FVerseCodeModelType InstantiatedType,
		TArray<FVerseCodeModelArchetypeValue::FChild> Children,
		bool bCanInstantiate,
		FVerseCodeModelType DeclaredType)
	{
		return FModelBuilder::MakeLoadedArchetypeValue(MoveTemp(InstantiatedType), MoveTemp(Children), bCanInstantiate, MoveTemp(DeclaredType));
	}

	TSharedRef<FVerseCodeModelArrayValue> MakeArrayValue(
		TArray<FVerseCodeModelArrayValue::FElement> Elements,
		FVerseCodeModelDefaultValue DefaultElement,
		int32 SourceElementNum,
		FVerseCodeModelType DeclaredType)
	{
		return FModelBuilder::MakeLoadedArrayValue(MoveTemp(Elements), MoveTemp(DefaultElement), SourceElementNum, MoveTemp(DeclaredType));
	}

	TSharedRef<FVerseCodeModelOptionValue> MakeOptionValue(
		TSharedPtr<FVerseCodeModelValue> Held,
		FVerseCodeModelDefaultValue DefaultValue,
		bool bHeldSinceConstruction,
		FVerseCodeModelType DeclaredType)
	{
		return FModelBuilder::MakeLoadedOptionValue(MoveTemp(Held), MoveTemp(DefaultValue), bHeldSinceConstruction, MoveTemp(DeclaredType));
	}

	TSharedRef<FVerseCodeModelMapValue> MakeMapValue(
		TArray<FVerseCodeModelMapValue::FEntry> Entries,
		FVerseCodeModelDefaultValue DefaultEntry,
		int32 SourceEntryNum,
		FVerseCodeModelType DeclaredType)
	{
		return FModelBuilder::MakeLoadedMapValue(MoveTemp(Entries), MoveTemp(DefaultEntry), SourceEntryNum, MoveTemp(DeclaredType));
	}
}
