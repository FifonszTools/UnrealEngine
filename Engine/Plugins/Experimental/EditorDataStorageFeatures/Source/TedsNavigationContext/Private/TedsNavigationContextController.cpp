// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TedsNavigationContextController.h"

#include "TedsNavigationContext.h"
#include "TedsNavigationContextColumns.h"
#include "TedsNavigationContextFactory.h"
#include "TedsNavigationContextLinks.h"
#include "TedsNavigationContextModule.h"
#include "TedsNavigationContextScopes.h"
#include "DataStorage/Features.h"
#include "Elements/Framework/TedsSlateMetaData.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "HAL/IConsoleManager.h"
#include "TedsTypeInfo/Public/Elements/Columns/TedsTypeInfoColumns.h"
#include "Widgets/SWidget.h"


namespace UE::Editor::DataStorage::NavigationContext
{

namespace
{
	/** The values the scope behavior console variables take. */
	enum EScopeBehaviorCVarValue : int32
	{
		ScopeBehaviorCVar_Unset = 0,
		ScopeBehaviorCVar_Append = 1,
		ScopeBehaviorCVar_Replace = 2,
	};

	TAutoConsoleVariable<int32> CVarDefaultScopeBehavior(
		TEXT("TEDS.NavigationContext.DefaultScopeBehavior"),
		ScopeBehaviorCVar_Unset,
		TEXT("The scope behavior navigations fall back to when nothing more specific applies.\n")
		TEXT("  0: Unset. Append.\n")
		TEXT("  1: Append. Keep the current scope, adding the target beside the anchor if it isn't already there.\n")
		TEXT("  2: Replace. Start a new scope containing only the target."));

	TAutoConsoleVariable<int32> CVarInternalScopeBehavior(
		TEXT("TEDS.NavigationContext.InternalScopeBehavior"),
		ScopeBehaviorCVar_Unset,
		TEXT("How navigating to a target already in the current scope behaves.\n")
		TEXT("  0: Unset. Use TEDS.NavigationContext.DefaultScopeBehavior.\n")
		TEXT("  1: Append. Keep the scope and select the target.\n")
		TEXT("  2: Replace. Start a new scope containing only the target."));

	TAutoConsoleVariable<int32> CVarExternalScopeBehavior(
		TEXT("TEDS.NavigationContext.ExternalScopeBehavior"),
		ScopeBehaviorCVar_Unset,
		TEXT("How navigating to a target outside the current scope behaves.\n")
		TEXT("  0: Unset. Use TEDS.NavigationContext.DefaultScopeBehavior.\n")
		TEXT("  1: Append. Keep the current scope up to the anchor and add the target beside it.\n")
		TEXT("  2: Replace. Start a new scope containing only the target."));

	TAutoConsoleVariable<int32> CVarBreadcrumbScopeBehavior(
		TEXT("TEDS.NavigationContext.BreadcrumbScopeBehavior"),
		ScopeBehaviorCVar_Unset,
		TEXT("The scope behavior requested when clicking a parent step in a breadcrumb's path.\n")
		TEXT("  0: Unset. Request nothing, leaving it to the internal / external behaviors.\n")
		TEXT("  1: Append. Keep the current scope, adding the step beside the crumb if it isn't already there.\n")
		TEXT("  2: Replace. Start a new scope containing only the step."));

	/** Reads a scope behavior console variable. Unset and unrecognized values are both unset. */
	TOptional<EScopeBehavior> ParseScopeBehavior(const TAutoConsoleVariable<int32>& CVar, const TCHAR* Name)
	{
		const int32 Value = CVar.GetValueOnGameThread();
		switch (Value)
		{
		case ScopeBehaviorCVar_Unset:
			return {};
		case ScopeBehaviorCVar_Append:
			return EScopeBehavior::Append;
		case ScopeBehaviorCVar_Replace:
			return EScopeBehavior::Replace;
		default:
			UE_LOGF(LogTedsNavigationContext, Warning, "Unknown %ls %d. Treating it as 0 (Unset).", Name, Value);
			return {};
		}
	}

	/**
	 * Applies a sub-scope mode to a navigation. All indices are into the targets of the scope being navigated to.
	 * @param Mode How the navigation affects the sub-scopes.
	 * @param Existing The current sub-scopes, re-expressed against the next targets.
	 * @param TargetIndex Where the navigation's target is.
	 * @param RelativeToIndex Where the navigation's RelativeTo target is, or INDEX_NONE when there is none.
	 * @param CurrentTargetIndex Where the current target is, or INDEX_NONE when there is none or it was dropped.
	 * @param NumTargets The number of targets in the scope being navigated to.
	 * @return The normalized sub-scopes of the next view scope. Navigating away from a sub-scope never removes it.
	 */
	FNavigationSubScopeColumn ResolveSubScope(ESubScopeMode Mode, const FNavigationSubScopeColumn& Existing, int32 TargetIndex, int32 RelativeToIndex, int32 CurrentTargetIndex, int32 NumTargets)
	{
		FNavigationSubScopeColumn Result;
		switch (Mode)
		{
		case ESubScopeMode::Default:
			Result = Existing;
			if (const int32 ItemIndex = Result.FindItemContaining(RelativeToIndex); ItemIndex != INDEX_NONE)
			{
				Result.Items[ItemIndex].Include(TargetIndex);
			}
			break;
		case ESubScopeMode::SetOrExtend:
			{
				Result = Existing;
				const int32 AnchorIndex = RelativeToIndex != INDEX_NONE ? RelativeToIndex : CurrentTargetIndex;
				if (const int32 ItemIndex = Result.FindItemContaining(AnchorIndex); ItemIndex != INDEX_NONE)
				{
					Result.Items[ItemIndex].Include(TargetIndex);
				}
				else
				{
					FNavigationSubScopeItem& NewItem = Result.Items.AddDefaulted_GetRef();
					NewItem.Include(AnchorIndex);
					NewItem.Include(TargetIndex);
				}
			}
			break;
		case ESubScopeMode::Set:
			{
				FNavigationSubScopeItem NewItem;
				NewItem.Include(TargetIndex);
				NewItem.Include(RelativeToIndex);

				Result = Existing;
				Result.Items.RemoveAll([&NewItem](const FNavigationSubScopeItem& Item) { return Item.Intersects(NewItem); });
				Result.Items.Add(NewItem);
			}
			break;
		case ESubScopeMode::Clear:
			Result = Existing;
			if (const int32 ItemIndex = Result.FindItemContaining(TargetIndex); ItemIndex != INDEX_NONE)
			{
				Result.Items.RemoveAt(ItemIndex);
			}
			break;
		default:
			break;
		}
		Result.Normalize(NumTargets);
		return Result;
	}
}

EScopeBehavior GetDefaultScopeBehavior()
{
	return ParseScopeBehavior(CVarDefaultScopeBehavior, TEXT("TEDS.NavigationContext.DefaultScopeBehavior"))
		.Get(EScopeBehavior::Append);
}

EScopeBehavior GetInternalScopeBehavior()
{
	return ParseScopeBehavior(CVarInternalScopeBehavior, TEXT("TEDS.NavigationContext.InternalScopeBehavior"))
		.Get(GetDefaultScopeBehavior());
}

EScopeBehavior GetExternalScopeBehavior()
{
	return ParseScopeBehavior(CVarExternalScopeBehavior, TEXT("TEDS.NavigationContext.ExternalScopeBehavior"))
		.Get(GetDefaultScopeBehavior());
}

TOptional<EScopeBehavior> GetBreadcrumbScopeBehavior()
{
	return ParseScopeBehavior(CVarBreadcrumbScopeBehavior, TEXT("TEDS.NavigationContext.BreadcrumbScopeBehavior"));
}

bool FPathInfo::IsValid() const
{
	return FullPath.Len() > 0 && PathSegments.Num() > 0;
}

FPathInfo GetPathInfo(const FString& Source)
{
	FPathInfo Result;
	
	Result.FullPath = Source;
	Source.ParseIntoArray(Result.PathSegments, TEXT("/"));
	
	return Result;
}

FPathInfo GetPathInfo(const FNavigationPathColumn& Source)
{
	FPathInfo Result;
	Result.FullPath = Source.FullPath;
	Result.PathSegments = Source.PathSegments;
	return Result;
}

FPathRelation GetRelation(const FPathInfo& Context, const FPathInfo& Other)
{
	FPathRelation Result;
	
	for (; Result.CommonSteps < Context.PathSegments.Num() && Result.CommonSteps < Other.PathSegments.Num(); ++Result.CommonSteps)
	{
		if (Context.PathSegments[Result.CommonSteps] != Other.PathSegments[Result.CommonSteps])
		{
			break;
		}
	}
	
	if (Context.PathSegments.Num() == Result.CommonSteps && Other.PathSegments.Num() > Result.CommonSteps)
	{
		// Context is a parent
		if (Context.PathSegments.Num() + 1 == Other.PathSegments.Num())
		{
			Result.Type = EPathRelation::DirectParent;
		}
		else
		{
			Result.Type = EPathRelation::Parent;
		}
	}
	else if (Other.PathSegments.Num() == Result.CommonSteps && Context.PathSegments.Num() > Result.CommonSteps)
	{
		// Context is a child
		if (Context.PathSegments.Num() == Other.PathSegments.Num() + 1)
		{
			Result.Type = EPathRelation::DirectChild;
		}
		else
		{
			Result.Type = EPathRelation::Child;
		}
	}
	
	return Result;
}

// For now, the context is not necessary, but it is anticipated
RowHandle ResolveTarget(ICoreProvider* DataStorage, RowHandle ContextRow, const FPathInfo& Path)
{
	FMapKey Key(Path.FullPath);
	
	RowHandle Target = DataStorage->LookupMappedRow(NavigationTargetMappingDomain, Key);
	if (DataStorage->IsRowAvailable(Target))
	{
		return Target;
	}
	
	Target = FTedsNavigationContextModule::GetChecked().ResolveTargetPath(DataStorage, Path);
	if (DataStorage->IsRowAvailable(Target))
	{
		IncorporateTarget(DataStorage, Target, Path);
	
		return Target;
	}
	
	return InvalidRowHandle;
}

void IncorporateTarget(ICoreProvider* DataStorage, RowHandle TargetRow, const FPathInfo& Path)
{
	const FMapKey Key(Path.FullPath);
	
	const RowHandle Existing = DataStorage->LookupMappedRow(NavigationTargetMappingDomain, Key);
	if (Existing != InvalidRowHandle)
	{
		if (DataStorage->IsRowAvailable(Existing))
		{
			constexpr bool bAllowOverwrites = false;
			if constexpr (!bAllowOverwrites)
			{
				return;
			}
			else
			{
				DataStorage->RemoveRowMapping(NavigationTargetMappingDomain, Key);
			}
		}
		else
		{
			DataStorage->RemoveRowMapping(NavigationTargetMappingDomain, Key);
		}
	}

	DataStorage->MapRow(NavigationTargetMappingDomain, Key, TargetRow);
	
	DataStorage->AddColumn(TargetRow, FNavigationPathColumn {
		.FullPath = Path.FullPath,
		.PathSegments = Path.PathSegments
	});
}

void DropTarget(ICoreProvider* DataStorage, RowHandle TargetRow)
{
	if (FNavigationPathColumn* PathColumn = DataStorage->GetColumn<FNavigationPathColumn>(TargetRow))
	{
		const FMapKey Key(PathColumn->FullPath);
		if (DataStorage->LookupMappedRow(NavigationTargetMappingDomain, Key) == TargetRow)
		{
			DataStorage->RemoveRowMapping(NavigationTargetMappingDomain, Key);
		}
		
		DataStorage->RemoveColumn<FNavigationPathColumn>(TargetRow);
	}
}

RowHandle GetViewRelationshipRowForTarget(ICoreProvider* DataStorage, RowHandle ContextRow, RowHandle TargetRow)
{
	RelationTypeHandle RelationType = DataStorage->FindRelationType(ViewedByRelationName);
	if (RelationType == InvalidRelationTypeHandle)
	{
		UE_LOGF(LogTedsNavigationContext, Error, "No navigation relation found");
		return InvalidRowHandle;
	}

	RowHandle RelationRow = DataStorage->FindRelation(RelationType, TargetRow, ContextRow);
	if (RelationRow == InvalidRowHandle)
	{
		RelationRow = DataStorage->CreateRelation(RelationType, TargetRow, ContextRow);
		DataStorage->AddColumn(RelationRow, FNavigationViewTag::StaticStruct());

		// The view is a scope under its context, so what a view widget is built in can find what the context's owner
		// published for it. @see SNavigationContent::GetContentForTarget
		DataStorage->SetParentScope(RelationRow, ContextRow);
	}
	
	return RelationRow;
}

bool FFindNavigationContextResult::IsValid(const ICoreProvider& DataStorage) const
{
	return DataStorage.IsRowAvailable(NavigationContext);
}

FFindNavigationContextResult FindNavigationContext(const TSharedRef<SWidget>& SourceWidget)
{
	if (ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
	{
		return FindNavigationContext(Storage, SourceWidget);
	}
	return {};
}

FFindNavigationContextResult FindNavigationContext(ICoreProvider* DataStorage, const TSharedRef<SWidget>& SourceWidget)
{
	FFindNavigationContextResult Result;

	RelationTypeHandle RelationHandle = DataStorage->FindRelationType(IUiProvider::WidgetScopeRelationName);
	if (!DataStorage->IsValidRelationType(RelationHandle))
	{
		return Result;
	}

	FindTedsMetadata(*DataStorage, SourceWidget, [DataStorage, RelationHandle, &Result](RowHandle WidgetRow)
	{
		const RowHandle ScopeRow = DataStorage->GetRelationObject(RelationHandle, WidgetRow);
		if (DataStorage->HasColumns<FNavigationViewTag>(ScopeRow))
		{
			// This is a relationship established by a navigation context row to a target row.
			FResolvedRelationResult Resolved = DataStorage->ResolveRelation(ScopeRow);
			if (Resolved.IsValid())
			{
				if (DataStorage->HasColumns<FNavigationHistoryColumn>(Resolved.Object))
				{
					Result.NavigationContext = Resolved.Object;
					Result.Target = Resolved.Subject;
					Result.NavigationView = ScopeRow;
					return ScopeRow;
				}
			}
		}
		else if (DataStorage->HasColumns<FNavigationHistoryColumn>(ScopeRow))
		{
			// A NavigationContext was found without a view. The widget exists outside of the view hierarchy.
			Result.NavigationContext = ScopeRow;
			return ScopeRow;
		}
		return InvalidRowHandle;
	});
	
	return Result;
}

TArray<FObservedTarget> FindObservedTargets(ICoreProvider* DataStorage, TFunctionRef<bool(RowHandle ContextRow)> ContextFilter, TFunctionRef<bool(RowHandle TargetRow)> TargetFilter)
{
	TArray<FObservedTarget> Result;

	const UTedsNavigationContextFactory* Factory = DataStorage ? DataStorage->FindFactory<UTedsNavigationContextFactory>() : nullptr;
	const RelationTypeHandle ViewedBy = DataStorage ? DataStorage->FindRelationType(ViewedByRelationName) : InvalidRelationTypeHandle;
	if (!Factory || ViewedBy == InvalidRelationTypeHandle)
	{
		return Result;
	}

	// Collected first, so the filters are free to read the rows and the relations can be walked.
	TArray<RowHandle> ContextRows;
	DataStorage->RunQuery(Factory->GetNavigationContextQuery(), Queries::CreateDirectQueryCallbackBinding(
		[&ContextRows](RowHandle Row, const FNavigationHistoryColumn&)
		{
			ContextRows.Add(Row);
		}));

	for (const RowHandle Context : ContextRows)
	{
		if (!ContextFilter(Context))
		{
			continue;
		}

		DataStorage->ForEachRelationByObject(ViewedBy, Context, [DataStorage, Context, &TargetFilter, &Result](RowHandle, RowHandle Target)
		{
			if (DataStorage->IsRowAvailable(Target) && TargetFilter(Target))
			{
				Result.Add({ .Target = Target, .Context = Context });
			}
		});
	}

	return Result;
}

RowHandle NavigateTo(const TSharedRef<SWidget>& SourceWidget, const FNavigateArgs& NavigationArgs)
{
	if (ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
	{
		return NavigateTo(Storage, SourceWidget, NavigationArgs);
	}
	return InvalidRowHandle;
}

RowHandle NavigateTo(ICoreProvider* DataStorage, const TSharedRef<SWidget>& SourceWidget, const FNavigateArgs& NavigationArgs)
{
	FFindNavigationContextResult Result = FindNavigationContext(DataStorage, SourceWidget);
	if (Result.IsValid(*DataStorage))
	{
		FNavigationController Controller(DataStorage, Result.NavigationContext);
		if (NavigationArgs.RelativeTo == InvalidRowHandle && DataStorage->IsRowAvailable(Result.Target))
		{
			FNavigateArgs CustomizedArgs(NavigationArgs);
			CustomizedArgs.RelativeTo = Result.Target;
			return Controller.NavigateTo(CustomizedArgs);
		}
		return Controller.NavigateTo(NavigationArgs);
	}
	
	UE_LOGF(LogTedsNavigationContext, Warning, "Could not navigate. No navigation context found in the widget tree.");
	return InvalidRowHandle;
}

FNavigationController::FNavigationController(ICoreProvider* InDataStorage, RowHandle InRow)
	: DataStorage(InDataStorage)
	, Row(InRow)
{
}

FNavigationHistoryColumn* FNavigationController::GetHistory() const
{
	if (DataStorage && DataStorage->IsRowAvailable(Row))
	{
		return DataStorage->GetColumn<FNavigationHistoryColumn>(Row);
	}
	return nullptr;
}

RowHandle FNavigationController::GetCurrentViewScopeRow() const
{
	if (const FNavigationHistoryColumn* History = GetHistory())
	{
		if (DataStorage->IsRowAvailable(History->Current))
		{
			return History->Current;
		}
	}
	return InvalidRowHandle;
}

const FNavigationViewScopeColumn* FNavigationController::GetCurrentViewScope() const
{
	const RowHandle ViewScopeRow = GetCurrentViewScopeRow();
	if (ViewScopeRow != InvalidRowHandle)
	{
		return DataStorage->GetColumn<FNavigationViewScopeColumn>(ViewScopeRow);
	}
	return nullptr;
}

RowHandle FNavigationController::NavigateTo(const FNavigateArgs& Args)
{
	if (!DataStorage)
	{
		UE_LOGF(LogTedsNavigationContext, Error, "Navigation Controller has no data storage!");
		return InvalidRowHandle;
	}

	RowHandle TargetRow = Args.TargetRow;

	if (TargetRow == InvalidRowHandle && !Args.TargetPath.IsEmpty())
	{
		TargetRow = ResolveTarget(DataStorage, Row, GetPathInfo(Args.TargetPath));
		if (TargetRow == InvalidRowHandle)
		{
			UE_LOGF(LogTedsNavigationContext, Error, "Could not get a target row from \"%ls\"", *Args.TargetPath);
			return InvalidRowHandle;
		}

		UE_LOGF(LogTedsNavigationContext, Verbose, "Found %llu for \"%ls\"", TargetRow.AsNumber(), *Args.TargetPath);
	}
	
	if (!DataStorage->IsRowAvailable(TargetRow))
	{
		UE_LOGF(LogTedsNavigationContext, Error, "Pushed an invalid target row into a navigation controller");
		return InvalidRowHandle;
	}
	
	FNavigationHistoryColumn* History = GetHistory();
	if (!History)
	{
		UE_LOGF(LogTedsNavigationContext, Error, "No history column found!");
		return InvalidRowHandle;
	}
	
	UE_LOGF(LogTedsNavigationContext, Verbose, "Navigating to target: %llu", TargetRow.AsNumber());
	
	const RowHandle CurrentScopeRow = GetCurrentViewScopeRow();
	const FNavigationViewScopeColumn* CurrentScope = GetCurrentViewScope();

	// A target can only take the place of one the scope still shows.
	if (Args.Direction == EViewDirection::InPlace && (!CurrentScope || !CurrentScope->Targets.Contains(FTedsRowHandle(Args.RelativeTo))))
	{
		UE_LOGF(LogTedsNavigationContext, Warning, "Could not navigate in place. %llu isn't in the current scope.", Args.RelativeTo.AsNumber());
		return InvalidRowHandle;
	}

	const FNavigationSubScopeColumn CurrentSubScope = [this, CurrentScope, CurrentScopeRow]
	{
		FNavigationSubScopeColumn Result;
		if (CurrentScope)
		{
			if (const FNavigationSubScopeColumn* SubScopeColumn = DataStorage->GetColumn<FNavigationSubScopeColumn>(CurrentScopeRow))
			{
				Result = *SubScopeColumn;
				Result.Normalize(CurrentScope->Targets.Num());
			}
		}
		return Result;
	}();

	TOptional<FNavigationViewScopeColumn> NextScope;

	// The target new targets are placed next to. Truncating the targets keeps everything up to it.
	FTedsRowHandle AnchorTarget;

	// Set when the target takes the place of another, which keeps every sub-scope where it is.
	bool bSwappedInPlace = false;

	const bool bTargetInScope = CurrentScope && CurrentScope->Targets.Contains(FTedsRowHandle(TargetRow));
	// A scope can be left empty by closing its last target. There is nothing to add the target beside then.
	// A target placed in another's place keeps the rest of the scope, whatever the scope behavior.
	const bool bReplaceScope = !CurrentScope || CurrentScope->Targets.IsEmpty()
		|| (Args.Direction != EViewDirection::InPlace && ResolveScopeBehavior(Args, bTargetInScope) == EScopeBehavior::Replace);

	if (bReplaceScope)
	{
		// Either there is no scope yet or it is being replaced.
		NextScope = FNavigationViewScopeColumn {
			.Targets = { FTedsRowHandle(TargetRow) },
			.CurrentTarget = { TargetRow }
		};
	}
	else if (bTargetInScope)
	{
		NextScope = FNavigationViewScopeColumn {
			.Targets = CurrentScope->Targets,
			.CurrentTarget = { TargetRow }
		};
	}
	else
	{
		AnchorTarget = [&Args, CurrentScope]
		{
			FTedsRowHandle RelativeHandle = { Args.RelativeTo };
			if (RelativeHandle != FTedsRowHandle{} && CurrentScope->Targets.Contains(RelativeHandle))
			{
				return RelativeHandle;
			}
			return CurrentScope->CurrentTarget;
		}();

		const int32 AnchorIndex = CurrentScope->Targets.Find(AnchorTarget);
		if (!ensure(AnchorIndex != INDEX_NONE))
		{
			return InvalidRowHandle;
		}

		NextScope = FNavigationViewScopeColumn {
			.CurrentTarget = { TargetRow }
		};

		switch (Args.Direction)
		{
		// TODO: the rest
		case EViewDirection::Left:
			NextScope->Targets.Reserve(CurrentScope->Targets.Num() + 1);
			NextScope->Targets.Append(CurrentScope->Targets);
			NextScope->Targets.Insert(FTedsRowHandle(TargetRow), AnchorIndex);
			break;
		case EViewDirection::InPlace:
			NextScope->Targets = CurrentScope->Targets;
			NextScope->Targets[AnchorIndex] = FTedsRowHandle(TargetRow);
			bSwappedInPlace = true;
			break;
		case EViewDirection::Right:
		default:
			NextScope->Targets.Reserve(AnchorIndex + 2);
			NextScope->Targets.Append(CurrentScope->Targets.GetData(), AnchorIndex + 1);
			NextScope->Targets.Add(FTedsRowHandle(TargetRow));
			break;
		}
	}

	auto FindNextIndex = [&NextScope](const FTedsRowHandle& Row) -> int32
	{
		return Row != FTedsRowHandle{} ? NextScope->Targets.Find(Row) : INDEX_NONE;
	};

	// Sub-scopes are carried over by target rather than index so they can be found again after the targets are updated.
	// A replaced scope starts without any, and a swapped target leaves them as they are.
	const FNavigationSubScopeColumn ExistingSubScope = bReplaceScope
		? FNavigationSubScopeColumn()
		: bSwappedInPlace
			? CurrentSubScope
			: CurrentSubScope.Remapped(CurrentScope->Targets, NextScope->Targets, AnchorTarget);

	const int32 TargetIndex = FindNextIndex(FTedsRowHandle(TargetRow));
	// A swapped target now holds the slot of the one it replaced, which is no longer in the scope to be found.
	const int32 RelativeToIndex = bSwappedInPlace ? TargetIndex : FindNextIndex(FTedsRowHandle(Args.RelativeTo));
	const int32 CurrentTargetIndex = CurrentScope ? FindNextIndex(CurrentScope->CurrentTarget) : INDEX_NONE;

	const FNavigationSubScopeColumn NextSubScope = ResolveSubScope(Args.SubScopeMode, ExistingSubScope, TargetIndex, RelativeToIndex, CurrentTargetIndex, NextScope->Targets.Num());

	if (CurrentScope && CurrentScope->CurrentTarget == TargetRow && CurrentScope->Targets == NextScope->Targets
		&& NextSubScope == CurrentSubScope)
	{
		UE_LOGF(LogTedsNavigationContext, Verbose, "  Target already selected.");
		// No need to do anything, that view is already selected
		return History->Current;
	}

	return PushViewScope(MoveTemp(NextScope.GetValue()), NextSubScope);
}

RowHandle FNavigationController::CloseTarget(RowHandle TargetRow)
{
	if (!DataStorage)
	{
		UE_LOGF(LogTedsNavigationContext, Error, "Navigation Controller has no data storage!");
		return InvalidRowHandle;
	}

	// Dropped first, so anything refreshing from the change below already finds it gone.
	if (const RelationTypeHandle ViewedBy = DataStorage->FindRelationType(ViewedByRelationName); ViewedBy != InvalidRelationTypeHandle)
	{
		DataStorage->DestroyRelation(ViewedBy, TargetRow, Row);
	}

	const FNavigationViewScopeColumn* CurrentScope = GetCurrentViewScope();
	const int32 RemovedIndex = CurrentScope ? CurrentScope->Targets.Find(FTedsRowHandle(TargetRow)) : INDEX_NONE;
	if (RemovedIndex == INDEX_NONE)
	{
		// Nothing shown changes, but anything listing what the context views does.
		BroadcastChange();
		return GetCurrentViewScopeRow();
	}

	FNavigationViewScopeColumn NextScope = {
		.Targets = CurrentScope->Targets,
		.CurrentTarget = CurrentScope->CurrentTarget
	};
	NextScope.Targets.RemoveAt(RemovedIndex);

	if (NextScope.CurrentTarget == TargetRow)
	{
		// The target to the left takes over, or the one that moved into its place when it was first.
		NextScope.CurrentTarget = NextScope.Targets.IsEmpty()
			? FTedsRowHandle()
			: NextScope.Targets[FMath::Max(RemovedIndex - 1, 0)];
	}

	// Each sub-scope loses the removed target and shifts past it.
	FNavigationSubScopeColumn NextSubScope;
	if (const FNavigationSubScopeColumn* SubScope = DataStorage->GetColumn<FNavigationSubScopeColumn>(GetCurrentViewScopeRow()))
	{
		for (FNavigationSubScopeItem Item : SubScope->Items)
		{
			Item.Start -= RemovedIndex < Item.Start ? 1 : 0;
			Item.End -= RemovedIndex <= Item.End ? 1 : 0;
			NextSubScope.Items.Add(Item);
		}
		NextSubScope.Normalize(NextScope.Targets.Num());
	}

	return PushViewScope(MoveTemp(NextScope), NextSubScope);
}

RowHandle FNavigationController::PushViewScope(FNavigationViewScopeColumn&& NextScope, const FNavigationSubScopeColumn& NextSubScope)
{
	FNavigationHistoryColumn* History = GetHistory();
	if (!History)
	{
		UE_LOGF(LogTedsNavigationContext, Error, "No history column found!");
		return InvalidRowHandle;
	}

	const TableHandle ViewScopeTable = DataStorage->FindTable(ViewScopeTableName);
	if (ViewScopeTable == InvalidTableHandle)
	{
		UE_LOGF(LogTedsNavigationContext, Error, "No view scope table found!");
		return InvalidRowHandle;
	}
	
	RowHandle NewViewScopeRow = DataStorage->AddRow(ViewScopeTable);
	if (FNavigationViewScopeColumn* ViewScope = DataStorage->GetColumn<FNavigationViewScopeColumn>(NewViewScopeRow))
	{
		*ViewScope = MoveTemp(NextScope);
		
		UE_LOGF(LogTedsNavigationContext, VeryVerbose, "Creating view scope %llu. Current: %llu", NewViewScopeRow.AsNumber(), ViewScope->CurrentTarget.AsNumber());
	}

	if (!NextSubScope.Items.IsEmpty())
	{
		DataStorage->AddColumn(NewViewScopeRow, FNavigationSubScopeColumn(NextSubScope));
	}
	
	const RowHandle PreviousViewScopeRow = History->Current;

	if (PreviousViewScopeRow != InvalidRowHandle)
	{
		// Clean up any "next" history items.
		const int32 TruncatedCount = RemoveLinkedRows(*DataStorage, PreviousViewScopeRow, {
			.Directions = ELinkDirectionSet::Next,
			.bIncludeStartRow = false
		});
	
		if (TruncatedCount > 0)
		{
			UE_LOGF(LogTedsNavigationContext, VeryVerbose, "Truncated %i forward view scope(s)", TruncatedCount);
		}
	}
	
	// Splice the new scope in after the one it was navigated from.
	if (FNavigationHistoryLinkColumn* NewLink = DataStorage->GetColumn<FNavigationHistoryLinkColumn>(NewViewScopeRow))
	{
		NewLink->Previous = PreviousViewScopeRow;
		NewLink->Next = InvalidRowHandle;
	}
	if (PreviousViewScopeRow != InvalidRowHandle)
	{
		if (FNavigationHistoryLinkColumn* PreviousLink = DataStorage->GetColumn<FNavigationHistoryLinkColumn>(PreviousViewScopeRow))
		{
			PreviousLink->Next = NewViewScopeRow;
		}
	}

	// Re-fetch rather than reusing the column from before the row was added and the truncated ones were
	// removed, since a structural change can move a column's address.
	History = GetHistory();
	if (!History)
	{
		UE_LOGF(LogTedsNavigationContext, Error, "History column disappeared while navigating!");
		return InvalidRowHandle;
	}

	History->Current = NewViewScopeRow;
	++History->HistoryLength;

	BroadcastChange();
	
	return NewViewScopeRow;
}

EScopeBehavior FNavigationController::ResolveScopeBehavior(const FNavigateArgs& Args, bool bTargetInScope) const
{
	if (Args.ScopeBehavior.IsSet())
	{
		return Args.ScopeBehavior.GetValue();
	}

	// The closest config with an opinion wins: on the context row, or on a scope above it. Within one config, the specific
	// behavior beats the default.
	auto GetSpecific = [bTargetInScope](const FNavigationContextConfigColumn& Config) -> const TOptional<EScopeBehavior>&
	{
		return bTargetInScope ? Config.InternalScopeBehavior : Config.ExternalScopeBehavior;
	};

	if (const FNavigationContextConfigColumn* Config = FindScopeColumn<FNavigationContextConfigColumn>(*DataStorage, Row,
		[&GetSpecific](const FNavigationContextConfigColumn& Candidate)
		{
			return GetSpecific(Candidate).IsSet() || Candidate.DefaultScopeBehavior.IsSet();
		}))
	{
		const TOptional<EScopeBehavior>& Specific = GetSpecific(*Config);
		return Specific.IsSet() ? Specific.GetValue() : Config->DefaultScopeBehavior.GetValue();
	}

	return bTargetInScope ? GetInternalScopeBehavior() : GetExternalScopeBehavior();
}

TOptional<EScopeBehavior> FNavigationController::ResolveBreadcrumbScopeBehavior() const
{
	if (DataStorage)
	{
		if (const FNavigationContextConfigColumn* Config = FindScopeColumn<FNavigationContextConfigColumn>(*DataStorage, Row,
			[](const FNavigationContextConfigColumn& Candidate) { return Candidate.BreadcrumbScopeBehavior.IsSet(); }))
		{
			return Config->BreadcrumbScopeBehavior;
		}
	}

	return GetBreadcrumbScopeBehavior();
}

bool FNavigationController::CanGoBack() const
{
	RowHandle CurrentViewScope = GetCurrentViewScopeRow();
	if (CurrentViewScope != InvalidRowHandle)
	{
		if (const FNavigationHistoryLinkColumn* Column = DataStorage->GetColumn<FNavigationHistoryLinkColumn>(CurrentViewScope))
		{
			return Column->Previous != InvalidRowHandle;
		} 
	}
	return false;
}

bool FNavigationController::CanGoForward() const
{
	RowHandle CurrentViewScope = GetCurrentViewScopeRow();
	if (CurrentViewScope != InvalidRowHandle)
	{
		if (const FNavigationHistoryLinkColumn* Column = DataStorage->GetColumn<FNavigationHistoryLinkColumn>(CurrentViewScope))
		{
			return Column->Next != InvalidRowHandle;
		} 
	}
	return false;
}

RowHandle FNavigationController::GoBack()
{
	return ShiftHistory(ELinkDirection::Previous);
}

RowHandle FNavigationController::GoForward()
{
	return ShiftHistory(ELinkDirection::Next);
}

RowHandle FNavigationController::ShiftHistory(ELinkDirection Direction)
{
	if (!DataStorage)
	{
		UE_LOGF(LogTedsNavigationContext, Error, "Navigation Controller has no data storage!");
		return InvalidRowHandle;
	}
	
	RowHandle CurrentHistory = GetCurrentViewScopeRow();
	if (CurrentHistory == InvalidRowHandle)
	{
		return InvalidRowHandle;
	}

	const RowHandle AdjacentViewScopeRow = GetLinkedRow(*DataStorage, CurrentHistory, Direction);
	if (AdjacentViewScopeRow == InvalidRowHandle)
	{
		return InvalidRowHandle;
	}

	FNavigationHistoryColumn* History = GetHistory();
	if (!History)
	{
		return InvalidRowHandle;
	}

	History->Current = AdjacentViewScopeRow;
	// Shift history length in sequence.
	History->HistoryLength += Direction == ELinkDirection::Next ? 1 : -1;
	
	BroadcastChange();

	return AdjacentViewScopeRow;
}

void FNavigationController::BroadcastChange()
{
	if (!DataStorage)
	{
		UE_LOGF(LogTedsNavigationContext, Error, "Navigation Controller has no data storage!");
		return;
	}

	if (FOnNavigationRowChangedColumn* OnRowChangedColumn = DataStorage->GetColumn<FOnNavigationRowChangedColumn>(Row))
	{
		// Ensure the delegate stays alive while being processed
		const TSharedRef<FOnRowChanged> OnRowChanged = OnRowChangedColumn->OnRowChanged;
		OnRowChanged->Broadcast(Row);
	}
}

}
