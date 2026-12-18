// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "Layout/Visibility.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FVerseSourceDocument;
class SVerseCodeEditor;

/**
 * What the Code tab draws: the code editor over a Verse source document, under a line with the file's name, a mark
 * while the document holds text the file does not, and Save. Without a document it shows a text that cannot be typed
 * in, and no Save.
 */
class SVerseClassCodeView : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseClassCodeView) {}
		/** Null shows PreviewText. */
		SLATE_ARGUMENT(TSharedPtr<FVerseSourceDocument>, Document)
		SLATE_ARGUMENT(FString, PreviewText)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	const TSharedPtr<SVerseCodeEditor>& GetCodeEditor() const
	{
		return CodeEditor;
	}

	/** Writes the document's text to its file; false without a document or when the file could not be written. */
	bool Save();

private:
	FText GetTitleText() const;
	EVisibility GetNoticeVisibility() const;
	EVisibility GetSaveVisibility() const;
	FReply OnSaveClicked();

	TSharedPtr<SVerseCodeEditor> CodeEditor;

	TSharedPtr<FVerseSourceDocument> Document;
};
