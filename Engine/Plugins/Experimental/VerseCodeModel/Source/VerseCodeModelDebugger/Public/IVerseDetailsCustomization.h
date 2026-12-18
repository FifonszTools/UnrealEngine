// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"
#include "Templates/SharedPointer.h"

class FVerseDetailsRowHandle;
class SWidget;

/**
 * Replaces the widget the details panel would build for a Verse value.
 *
 * Registered against a type's Verse path through IVerseCodeModelDebuggerModule, so a row whose value
 * instantiates that type is drawn by this instead of by the panel's per-kind widget.
 */
class IVerseDetailsCustomization : public TSharedFromThis<IVerseDetailsCustomization>
{
public:
	virtual ~IVerseDetailsCustomization() = default;

	/**
	 * Builds the widget for one row.
	 *
	 * Read and write through the handle every time, including from the returned widget's own delegates.
	 * A Verse build replaces every value object, so a widget holding one edits something nothing reads.
	 */
	virtual TSharedRef<SWidget> MakeValueWidget(const FVerseDetailsRowHandle& Row) = 0;
};

/** Makes a customization instance. A delegate rather than a class: a customization is not a UObject. */
DECLARE_DELEGATE_RetVal(TSharedRef<IVerseDetailsCustomization>, FOnGetVerseDetailsCustomization);
