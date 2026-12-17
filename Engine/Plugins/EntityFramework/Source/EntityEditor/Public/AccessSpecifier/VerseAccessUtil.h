// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "DataStorage/Handles.h"
#include "DataStorage/Scope/EditorDataScope.h"
#include "Elements/Framework/TypedElementQueryFunctions.h"
#include "IVerseAccessSpecifierProvider.h"

class FProperty;
class UClass;
struct FVerseAccessPreviewColumn;

namespace UE::Editor::DataStorage
{
	class ICoreProvider;
}

/**
 * Editor access checks over IVerseAccessSpecifierProvider. These resolve editor objects (classes, value rows) to the rows the provider takes,
 * allow everything while access specifiers aren't enforced, and allow queries the provider can't answer, so callers always get a decision.
 *
 * ScopeVersePathRow is always a Verse-path mapping-domain row; obtain it via UE::SceneGraphEditorUtil::ResolveEditingScopeVerseRow.
 */
namespace UE::EntityEditor::AccessSpecifier
{
	/** Why Decision was denied, naming who may access the target as the Verse compiler does; empty when it is allowed. */
	UE_INTERNAL FText DescribeAccessDenial(UE::Editor::DataStorage::ICoreProvider& Storage, const UE::Editor::DataStorage::FVerseAccessDecision& Decision);

	/**
	 * Whether Class is readable from the scope. Class-level check: collapses all instances of the class to a single decision based on the
	 * class's Verse path. Prefer CanReadValueFieldFromScope when a value row is available so the per-field access specifier authored on
	 * the parent entity class is honored.
	 */
	UE_INTERNAL ENTITYEDITOR_API UE::Editor::DataStorage::FVerseAccessDecision CanReadClassFromScope(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle ScopeVersePathRow,
		const UClass* Class);

	/** Whether ClassToConstruct can be constructed from the scope: readable, its constructor access allows it, and it is neither abstract nor an interface. */
	UE_INTERNAL ENTITYEDITOR_API UE::Editor::DataStorage::FVerseAccessDecision CanConstructClassFromScope(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle ScopeVersePathRow,
		const UClass* ClassToConstruct);

	/**
	 * Whether a class in the scope, such as a new prefab subtype, can derive from SuperClass: readable, its constructor access allows it, and
	 * it is not <final>. Abstract classes are allowed.
	 */
	UE_INTERNAL ENTITYEDITOR_API UE::Editor::DataStorage::FVerseAccessDecision CanInheritClassFromScope(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle ScopeVersePathRow,
		const UClass* SuperClass);

	/** What a value has to be readable as to be allowed. */
	enum class EVisibleAs : uint8
	{
		OwnClass, /** Only its own class will do. */
		Supertype /** A readable supertype will do; VisibleClass names it. */
	};

	/**
	 * Whether the field that ValueRow is the value of can be read from the scope, honoring the per-field access specifier authored on the
	 * parent entity class. VisibleClass names the class to present the value as. Values with no Field row (legacy / non-verse components),
	 * read with no scope, or read while the Verse entity fields feature is disabled, are allowed as their own class.
	 */
	UE_INTERNAL UE::Editor::DataStorage::FVerseAccessDecision CanReadValueFieldFromScope(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle ScopeVersePathRow,
		UE::Editor::DataStorage::RowHandle ValueRow,
		EVisibleAs VisibleAs);

	/**
	 * Whether Property, a Verse field shown on its own such as in a details panel, can be read from the scope. Properties with no Verse path
	 * or no Verse path row are allowed.
	 */
	UE_INTERNAL ENTITYEDITOR_API UE::Editor::DataStorage::FVerseAccessDecision CanReadPropertyFromScope(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		FTedsRowHandle ScopeVersePathRow,
		const FProperty& Property);

	/**
	 * Whether ValueRow is readable from the editing scope containing it, and every row between it and the scope root is visible at all.
	 * Used by outliners, where an inaccessible row hides the rows under it. VisibleAs applies to ValueRow; the rows above it only have to be
	 * visible. Returns ValueRow's own decision, or the decision of the first row above it that is hidden.
	 * When ScopeVersePathRowOverride is valid, ValueRow and every row above it up to the editing scope root are checked as that Verse path instead
	 * of the editing scope they belong to.
	 */
	UE_INTERNAL ENTITYEDITOR_API UE::Editor::DataStorage::FVerseAccessDecision CanReachValueFieldFromScope(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		FTedsRowHandle EditingContextRow,
		FTedsRowHandle ValueRow,
		EVisibleAs VisibleAs,
		FTedsRowHandle ScopeVersePathRowOverride = FTedsRowHandle{});

	/**
	 * The most derived class the editing scope can read that every one of EntityOrComponentRows can be shown as, narrowed to what the access
	 * preview can read while it hides content. Null when EntityOrComponentRows is empty or the editing scope can't read one of them.
	 */
	UE_INTERNAL const UClass* FindCommonReadableClass(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		FTedsRowHandle EditingContextRow,
		TConstArrayView<FTedsRowHandle> EntityOrComponentRows,
		const FVerseAccessPreviewColumn& AccessPreview);

	/**
	 * A row filter for views that list entities and components, such as outliners, keeping the rows the view's editing scope can read as their
	 * own class. While the access preview is in Preview mode, rows its path can't see are left out too. Checks from EditingContextRow, or from
	 * the current scope when it's invalid, for views that make their scope current while they filter.
	 */
	UE_INTERNAL ENTITYEDITOR_API UE::Editor::DataStorage::Queries::TConstQueryFunction<bool> MakeHierarchyAccessFilter(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		FTedsRowHandle EditingContextRow = FTedsRowHandle{});

	/**
	 * Reports whether Verse access specifiers are being enforced in editor workflows. On when the current Verse project
	 * (ISolarisEditorModule::GetCurrentProject) has a Verse version that enforces them, unless the
	 * Verse.EnforceAccessSpecifierVisibility CVar forces it on (1) or off (0). Reads FVerseAccessSpecifierEnforcementColumn from
	 * ScopeRow's scope hierarchy, or from the root scope when ScopeRow isn't available. The column is only published on the root
	 * scope, so the answer is the same from every scope; watch the column's scope data version to know when it changes.
	 */
	UE_INTERNAL ENTITYEDITOR_API bool AreAccessSpecifiersEnforced(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		FTedsRowHandle ScopeRow = UE::Editor::DataStorage::Scope::GetCurrentScope());

	/**
	 * Recomputes enforcement from the CVar and the current Verse project and publishes it on the TEDS root scope as
	 * FVerseAccessSpecifierEnforcementColumn. Only writes when the value changes. Call whenever either input changes.
	 * Returns whether it wrote, so callers can rebuild UI that was built for the previous value.
	 */
	UE_INTERNAL ENTITYEDITOR_API bool PublishAccessSpecifierEnforcement(UE::Editor::DataStorage::ICoreProvider& Storage);
}
