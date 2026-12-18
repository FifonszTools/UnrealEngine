// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Misc/Optional.h"

namespace UE::VerseMembersWidgets
{

/** One picker choice, as the model's option lists spell it. */
struct FVerseClassMemberOption
{
	FString Label;
	FString Value;
	/** Why a disabled option cannot be chosen, or what an enabled one means. */
	FString ToolTip;
	bool bIsEnabled = true;

	bool operator==(const FVerseClassMemberOption& Other) const = default;
};

/** One argument of the field's @editable_* attribute, which the edit pane lists under Editor Presentation. */
struct FVerseClassMemberEditorSetting
{
	FString Name;
	/** The argument's @doc in Editable.native.verse. */
	FString ToolTip;
	/** "option" for a ?t (false when unset), "message" for a message (its text), else the argument's own type: "float", "int" or "logic". */
	FString Kind;
	/** As the source spells it, or the argument's default when the attribute does not write it. */
	FString ValueText;

	bool operator==(const FVerseClassMemberEditorSetting& Other) const = default;
};

/** How a number value is edited: as @editable_slider's slider or @editable_number's spin box, within their arguments. */
struct FVerseNumberPresentation
{
	enum class EStyle : uint8 { Text, Number, Slider };

	EStyle Style = EStyle::Text;
	TOptional<double> MinValue;
	TOptional<double> MaxValue;
	/** The bounds as whole numbers when written as such: a double cannot hold every int past 2^53. */
	TOptional<int64> IntMinValue;
	TOptional<int64> IntMaxValue;
	TOptional<double> Delta;
	TOptional<double> Exponent;
};

/** The text inside `option{...}`, trimmed; unset for any other text. */
VERSEMEMBERSWIDGETS_API TOptional<FString> UnwrapOption(const FString& Text);

/** Whether trimmed Text is wholly a number, as Python's int() (bWhole) or float() reads it; LexTryParseString accepts a prefix. */
VERSEMEMBERSWIDGETS_API bool IsNumberText(const FString& Text, bool bWhole);

} // namespace UE::VerseMembersWidgets
