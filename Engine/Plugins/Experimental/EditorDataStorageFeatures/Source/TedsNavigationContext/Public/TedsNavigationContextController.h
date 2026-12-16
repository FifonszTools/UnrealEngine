// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once
#include "TedsNavigationContextColumns.h"
#include "TedsNavigationContextLinks.h"
#include "TedsNavigationTargetProvider.h"
#include "DataStorage/Handles.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "ProfilingDebugging/HttpTrace.h"

#define UE_API TEDSNAVIGATIONCONTEXT_API

namespace UE::Editor::DataStorage::NavigationContext
{

enum class EViewDirection
{
	Left,
	Right,
	/** Takes the place of the target it is relative to, which must be in the current scope. */
	InPlace,
};

enum class EPathRelation
{
	None = 0,
	Child = 1,
	Parent = 2,
	Direct = 4,
	
	DirectChild = Child | Direct,
	DirectParent = Parent | Direct
};
ENUM_CLASS_FLAGS(EPathRelation)

struct FPathRelation
{
	EPathRelation Type = EPathRelation::None;
	int32 CommonSteps = 0;
};

/**
 * Describes how SubScopes should change as Scopes change.
 */
enum class ESubScopeMode
{
	/**
	 * Determine the sub-scope behavior based on context.
	 * - RelativeTo is inside a SubScope -> Extend that SubScope to include the target
	 * - Otherwise, including when leaving a SubScope -> Keep every SubScope as it is
	 */
	Default,
	/**
	 * Add a SubScope from this navigation's Target + RelativeTo (if present). Any existing SubScope it intersects is
	 * removed.
	 */
	Set,
	/**
	 * Extend the SubScope containing RelativeTo (or the current target when there is no RelativeTo) so that it includes
	 * the Target, or create one if there isn't one. SubScopes that overlap as a result are merged.
	 */
	SetOrExtend,
	/**
	 * Drop the SubScope containing the Target, if any. Other SubScopes are kept.
	 */
	Clear
};

/**
 * The scope behavior the internal and external behaviors fall back to. Append when unset.
 * Controlled by the TEDS.NavigationContext.DefaultScopeBehavior console variable.
 */
UE_API EScopeBehavior GetDefaultScopeBehavior();

/**
 * The scope behavior for navigating to a target already in the current scope, when neither the navigation nor its
 * context specify one.
 * Controlled by the TEDS.NavigationContext.InternalScopeBehavior console variable.
 * Falls back to GetDefaultScopeBehavior() when unset.
 */
UE_API EScopeBehavior GetInternalScopeBehavior();

/**
 * The scope behavior for navigating to a target outside the current scope, when neither the navigation nor its
 * context specify one. 
 * Controlled by the TEDS.NavigationContext.ExternalScopeBehavior console variable.
 * Falls back to GetDefaultScopeBehavior() when unset.
 */
UE_API EScopeBehavior GetExternalScopeBehavior();

/**
 * The scope behavior a breadcrumb requests when one of its parent path steps is clicked.
 * Controlled by the TEDS.NavigationContext.BreadcrumbScopeBehavior console variable. A context can override it.
 * @see FNavigationController::ResolveBreadcrumbScopeBehavior
 */
UE_API TOptional<EScopeBehavior> GetBreadcrumbScopeBehavior();

UE_API FPathInfo GetPathInfo(const FString& Source);
UE_API FPathInfo GetPathInfo(const FNavigationPathColumn& Source);
UE_API FPathRelation GetRelation(const FPathInfo& Context, const FPathInfo& Other);

/** Index & markup a TargetRow into the navigation system */
UE_API void IncorporateTarget(ICoreProvider* DataStorage, RowHandle TargetRow, const FPathInfo& Path);

/** Remove a target from the navigation system. Never necessary for deletion. */
UE_API void DropTarget(ICoreProvider* DataStorage, RowHandle TargetRow);

/** Attempt to find a target row from the given path within the given context. */
UE_API RowHandle ResolveTarget(ICoreProvider* DataStorage, RowHandle ContextRow, const FPathInfo& Path);

/** A target being viewed by a navigation context. @see ViewedByRelationName */
struct FObservedTarget
{
	RowHandle Target = InvalidRowHandle;
	RowHandle Context = InvalidRowHandle;
};

/**
 * Finds every target being viewed by a navigation context, as one entry per context viewing it.
 * @param ContextFilter Whether to include the targets viewed by the navigation context row.
 * @param TargetFilter Whether to include the target row. Only called for targets of included contexts.
 */
UE_API TArray<FObservedTarget> FindObservedTargets(ICoreProvider* DataStorage, TFunctionRef<bool(RowHandle ContextRow)> ContextFilter, TFunctionRef<bool(RowHandle TargetRow)> TargetFilter);

/** Gets the row representing the relationship between the context and the target, or creates one if it doesn't exist. */
UE_API RowHandle GetViewRelationshipRowForTarget(ICoreProvider* DataStorage, RowHandle ContextRow, RowHandle TargetRow);

/** The parameters relating to a navigation request */
struct FNavigateArgs
{
	/** The path to navigate to. Only applicable if TargetRow is invalid. */
	FString TargetPath;
	
	/** The target data row or location to view. */
	RowHandle TargetRow = InvalidRowHandle;
	
	/** The location this is being added relative to. */
	RowHandle RelativeTo = InvalidRowHandle;
	
	/** The direction the new view will go relative to `RelativeTo`. */
	EViewDirection Direction = EViewDirection::Right;
	
	/** The sub-scope interaction to take, if any. */
	ESubScopeMode SubScopeMode = ESubScopeMode::Default;

	/**
	 * How the navigation affects the current scope, whether or not the target is already in it.
	 * Unset uses the closest FNavigationContextConfigColumn with a matching setting, on the context row or a scope above
	 * it, then GetInternalScopeBehavior() or GetExternalScopeBehavior().
	 */
	TOptional<EScopeBehavior> ScopeBehavior;
};

struct FFindNavigationContextResult
{
	/** The Navigation Context row the widget lives inside. */
	RowHandle NavigationContext = InvalidRowHandle;
	/** The Target the view containing the widget was created to display. */
	RowHandle Target = InvalidRowHandle;
	/** The Navigation View row connecting the Navigation Context to the Target. */
	RowHandle NavigationView = InvalidRowHandle;
	
	UE_API bool IsValid(const ICoreProvider& DataStorage) const;
};

/** Finds the Navigation Context Row connected to the SourceWidget's ancestors */
UE_API FFindNavigationContextResult FindNavigationContext(const TSharedRef<SWidget>& SourceWidget);
UE_API FFindNavigationContextResult FindNavigationContext(ICoreProvider* DataStorage, const TSharedRef<SWidget>& SourceWidget);

/**
 * Finds a Navigation Context Row the widget's ancestry and executes the navigation request.
 * @param DataStorage The active TEDS core provider.
 * @param SourceWidget The widget to start the search from.
 * @param NavigationArgs The details of the navigation request.
 * @return The result of the navigation request or InvalidRowHandle if valid context could not be found.
 */
UE_API RowHandle NavigateTo(ICoreProvider* DataStorage, const TSharedRef<SWidget>& SourceWidget, const FNavigateArgs& NavigationArgs = {});

/**
 * Finds a Navigation Context Row the widget's ancestry and executes the navigation request.
 * @param SourceWidget The widget to start the search from.
 * @param NavigationArgs The details of the navigation request.
 * @return The result of the navigation request or InvalidRowHandle if valid context could not be found.
 */
UE_API RowHandle NavigateTo(const TSharedRef<SWidget>& SourceWidget, const FNavigateArgs& NavigationArgs = {});

/**
 * A helper class that gives access to many useful functions for manipulating a Navigation Context row. 
 */
class FNavigationController
{
public:
	UE_API FNavigationController(ICoreProvider* InDataStorage, RowHandle InRow);
	
	UE_API FNavigationHistoryColumn* GetHistory() const;
	UE_API RowHandle GetCurrentViewScopeRow() const;
	UE_API const FNavigationViewScopeColumn* GetCurrentViewScope() const;
	
	/*
	 * Navigates based on the requested parameters and returns the row handle of created view scope.
	 * Returns InvalidRowHandle if navigation could not occur.
	 */
	UE_API RowHandle NavigateTo(const FNavigateArgs& Args = {});

	/**
	 * Removes a target from the context. View relationships are dropped.
	 * If it was in the current scope, a new scope is created without the target.
	 * Does _not_ remove the target from history.
	 * @return The current view scope row after mutation.
	 */
	UE_API RowHandle CloseTarget(RowHandle TargetRow);

	UE_API bool CanGoBack() const;
	UE_API bool CanGoForward() const;

	UE_API RowHandle GoBack();
	UE_API RowHandle GoForward();
	
	/**
	 * The behavior a breadcrumb of this context requests when one of its parent path steps is clicked: the closest
	 * FNavigationContextConfigColumn that sets it, on the context row or a scope above it, then
	 * GetBreadcrumbScopeBehavior(). Unset requests nothing.
	 */
	UE_API TOptional<EScopeBehavior> ResolveBreadcrumbScopeBehavior() const;

private:
	RowHandle ShiftHistory(ELinkDirection Direction);

	/** Adds the scope to the history after the current one, dropping any forward history, and makes it current. */
	RowHandle PushViewScope(FNavigationViewScopeColumn&& NextScope, const FNavigationSubScopeColumn& NextSubScope);

	/**
	 * The scope behavior to use for the navigation: the args', then this context's config, then the internal or external
	 * console variables. Which of the internal or external settings applies depends on whether the target is already in
	 * the scope.
	 */
	EScopeBehavior ResolveScopeBehavior(const FNavigateArgs& Args, bool bTargetInScope) const;

	void BroadcastChange();

	ICoreProvider* DataStorage = nullptr;
	RowHandle Row = InvalidRowHandle;
};

}

#undef UE_API