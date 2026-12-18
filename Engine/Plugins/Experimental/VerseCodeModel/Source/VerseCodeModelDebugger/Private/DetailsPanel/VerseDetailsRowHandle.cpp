// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseDetailsRowHandle.h"

#include "DetailsPanel/DetailsPanelNode.h"

FVerseDetailsRowHandle::FVerseDetailsRowHandle(
	TSharedRef<FDetailsPanelFieldNode> InRow,
	UE::Core::FVersePath InClassVersePath,
	bool bInIsEditable)
	: Row(MoveTemp(InRow))
	, ClassVersePath(MoveTemp(InClassVersePath))
	, bIsEditable(bInIsEditable)
{
}

FName FVerseDetailsRowHandle::GetName() const
{
	return Row->GetName();
}

const UE::Core::FVersePath& FVerseDetailsRowHandle::GetClassVersePath() const
{
	return ClassVersePath;
}

TSharedPtr<const FVerseCodeModelValue> FVerseDetailsRowHandle::ResolveValue() const
{
	return Row->ResolveValue();
}

TSharedPtr<FVerseCodeModelValue> FVerseDetailsRowHandle::ResolveMutableValue() const
{
	// Const on the handle, not on the row: the handle is an address and is not itself changed by an edit.
	return Row->ResolveMutableValue();
}

bool FVerseDetailsRowHandle::IsEditable() const
{
	return bIsEditable;
}
