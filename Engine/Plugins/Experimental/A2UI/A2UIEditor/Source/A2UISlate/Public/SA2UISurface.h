// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Framework/Commands/InputChord.h"
#include "Misc/Attribute.h"
#include "Templates/SharedPointer.h"
#include "Widgets/DeclarativeSyntaxSupport.h"
#include "Widgets/SCompoundWidget.h"

class FJsonObject;
class FJsonValue;
class SBox;

namespace UE::A2UI
{

class FA2UICatalog;
class FA2UIDataModel;

DECLARE_DELEGATE_TwoParams(FOnA2UIAction, const FString& /*Name*/, const TSharedRef<FJsonObject>& /*Context*/);

/**
 * Draws an A2UI layout over a data model. The widget tree is split into units, the root and one per template item;
 * while a unit builds, every model path it reads is recorded, so a new data model rebuilds only the units whose
 * reads changed and re-hosts the others. Values under /ui are the renderer's own and survive data refreshes.
 */
class A2UISLATE_API SA2UISurface : public SCompoundWidget
{
public:
	SLATE_BEGIN_ARGS(SA2UISurface) {}
		SLATE_ARGUMENT(TSharedPtr<FA2UICatalog>, Catalog)
		SLATE_EVENT(FOnA2UIAction, OnAction)
	SLATE_END_ARGS()

	void Construct(const FArguments& InArgs);

	/** A new layout and data model: everything is rebuilt. */
	void SetSurface(const TArray<TSharedPtr<FJsonValue>>& Components, const TSharedRef<FJsonObject>& DataModel);

	/** A new data model for the same layout: only stale units are rebuilt, and nothing while IsEditing. */
	void SetDataModel(const TSharedRef<FJsonObject>& DataModel);

	/** The component drawn as the root; by default "root", or the layout's "root" when the named one is missing. */
	void SetRootComponentId(const FString& ComponentId, bool bFallBackToRoot = true);

	void Rebuild();

	/** True while an editable text box inside the surface has keyboard focus, or between BeginExternalEdit and EndExternalEdit. */
	bool IsEditing() const;

	/** Holds the rebuilds a model change brings while a component edits outside the surface's widgets, such as the color picker's window or a row being dragged; pair with EndExternalEdit. */
	void BeginExternalEdit();

	/** Ends a BeginExternalEdit; the rebuilds it held run on the next tick. */
	void EndExternalEdit();

	TSharedRef<FA2UIDataModel> GetModel() const;

	/** Writes into the model, and rebuilds the units that read the path on the next tick; a path under /ui is also kept as client state and re-applied after every refresh. */
	bool SetModelValue(const FString& AbsolutePath, const TSharedPtr<FJsonValue>& Value);

	/** Forgets the client state kept under /ui, for a surface that moves to another subject. */
	void ResetClientValues();

	TSharedPtr<FJsonObject> FindComponent(const FString& ComponentId) const;

	TSharedRef<SWidget> BuildComponent(const FString& ComponentId, const FString& ScopePath);

	/** The item scopes of a template array, recorded on the unit being built so a changed item list rebuilds it. */
	void RecordTemplate(const FString& ArrayPath, const FString& KeyField, TArray<FString>& OutScopes);

	/** Builds one template item as its own unit, reusing the previous widget when its data did not change. */
	TSharedRef<SWidget> BuildTemplateItem(const FString& ComponentId, const FString& ScopePath);

	/** Records a model read on the unit being built. */
	void RecordBuildRead(const FString& AbsolutePath, const TSharedPtr<FJsonValue>& Value);

	/** Resolves an action's context in a scope, a nested object field by field, and raises OnAction. */
	void DispatchAction(const TSharedPtr<FJsonValue>& Action, const FString& ScopePath);

	/** As above, with Extra added to the resolved context, over any entry of the same name: what a component knows that the layout cannot bind, such as the row a move starts from. */
	void DispatchAction(const TSharedPtr<FJsonValue>& Action, const FString& ScopePath, const TMap<FString, TSharedPtr<FJsonValue>>& Extra);

	/** Resolves an object of bindings in a scope as an action's context is, a nested object field by field: what a component adds to an action from another scope than the one the action fires in, such as the row a drop lands on. */
	TSharedRef<FJsonObject> ResolveContext(const FJsonObject& Template, const FString& ScopePath) const;

	/** The expansion state of a Collapsible, kept across rebuilds; do not hold the reference across another call. */
	bool& FindOrAddExpandedState(const FString& ComponentId, const FString& ScopePath, bool bDefault);

	struct FBuiltComponent
	{
		FString Id;
		FString Type;
		FString ScopePath;
		TWeakPtr<SWidget> Widget;
	};

	/** Every component built, across units; for tests and tools. */
	TArray<FBuiltComponent> GetBuiltComponents() const;

	TSharedPtr<SWidget> FindBuiltWidget(const FString& ComponentId, const FString& ScopePath) const;

	/** True when the model no longer holds what the unit that built the component read from it, or the component is not built: it shows an older model, as it can while rebuilds are held. */
	bool IsBuiltStale(const FString& ComponentId, const FString& ScopePath) const;

	/** Dispatches a component's action as a click would; Property may be a slash path into the component, such as items/0/action. False when the component or the value is missing. */
	bool TriggerAction(const FString& ComponentId, const FString& ScopePath, const TCHAR* Property = TEXT("action"));

	virtual void Tick(const FGeometry& AllottedGeometry, const double InCurrentTime, const float InDeltaTime) override;

	/** A Shortcut component's chord, run like a click on that component while the surface has focus. */
	void RegisterShortcut(const FInputChord& Chord, const TSharedRef<FJsonObject>& Component, const FString& ScopePath);

	/** A lazy component's host box: its content is built on the first tick its Visible attribute is true. */
	void RegisterLazy(const TSharedRef<SBox>& Box, const TAttribute<bool>& Visible, const TSharedRef<FJsonObject>& Component, const FString& ScopePath);

	virtual bool SupportsKeyboardFocus() const override;

	virtual FReply OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent) override;

	virtual FReply OnMouseButtonDown(const FGeometry& MyGeometry, const FPointerEvent& MouseEvent) override;

private:
	void ReapplyClientValues();

	void ResolveContextObject(const FJsonObject& Template, const FString& ScopePath, FJsonObject& OutContext) const;

	TMap<FString, TSharedPtr<FJsonObject>> ComponentsById;
	FString RootComponentId = TEXT("root");
	bool bRootFallback = true;
	TSharedPtr<FA2UIDataModel> Model;
	TSharedPtr<FA2UICatalog> Catalog;
	FOnA2UIAction OnAction;
	TMap<FString, bool> ExpandedStates;
	TMap<FString, TSharedPtr<FJsonValue>> ClientValues;
	bool bBuilding = false;
	/** Id@ScopePath of every component on the build stack; validation only rejects cycles that do not go through a template. */
	TSet<FString> ComponentsBeingBuilt;
	TSharedPtr<SBox> Content;
	bool bRebuildPending = false;
	int32 ExternalEditCount = 0;

	struct FShortcut
	{
		FInputChord Chord;
		TSharedRef<FJsonObject> Component;
		FString ScopePath;
		FString UnitKey;
	};
	TArray<FShortcut> Shortcuts;

	struct FLazyComponent
	{
		TWeakPtr<SBox> Box;
		TAttribute<bool> Visible;
		TSharedRef<FJsonObject> Component;
		FString ScopePath;
		FString UnitKey;
	};
	TArray<FLazyComponent> LazyComponents;

	struct FTemplateRecord
	{
		FString ArrayPath;
		FString KeyField;
		TArray<FString> Scopes;
	};

	struct FUnit
	{
		FString ComponentId;
		FString ScopePath;
		FString ParentKey;
		TSharedPtr<SWidget> Content;
		TWeakPtr<SBox> Host;
		TMap<FString, TSharedPtr<FJsonValue>> Reads;
		TArray<FTemplateRecord> Templates;
		TArray<FBuiltComponent> Built;
	};

	FUnit* GetCurrentUnit();
	bool IsUnitStale(const FUnit& Unit) const;
	int32 GetUnitDepth(const FString& Key) const;
	void UpdateUnits();
	void RebuildRoot(bool bReuseRows);
	void RebuildUnit(const FString& Key);
	void MoveReusableDescendants(const FString& Key);
	void PruneShortcuts();

	TMap<FString, FUnit> Units;
	TMap<FString, FUnit> ReusableUnits;
	TArray<FString> UnitStack;
	TSet<FString> DirtyUnits;
	TSet<FString> FreshUnits;
};

} // namespace UE::A2UI
