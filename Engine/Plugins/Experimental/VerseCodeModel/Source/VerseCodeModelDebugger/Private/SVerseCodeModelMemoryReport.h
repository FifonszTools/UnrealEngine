// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Input/Reply.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FVerseCodeModel;
class SBox;
class SWidget;

/**
 * Collapsible report of the memory of the Verse code models, side by side: the editor's, and the one the Verse text
 * editor keeps over what its local compiler compiled. For each: entries and size per cache, then the reader's and the
 * overall total. A snapshot taken on Refresh, and only while expanded.
 */
class SVerseCodeModelMemoryReport : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseCodeModelMemoryReport) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	/** Measures the code models again. Does nothing while collapsed; expanding measures. */
	void Refresh();

private:
	TSharedRef<SWidget> MakeReport() const;

	/** Which source project a table's Project group shows. Two models' compilers can share one, so only one table lists it. */
	enum class EProjectSource : uint8
	{
		/** The one the model's compiler keeps for local compiles. */
		OfCompiler,

		/** The copy the model's program was compiled from. */
		OfProgram,
	};

	TSharedRef<SWidget> MakeCodeModelTable(const FVerseCodeModel& CodeModel, EProjectSource ProjectSource) const;

	FReply OnRefreshClicked();

	void OnExpansionChanged(bool bInIsExpanded);

	TSharedPtr<SBox> ReportBox;

	bool bIsExpanded = false;
};
