// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Delegates/Delegate.h"
#include "Input/Reply.h"
#include "Internationalization/Text.h"
#include "IVerseCodeModelDebuggerModule.h"
#include "Layout/Visibility.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Styling/SlateTypes.h"
#include "Templates/SharedPointer.h"
#include "Types/SlateEnums.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/Views/STreeView.h"

class FDetailsPanelAttributeNode;
class FDetailsPanelExpressionNode;
class FDetailsPanelFieldNode;
class FDetailsPanelFunctionNode;
class FDetailsPanelGroupNode;
class FDetailsPanelNode;
enum class EDetailsPanelNodeKind : uint8;
class FMenuBuilder;
class FUICommandList;
class FVerseCodeModelClass;
class FVerseCodeModelExpr;
class FVerseCodeModelScope;
class FVerseCodeModelValue;
class ITableRow;
class SInlineEditableTextBlock;
class STableViewBase;
class SWidget;
enum class EVerseCodeModelAccess : uint8;
struct FSlateBrush;
struct FVerseDefinitionPickerEntry;
struct FVerseTypePickerListing;

/** What the text typed into an expression row's box becomes. */
enum class EVerseDetailsExpressionEditMode : uint8
{
	/** The expression itself. */
	Replace,
	/** A new sibling before it in its parent's list. */
	InsertBefore,
	/** A new sibling after it in its parent's list. */
	InsertAfter,
	/** A new last child of the row's own list. */
	Append
};

/**
 * Right-hand pane of the Verse Code Model Debugger tab: the selected Verse class's fields, and the fields of any
 * type they instantiate, one row each with a value widget chosen by the value's kind; then its functions,
 * one row each showing the signature.
 *
 * Edits mutate the code model in memory only; Save is what regenerates the source file and schedules a
 * Verse build.
 */
class SVerseDetailsPanel : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SVerseDetailsPanel) {}
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	/**
	 * Shows the class or the module at InVersePath. A module shows its own data members and functions; what only a
	 * class has, its supertypes, attributes and overrides, is left out.
	 *
	 * An empty path clears the pane; a path that is neither explains that instead, since a Verse path
	 * can name any definition kind.
	 */
	void SetVersePath(const UE::Core::FVersePath& InVersePath);

	/**
	 * Marks the row of the member at MemberVersePath, one of the shown class's or module's own, with an outline and
	 * scrolls to it. The row is not opened for editing. An empty path removes the mark.
	 */
	void RevealMember(const UE::Core::FVersePath& MemberVersePath);

	/**
	 * Rebuilds the node tree and the rows.
	 *
	 * Must be called whenever the code model changes: a rebuild replaces every value in the graph, so a
	 * tree built against the previous build addresses values nothing reads.
	 */
	void Refresh();

	/**
	 * Refresh, once, on the next frame: for the events of the code model, several of which follow one change. A Refresh
	 * made meanwhile stands for it.
	 */
	void RequestRefresh();

	/**
	 * Refuses every edit of the class while bInLocked, showing InReason in place of the rows' message: the text editor
	 * holds edits of the file that the code model has not seen, so a save from here would write over them.
	 */
	void SetStructuralLock(bool bInLocked, const FText& InReason);

	/** Broadcast after the class's source file has been written. */
	DECLARE_DELEGATE_OneParam(FOnClassSaved, const UE::Core::FVersePath& /*VersePath*/);
	void SetOnClassSaved(FOnClassSaved InDelegate);

	/**
	 * Asked for when a supertype or implementor is clicked.
	 *
	 * The panel does not show it itself: the owner is what keeps the sibling panes and the path picker on
	 * the same class, and showing it here alone would leave them behind. Unbound means the links do nothing.
	 */
	DECLARE_DELEGATE_OneParam(FOnNavigateToClass, const UE::Core::FVersePath& /*VersePath*/);
	void SetOnNavigateToClass(FOnNavigateToClass InDelegate);

	/**
	 * Asked before a save writes; returning false cancels it.
	 *
	 * Bound by the owner, which is what knows about the sibling panes - a save here regenerates the whole
	 * file from the last compiled syntax tree, so it discards anything unsaved in the text editor. Unbound
	 * means save without asking.
	 */
	DECLARE_DELEGATE_RetVal_OneParam(bool, FOnConfirmSave, const UE::Core::FVersePath& /*VersePath*/);
	void SetOnConfirmSave(FOnConfirmSave InDelegate);

	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;

	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;

	virtual bool SupportsKeyboardFocus() const override { return true; }

private:
	/**
	 * One row of the supertype dropdown.
	 *
	 * The list mixes two populations: what this class's declaration names, which it can change, and what
	 * it inherits through those, which only the class in between can change.
	 */
	struct FSupertypeRow
	{
		UE::Core::FVersePath VersePath;

		/** Unset for one reached through another supertype rather than named here. */
		TOptional<EVerseCodeModelWriteIntent> WriteIntent;

		/** The type arguments the declaration gives a parametric supertype, as it spells them: `(logic)`. Empty for any other. */
		FString TypeArgumentsText;

		bool IsDeclaredHere() const { return WriteIntent.IsSet(); }

		bool IsRemoved() const
		{
			return WriteIntent.Get(EVerseCodeModelWriteIntent::Keep)
				== EVerseCodeModelWriteIntent::Remove;
		}
	};

	/** A row's customization together with the options it was registered with. */
	struct FRowCustomization
	{
		TSharedRef<IVerseDetailsCustomization> Customization;

		FVerseDetailsPanelCustomizationOptions Options;
	};

	void RebuildRows();

	TSharedRef<ITableRow> OnGenerateRow(
		TSharedRef<FDetailsPanelNode> Node,
		const TSharedRef<STableViewBase>& OwnerTable);

	void OnGetChildren(TSharedRef<FDetailsPanelNode> Node, TArray<TSharedRef<FDetailsPanelNode>>& OutChildren);

	void OnExpansionChanged(TSharedRef<FDetailsPanelNode> Node, bool bExpanded);

	/**
	 * Re-applies remembered expansion to a freshly built tree.
	 *
	 * @param bDefaultExpanded	What a row not seen before gets. Group rows are passed true - the class's own
	 *							row, the two headings, each declaring type - so every member starts on screen;
	 *							a field's own children start shut.
	 */
	void RestoreExpansion(const TSharedRef<FDetailsPanelNode>& Node, bool bDefaultExpanded);

	/** A field that expands, or a grouping node: a heading with no value widget of its own. */
	TSharedRef<SWidget> MakeGroupRow(
		const FString& Label,
		const TSharedRef<FDetailsPanelNode>& Node);

	TSharedRef<SWidget> MakeFieldRow(
		const TSharedRef<FDetailsPanelFieldNode>& Node,
		const FRowCustomization* Customization);

	/** The name and the signature, with the access dropdown and the facts while the row is being edited. */
	TSharedRef<SWidget> MakeFunctionRow(const TSharedRef<FDetailsPanelFunctionNode>& Node);

	/**
	 * `@name` where a field's name stands and the arguments where its value does, with the way to take it off. One
	 * argument is edited in place; an archetype's are shown summed up, and edited on the rows under this one.
	 */
	TSharedRef<SWidget> MakeAttributeRow(const TSharedRef<FDetailsPanelAttributeNode>& Node);

	TSharedRef<SWidget> MakeFunctionFacts(const TSharedRef<FDetailsPanelFunctionNode>& Node);

	/**
	 * The function's body as text under the facts while the row is being edited; the signature is the row's own
	 * widgets. Editable where this class declares the function; Apply hands the text to the model, which lays it
	 * out under the signature as declared.
	 */
	TSharedRef<SWidget> MakeFunctionTextEditor(const TSharedRef<FDetailsPanelFunctionNode>& Node);

	void OnFunctionTextChanged(const FText& NewText, FString RowIdentity);

	FReply OnApplyFunctionTextClicked(TSharedRef<FDetailsPanelFunctionNode> Node);

	FReply OnRevertFunctionTextClicked(TSharedRef<FDetailsPanelFunctionNode> Node);

	/** Whether the box holds text that differs from what the model holds for the function. */
	bool IsFunctionTextDirty(TSharedRef<FDetailsPanelFunctionNode> Node) const;

	/** The step and kind, the first line of the expression's text, its actions, and its text box while the row is being edited. */
	TSharedRef<SWidget> MakeExpressionRow(const TSharedRef<FDetailsPanelExpressionNode>& Node);

	TSharedRef<SWidget> MakeExpressionActionsMenu(TSharedRef<FDetailsPanelExpressionNode> Node);

	/**
	 * Copy on every row; then, where the row can be edited, edit as text, a definition picker on an identifier or
	 * archetype row, and the list edits when the row is in or holds a list.
	 */
	void AddExpressionMenuEntries(FMenuBuilder& MenuBuilder, const TSharedRef<FDetailsPanelExpressionNode>& Node);

	/**
	 * The value of a literal row as a field row shows one: a checkbox, a number box or a text box, committed through
	 * the value's own setter. Null for any other row, and for a literal of a kind with no such widget, which stays text.
	 */
	TSharedPtr<SWidget> MakeLiteralValueWidget(const TSharedRef<FDetailsPanelExpressionNode>& Node);

	/** Applies Edit to the literal row's value as one undoable change; a refusal cancels it and says so. */
	void EditLiteralValue(TSharedRef<FDetailsPanelExpressionNode> Node, TFunctionRef<bool(FVerseCodeModelValue&)> Edit);

	/**
	 * The definitions an identifier row can name, or the classes and structs an archetype row can instantiate, each
	 * disabled with the reason when the function's body may not read or construct it.
	 */
	TSharedRef<SWidget> MakePickDefinitionMenu(TSharedRef<FDetailsPanelExpressionNode> Node);

	void GatherDefinitionCandidates(bool bShowAllPaths, TArray<FVerseDefinitionPickerEntry>& OutEntries, TSharedRef<FDetailsPanelExpressionNode> Node) const;

	/** Why the row cannot take CandidateVersePath; empty when it can. */
	FText CheckDefinitionCandidate(const UE::Core::FVersePath& CandidateVersePath, TSharedRef<FDetailsPanelExpressionNode> Node) const;

	/** Points an identifier row at the definition, spelled for the body's scope; gives an archetype row the type, keeping its arguments. */
	void OnDefinitionPicked(const UE::Core::FVersePath& DefinitionVersePath, TSharedRef<FDetailsPanelExpressionNode> Node);

	/**
	 * The expression's text under its row while it is being edited, seeded from the expression in Replace mode and
	 * empty otherwise, with its prefix comment beside it in Replace mode. Apply hands the text to the model.
	 */
	TSharedRef<SWidget> MakeExpressionTextEditor(const TSharedRef<FDetailsPanelExpressionNode>& Node);

	void OpenExpressionEditor(TSharedRef<FDetailsPanelExpressionNode> Node, EVerseDetailsExpressionEditMode Mode);

	/** What the box starts with: the expression's text in Replace mode, nothing for an insertion. */
	FString GetExpressionEditorSeed(const TSharedRef<FDetailsPanelExpressionNode>& Node) const;

	void OnExpressionTextChanged(const FText& NewText, FString DraftKey);

	bool IsExpressionTextDirty(TSharedRef<FDetailsPanelExpressionNode> Node) const;

	bool IsExpressionCommentDirty(TSharedRef<FDetailsPanelExpressionNode> Node) const;

	FReply OnApplyExpressionTextClicked(TSharedRef<FDetailsPanelExpressionNode> Node);

	FReply OnRevertExpressionTextClicked(TSharedRef<FDetailsPanelExpressionNode> Node);

	FReply OnApplyExpressionCommentClicked(TSharedRef<FDetailsPanelExpressionNode> Node);

	void RemoveExpression(TSharedRef<FDetailsPanelExpressionNode> Node);

	/** @param Delta	-1 for one place up in the parent's list, +1 for one down. */
	void MoveExpression(TSharedRef<FDetailsPanelExpressionNode> Node, int32 Delta);

	/** Forgets the text typed for a function and for every expression under it, once an edit has made it stale. */
	void DropDraftsUnder(const FString& FunctionIdentity);

	/** Declares a placeholder function at the end of the class and opens its row to be renamed. */
	FReply OnAddFunctionClicked();

	/**
	 * The picker of the attribute classes a declaration may carry, one added on a pick: the class's from the Attributes
	 * heading, a field's from its edit panel.
	 *
	 * @param OwnerFieldName	The field that takes the attribute; NAME_None for the class. The same in the functions below.
	 */
	TSharedRef<SWidget> MakeAddAttributeMenu(FName OwnerFieldName);

	void GatherAttributeCandidates(bool bShowAllPaths, TArray<FVerseDefinitionPickerEntry>& OutEntries, FName OwnerFieldName) const;

	/** Why AddAttribute would refuse the attribute class at AttributeClassVersePath; empty when it would not. */
	FText CheckAttributeCandidate(const UE::Core::FVersePath& AttributeClassVersePath, FName OwnerFieldName) const;

	void OnAttributeChosen(const UE::Core::FVersePath& AttributeClassVersePath, FName OwnerFieldName);

	FReply OnRemoveAttributeClicked(UE::Core::FVersePath AttributeClassVersePath, FName OwnerFieldName);

	/** The line of a field's edit panel that adds an attribute to it; its attributes are the rows under the field's. Nothing for a field this class does not declare. */
	TSharedRef<SWidget> MakeFieldAttributesFact(const TSharedRef<FDetailsPanelFieldNode>& Node);

	/** An `@` against the name of a member that carries attributes, naming them in its tooltip: they are otherwise only shown while the row is edited. */
	TSharedRef<SWidget> MakeAttributeMarker(const FVerseCodeModelMember& Member) const;

	/**
	 * The add on an array's or a map's row, the remove on a row one of them holds, and the set toggle on an option's row;
	 * nothing for any other row.
	 */
	TSharedRef<SWidget> MakeCollectionControls(const TSharedRef<FDetailsPanelNode>& Node);

	void OnOptionSetChanged(ECheckBoxState NewState, TSharedRef<FDetailsPanelFieldNode> Node);

	FReply OnAddElementClicked(TSharedRef<FDetailsPanelFieldNode> Node);

	FReply OnRemoveElementClicked(TSharedRef<FDetailsPanelFieldNode> Node);

	FReply OnAddMapEntryClicked(TSharedRef<FDetailsPanelFieldNode> Node);

	FReply OnRemoveMapEntryClicked(TSharedRef<FDetailsPanelFieldNode> Node);

	TSharedRef<SWidget> MakeOverrideToggle(const TSharedRef<FDetailsPanelNode>& Node);

	/**
	 * What the class inherits and what inherits it, on the class's own row only: both describe the class
	 * rather than any field of it.
	 */
	TSharedRef<SWidget> MakeClassRelationDropdowns(const TSharedRef<FDetailsPanelNode>& Node);

	TSharedRef<SWidget> MakeSupertypesMenu();

	/** One supertype: a link to it, and - where this class declares it - the way to take it back out. */
	TSharedRef<SWidget> MakeSupertypeRow(const FSupertypeRow& Row);

	FReply OnToggleSupertypeRemovedClicked(UE::Core::FVersePath SupertypeVersePath, bool bIsRemoved);

	TSharedRef<SWidget> MakeImplementorsMenu() const;

	/** The add at the bottom of the supertype list, and on the class row when there is no list. */
	TSharedRef<SWidget> MakeAddSupertypeButton();

	TSharedRef<SWidget> MakeAddSupertypeMenu();

	void OnSupertypeChosen(const UE::Core::FVersePath& SupertypeVersePath);

	FReply OnToggleOverrideClicked(TSharedRef<FDetailsPanelNode> Node);

	/** The actions on each of the class's members, and the add on the functions heading. Empty for anything nested in a value. */
	TSharedRef<SWidget> MakeRowControls(const TSharedRef<FDetailsPanelNode>& Node);

	/** What the row's button opens: the actions that apply to the member as a whole. */
	TSharedRef<SWidget> MakeMemberActionsMenu(TSharedRef<FDetailsPanelNode> Node);

	/** Whether this row is the one being edited, which is what shows its type and its facts. */
	bool IsRowEditing(const TSharedRef<FDetailsPanelNode>& Node) const;

	FReply OnEditRowClicked(TSharedRef<FDetailsPanelNode> Node);

	FReply OnCloseRowEditClicked();

	/** Discards the generated row widgets, for a change only the rows themselves reflect. */
	void RebuildRowWidgets();

	/** What the model knows about the member, shown under the row while it is being edited. */
	TSharedRef<SWidget> MakeRowFacts(const TSharedRef<FDetailsPanelFieldNode>& Node);

	/** Puts the name box of a freshly added field into edit mode, once the row it lives in exists. */
	EActiveTimerReturnType FocusPendingNameEdit(double CurrentTime, float DeltaTime);

	/** The name behind its access marker, editable in place for a member this panel can rewrite. */
	TSharedRef<SWidget> MakeNameWidget(const TSharedRef<FDetailsPanelNode>& Node);

	/** The name alone: editable in place where this class declares it, a plain label otherwise. */
	TSharedRef<SWidget> MakeNameTextWidget(const TSharedRef<FDetailsPanelFieldNode>& Node);

	/** An in-place edit of the member's name, which opens at once when the member was just added. */
	TSharedRef<SWidget> MakeEditableNameWidget(const TSharedRef<FDetailsPanelNode>& Node);

	bool OnVerifyMemberName(const FText& NewText, FText& OutErrorMessage, TSharedRef<FDetailsPanelNode> Node) const;

	void OnMemberNameCommitted(const FText& NewText, ETextCommit::Type CommitType, TSharedRef<FDetailsPanelNode> Node);

	/** The declared type, as a dropdown for a field whose type this panel can rewrite. */
	TSharedRef<SWidget> MakeTypeWidget(const TSharedRef<FDetailsPanelFieldNode>& Node);

	TSharedRef<SWidget> MakeChangeTypeMenu(TSharedRef<FDetailsPanelFieldNode> Node);

	/** Who can reach the member, as a colour and a shape, shown against the name on every row. */
	TSharedRef<SWidget> MakeAccessMarker(const FVerseCodeModelMember& Member) const;

	/** Who can reach the member, as a dropdown where the declaration is this class's to change. */
	TSharedRef<SWidget> MakeAccessWidget(const TSharedRef<FDetailsPanelNode>& Node);

	TSharedRef<SWidget> MakeChangeAccessMenu(TSharedRef<FDetailsPanelNode> Node);

	void ChangeMemberAccess(TSharedRef<FDetailsPanelNode> Node, EVerseCodeModelAccess NewAccess);

	/** The class member a row stands for: a field of the class, or a function. Null for a row inside a value, or a group. */
	TSharedPtr<const FVerseCodeModelMember> ResolveMember(const TSharedRef<FDetailsPanelNode>& Node) const;

	TSharedPtr<FVerseCodeModelMember> ResolveMutableMember(const TSharedRef<FDetailsPanelNode>& Node);

	TSharedRef<SWidget> MakeStorageWidget(const TSharedRef<FDetailsPanelFieldNode>& Node);

	void ChangeFieldStorage(ECheckBoxState NewState, TSharedRef<FDetailsPanelFieldNode> Node);

	/** The type list the add button and the per-row dropdown offer: the literal types, then the classes. */
	TSharedRef<SWidget> MakeAddFieldMenu();

	void AddFieldOfType(TSharedRef<FVerseCodeModelValue> InitialValue);

	/** Opens the class member's row in edit mode with its name selected, once the rows describe it. */
	void OpenRowForEditing(FName MemberName, EDetailsPanelNodeKind Kind);

	/** Replaces the row's value with what the Verse source on the clipboard spells. */
	void PasteOntoRow(TSharedRef<FDetailsPanelFieldNode> Node);

	/** Declares the member the Verse source on the clipboard spells, at the end of the class. */
	void PasteMember();

	bool CanPasteMember() const;

	/** Whether Text declares a field, a function, or a class whose members would import into the shown class. Quiet. */
	bool CanImportMemberText(const FString& Text) const;

	/** Asks for a name, then creates a class from the Verse class on the clipboard in this class's module. */
	void PasteAsNewClass();

	void CreateClassFromClipboard(const FText& NameText, ETextCommit::Type CommitType, FString ClipboardText);

	/**
	 * Wraps a row so a right click on it opens MakeRowContextMenu.
	 *
	 * Handled here rather than through the tree's own context menu: with selection off, a table row drops
	 * the right click before the tree ever asks for a menu.
	 */
	TSharedRef<SWidget> MakeContextMenuHost(TSharedRef<FDetailsPanelNode> Node, TSharedRef<SWidget> Content);

	/** Copy of the member on a class field's row, Copy and Paste of the value on any field's row, Paste of a member on the class row. */
	TSharedRef<SWidget> MakeRowContextMenu(const TSharedRef<FDetailsPanelNode>& Node);

	/** Paste of a member, which is what a right click on the tree's empty area offers. Null when the class cannot take one. */
	TSharedPtr<SWidget> OnContextMenuOpening();

	/** The Paste entry of a menu, enabled only when the clipboard would paste; the check is made when the menu opens. */
	void AddPasteMemberEntry(FMenuBuilder& MenuBuilder, bool bCanPaste);

	void ChangeFieldType(TSharedRef<FDetailsPanelFieldNode> Node, TSharedRef<FVerseCodeModelValue> NewValue);

	FReply OnRemoveMemberClicked(TSharedRef<FDetailsPanelNode> Node);

	/** The class this panel is showing, or null when the path no longer resolves to one: always null for a module. */
	TSharedPtr<FVerseCodeModelClass> ResolveClass() const;

	/** The class or the module this panel is showing, or null when the path no longer resolves to one. */
	TSharedPtr<FVerseCodeModelScope> ResolveScope() const;

	void OnFilterTextChanged(const FText& NewText);

	void ResolveCustomizations(const TSharedRef<FDetailsPanelNode>& Node);

	/** Whether a row's customization stands in for its members, so the tree does not offer them. */
	bool AreChildrenHidden(const TSharedRef<FDetailsPanelNode>& Node) const;

	/** Whether the row's member is overridden by this class right now, which is what lights the dot. */
	bool IsOverriddenHere(const TSharedRef<FDetailsPanelNode>& Node) const;

	bool IsRowEditable(const TSharedRef<FDetailsPanelFieldNode>& Node) const;

	/** IsRowEditable by kind: a function row is editable when this class declares it. Never a group. */
	bool IsRowEditable(const TSharedRef<FDetailsPanelNode>& Node) const;

	/** The "edited since the last build" marker, for the row and everything under it. */
	TSharedRef<SWidget> MakeModifiedMarker(const TSharedRef<FDetailsPanelNode>& Node) const;

	/** Says that the row's name is shared with another member, which is why the row cannot be edited. */
	TSharedRef<SWidget> MakeAmbiguousNameMarker(const TSharedRef<FDetailsPanelNode>& Node) const;

	/** A widget for the node's value, read-only for a value kind nothing is written for. */
	TSharedRef<SWidget> MakeValueWidget(
		const TSharedRef<FDetailsPanelFieldNode>& Node,
		const TSharedPtr<IVerseDetailsCustomization>& Customization) const;

	/** MakeValueWidget for a row that holds a value; MakeUnknownDefaultValueWidget for a member left to a default the model does not know. */
	TSharedRef<SWidget> MakeRowValueWidget(
		const TSharedRef<FDetailsPanelFieldNode>& Node,
		const TSharedPtr<IVerseDetailsCustomization>& Customization);

	/** Says the member takes its declaration's default, with the way to give it a value where the row can be edited. */
	TSharedRef<SWidget> MakeUnknownDefaultValueWidget(const TSharedRef<FDetailsPanelFieldNode>& Node);

	FReply OnAddMemberInitializerClicked(TSharedRef<FDetailsPanelFieldNode> Node);

	/**
	 * The picker of the constants an archetype's member may name in place of a value of its own, as a message argument
	 * must: those FVerseCodeModelQuery::GatherConstantCandidates lists for the member's declared type.
	 */
	TSharedRef<SWidget> MakeNameConstantMenu(TSharedRef<FDetailsPanelFieldNode> Node);

	void GatherNameableConstants(bool bShowAllPaths, TArray<FVerseDefinitionPickerEntry>& OutEntries, TSharedRef<FDetailsPanelFieldNode> Node) const;

	/** Why NameMemberDefinition would refuse the constant at ConstantVersePath for the row's member; empty when it would not. */
	FText CheckNameableConstant(const UE::Core::FVersePath& ConstantVersePath, TSharedRef<FDetailsPanelFieldNode> Node) const;

	void OnNameableConstantChosen(const UE::Core::FVersePath& ConstantVersePath, TSharedRef<FDetailsPanelFieldNode> Node);

	bool IsClassModified() const;

	/** Whether saving the shown class writes anything: it, or a class saved along with it, is modified. */
	bool HasUnsavedChanges() const;

	FText GetTitleText() const;
	FText GetMessageText() const;
	EVisibility GetMessageVisibility() const;
	EVisibility GetRowsVisibility() const;
	EVisibility GetEditingVisibility() const;
	bool IsSaveEnabled() const;
	FReply OnSaveClicked();

	/** Asks, then has the code model drop every unsaved edit and go back to the compiled program. */
	FReply OnDiscardEditsClicked();

	/** Writes the shown class, checking its file out first. False when the user declined or the write failed, which is already reported. */
	bool SaveShownClass();

	TSharedPtr<STreeView<TSharedRef<FDetailsPanelNode>>> RowsTree;

	/** Source array the tree view reads. Holds the root group itself, so the class is a row like any other. */
	TArray<TSharedRef<FDetailsPanelNode>> RowsSource;

	UE::Core::FVersePath VersePath;

	/** Presentation tree for VersePath, or null when that path is not a class. */
	TSharedPtr<FDetailsPanelGroupNode> RootNode;

	/**
	 * Verse paths of everything VersePath inherits, and of everything inheriting it, sorted, as of the
	 * last refresh.
	 *
	 * Gathered once per refresh rather than when a dropdown opens: whether there is a dropdown at all is
	 * decided while the class's row is being built, which is before anything can open it.
	 */
	TArray<FSupertypeRow> SupertypeRows;

	TArray<UE::Core::FVersePath> Implementors;

	/**
	 * Expansion of rows the user has opened or closed, by FDetailsPanelNode::GetIdentity.
	 *
	 * Rows not in here start shut, apart from the class's own row, so the panel opens as a list of members
	 * rather than every slot of every one. Keyed by identity because Refresh discards the nodes themselves
	 * on every Verse build.
	 */
	TMap<FString, bool> RowExpansion;

	TMap<FString, FRowCustomization> RowCustomizations;

	/** Substring the class's own fields are filtered by, empty for all of them. */
	FString FieldFilter;

	/**
	 * Identity of the row being edited, empty when none is.
	 *
	 * An identity rather than a node, because Refresh replaces the nodes - and it is built from the field's
	 * Verse path, which a rename deliberately leaves alone, so the row survives being renamed.
	 */
	FString EditingRow;

	/** Identity of the row RevealMember marked, empty when none is. An identity for the reason EditingRow is one. */
	FString RevealedRow;

	/**
	 * Text typed into a function's box and not applied yet, by row identity: the box is thrown away with its
	 * row on every rebuild, and what was typed has to outlive that.
	 */
	TMap<FString, FString> FunctionTextDrafts;

	/** Why the last Apply was refused. Shown under the box until the text changes. */
	FText FunctionTextError;

	/** What the box of the expression row being edited is for. Replace whenever no expression row is open. */
	EVerseDetailsExpressionEditMode ExpressionEditMode = EVerseDetailsExpressionEditMode::Replace;

	/** Set by an add, read by the next name widget built for the editing row. */
	bool bFocusEditingName = false;

	TWeakPtr<SInlineEditableTextBlock> PendingNameEdit;

	/** Paste, so Ctrl+V declares the clipboard's member and the row menus show the chord. */
	TSharedPtr<FUICommandList> CommandList;

	/** Why there are no rows, when there are none. Shown in place of them. */
	FText Message;


	FTableRowStyle RowStyle;

	FTableRowStyle HeadingRowStyle;

	/** Held rather than built per row, because a brush has to outlive the image that points at it. */
	TSharedPtr<FSlateBrush> OverrideDotBrush;

	/** The outline of the row RevealMember marked. Held for the reason OverrideDotBrush is. */
	TSharedPtr<FSlateBrush> RevealedRowBrush;

	/**
	 * The listings the type menus search, kept here between menus: see FVerseTypePickerListing.
	 * Trap: each follows the model for as long as the panel lives, so every edit has both read again in the background.
	 */
	TSharedPtr<FVerseTypePickerListing> FieldTypeListing;

	TSharedPtr<FVerseTypePickerListing> SupertypeListing;

	/** False for a class whose source cannot be written, such as an engine digest. */
	bool bIsEditable = false;

	/** Set while a RequestRefresh waits for its frame. */
	FTSTicker::FDelegateHandle PendingRefreshHandle;

	bool bIsStructurallyLocked = false;

	FText StructuralLockReason;

	FOnClassSaved OnClassSaved;

	FOnConfirmSave OnConfirmSave;

	FOnNavigateToClass OnNavigateToClass;
};
