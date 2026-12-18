// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/VersePath.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FDetailsPanelFieldNode;
class FVerseCodeModelValue;

/**
 * One details panel row, as a customization sees it.
 *
 * Addresses the row rather than carrying its value: ResolveValue re-reads from the code model on every
 * call, because a Verse build replaces every value object in it.
 */
class FVerseDetailsRowHandle
{
public:
	VERSECODEMODELDEBUGGER_API FVerseDetailsRowHandle(
		TSharedRef<FDetailsPanelFieldNode> InRow,
		UE::Core::FVersePath InClassVersePath,
		bool bInIsEditable);

	/** Name of the field or member this row shows. */
	VERSECODEMODELDEBUGGER_API FName GetName() const;

	/** Verse path of the class whose source an edit of this row changes: what an FVerseEditScope opens on. */
	VERSECODEMODELDEBUGGER_API const UE::Core::FVersePath& GetClassVersePath() const;

	/**
	 * This row's value now, to read from.
	 *
	 * @return The value, or null when the row no longer addresses one - which a widget delegate can see
	 *		   once a Verse build has removed the member it named, or discarded the field entirely.
	 */
	VERSECODEMODELDEBUGGER_API TSharedPtr<const FVerseCodeModelValue> ResolveValue() const;

	/**
	 * This row's value now, to write to.
	 *
	 * Separate from ResolveValue so a display path cannot edit by accident, mirroring the split the code
	 * model itself draws between GetElementValueByName and GetMutableElementValueByName.
	 *
	 * @return The value, or null on the same terms as ResolveValue.
	 */
	VERSECODEMODELDEBUGGER_API TSharedPtr<FVerseCodeModelValue> ResolveMutableValue() const;

	/** False when the class's source cannot be written, as for an engine digest. Widgets should disable. */
	VERSECODEMODELDEBUGGER_API bool IsEditable() const;

private:
	TSharedRef<FDetailsPanelFieldNode> Row;

	UE::Core::FVersePath ClassVersePath;

	bool bIsEditable;
};
