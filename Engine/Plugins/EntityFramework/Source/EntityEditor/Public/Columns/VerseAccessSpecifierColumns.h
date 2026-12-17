// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/CommonTypes.h"
#include "DataStorage/Handles.h"
#include "IVerseAccessSpecifierProvider.h"

#include "VerseAccessSpecifierColumns.generated.h"

/**
 * Whether Verse access specifiers are enforced in editor workflows, derived from the Verse.EnforceAccessSpecifierVisibility CVar
 * and the open Verse project's language version. The entity editor publishes it as scope data on the TEDS root scope, and it applies
 * editor-wide: no other scope should set it, since callers check it against different scopes and would disagree. Readers that cache
 * access results watch its GetScopeDataVersion to know when to refresh.
 */
USTRUCT(meta = (DisplayName = "Verse access specifier enforcement", Hidden))
struct FVerseAccessSpecifierEnforcementColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	UPROPERTY()
	bool bEnforced = false;
};

/** Which Verse path an access preview shows content as seen from. */
UENUM()
enum class EVerseAccessPreviewMode : uint8
{
	None UMETA(DisplayName = "Default",
		ToolTip = "You see any content that is accessible to the content's current Verse path when you are in that content's scope."),
	Public UMETA(DisplayName = "Public", ToolTip = "You see any content that has an access specifier of public."),
	Scoped UMETA(DisplayName = "Scoped",
		ToolTip = "You see any content that is accessible to the specified Verse path even though you are not in that content's scope."),
};

/** How an access preview shows content the previewed path can't see. */
UENUM()
enum class EVerseAccessPreviewVisualization : uint8
{
	Mark UMETA(DisplayName = "Labeled",
		ToolTip = "Labels content that is inaccessible as if you are viewing the content from the specified scope."),
	Preview UMETA(DisplayName = "Hidden", ToolTip = "Hides content as if you are viewing the content from the specified scope."),
};

/**
 * An editor's access preview setting. Published as scope data on the editor's scope row, so every panel under that scope uses it.
 */
USTRUCT(meta = (DisplayName = "Verse access preview", Hidden))
struct FVerseAccessPreviewColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	/** Which Verse path content is shown as seen from. */
	UPROPERTY(EditAnywhere, Category = "Preview", meta = (DisplayName = "Preview Access"))
	EVerseAccessPreviewMode Mode = EVerseAccessPreviewMode::None;

	/** The Verse module or domain the Scoped mode checks content from. Kept while another mode is chosen. */
	UPROPERTY(EditAnywhere, Category = "Preview",
		meta = (DisplayName = "Scoped Verse Path", EditCondition = "Mode == EVerseAccessPreviewMode::Scoped"))
	FTedsRowHandle ScopedVerseRow;

	/** How content the Verse path can't see is shown. */
	UPROPERTY(EditAnywhere, Category = "Preview",
		meta = (DisplayName = "Preview Visualization", EditCondition = "Mode != EVerseAccessPreviewMode::None"))
	EVerseAccessPreviewVisualization Visualization = EVerseAccessPreviewVisualization::Mark;

	/** The Verse path row content is checked from, set to match Mode when published. Empty while not previewing. */
	UPROPERTY()
	FTedsRowHandle PreviewVerseRow;

	/** Whether content is checked from PreviewVerseRow rather than its own editing scope */
	bool IsPreviewActive() const
	{
		return PreviewVerseRow != FTedsRowHandle{};
	}

	/** Whether content the previewed path can't see is hidden, rather than labeled */
	bool HidesInaccessibleContent() const
	{
		return IsPreviewActive() && Visualization == EVerseAccessPreviewVisualization::Preview;
	}

	bool operator==(const FVerseAccessPreviewColumn& Other) const
	{
		return Mode == Other.Mode && ScopedVerseRow == Other.ScopedVerseRow && Visualization == Other.Visualization
			&& PreviewVerseRow == Other.PreviewVerseRow;
	}
};

/**
 * Marks a component tree row or an outliner cell's widget row the previewed path can't see, while the preview is set to Mark. Set through
 * SetAccessPreviewMark.
 */
USTRUCT(meta = (DisplayName = "Marked for access preview", Hidden))
struct FVerseAccessPreviewMarkedColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	/** Why the previewed path can't see the row, for the mark's tooltip. */
	UE::Editor::DataStorage::FVerseAccessDecision Decision;

	/** The preview mode the row was marked in, for the mark's label. */
	EVerseAccessPreviewMode Mode = EVerseAccessPreviewMode::None;
};
