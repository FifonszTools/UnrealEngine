// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AccessSpecifier/VerseAccessUtil.h"

#include "AccessSpecifier/VerseAccessPreview.h"
#include "Columns/EntityIdentificationColumns.h"
#include "Columns/VerseAccessSpecifierColumns.h"
#include "Containers/VersePath.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h" // FTypedElementUObjectColumn
#include "Elements/Columns/TypedElementTypeInfoColumns.h" // FTypedElementClassTypeInfoColumn
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Framework/TypedElementQueryContext.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Factories/TedsEditorHierarchyFactory.h"
#include "HAL/IConsoleManager.h"
#include "ISolarisEditorModule.h"
#include "MetaDataOutliner/EntityMetaDataOutlinerIntegration.h"
#include "Misc/Optional.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "SceneGraphEditorUtil.h"
#include "TedsVersePathRegistry.h"
#include "uLang/SourceProject/VerseVersion.h"
#include "UObject/Class.h"
#include "Verse/VerseFieldPath.h"
#include "VerseFields/VerseFieldsAPI.h"

DEFINE_LOG_CATEGORY_STATIC(LogVerseAccessUtil, Log, All);

#define LOCTEXT_NAMESPACE "VerseAccessUtil"

namespace UE::EntityEditor::AccessSpecifier::Private
{
	// Projects at or above this Verse version get access specifiers enforced in editor workflows.
	static constexpr uint32 AccessSpecifierEnforcementVerseVersion = ::Verse::Version::V2;

	static int32 GEnforceAccessSpecifierVisibility = -1;
	static FAutoConsoleVariableRef CVarEnforceAccessSpecifierVisibility(
		TEXT("Verse.EnforceAccessSpecifierVisibility"),
		GEnforceAccessSpecifierVisibility,
		TEXT("Enforcement of Verse access specifiers in editor workflows.\n")
		TEXT("-1: on when the current Verse project's language version supports it (default)\n")
		TEXT(" 0: off\n")
		TEXT(" 1: on"),
		ECVF_Default);

	// Derives enforcement from its inputs. Readers use the published FVerseAccessSpecifierEnforcementColumn instead, since this takes
	// module manager locks and they run per row.
	static bool ComputeAccessSpecifiersEnforced()
	{
		if (GEnforceAccessSpecifierVisibility >= 0)
		{
			return GEnforceAccessSpecifierVisibility > 0;
		}
		return ISolarisEditorModule::IsModuleLoaded()
			&& ISolarisEditorModule::Get().GetCurrentProject().VerseVersion >= AccessSpecifierEnforcementVerseVersion;
	}

	// The provider, or null when the TedsVersePathRegistry module isn't running, in which case access checks are skipped and allowed.
	// That is warned about once rather than on every query.
	static const UE::Editor::DataStorage::IVerseAccessSpecifierProvider* GetProvider()
	{
		using namespace UE::Editor::DataStorage;

		const IVerseAccessSpecifierProvider* Provider = GetVerseAccessSpecifierProvider();
		static bool bWarnedMissingProvider = false;
		if (Provider == nullptr && !bWarnedMissingProvider)
		{
			bWarnedMissingProvider = true;
			UE_LOGF(LogVerseAccessUtil, Warning, "No Verse access provider is running, so Verse access specifiers aren't checked.");
		}
		return Provider;
	}

	// Whether the editor allows (fail open) or denies (fail closed) an access query the provider couldn't answer.
	static constexpr bool bFailOpen = true;

	// The provider's decision, or for a query it couldn't answer, the decision bFailOpen picks. OwnClass is what an allowed value is shown as.
	static UE::Editor::DataStorage::FVerseAccessDecision ApplyFailurePolicy(
		const UE::Editor::DataStorage::FVerseAccessResult& Result,
		const UClass* OwnClass = nullptr)
	{
		using namespace UE::Editor::DataStorage;

		if (const FVerseAccessDecision* Decision = Result.TryGetValue())
		{
			return *Decision;
		}

		const FVerseAccessError& Error = Result.GetError();
		UE_LOGF(LogVerseAccessUtil, Verbose, "The Verse access provider couldn't answer a query (%ls, row %" UINT64_FMT "), so it is %ls.",
			Error.Reason == EVerseAccessError::ScopeUnresolved ? TEXT("scope unresolved") : TEXT("target unresolved"),
			Error.SubjectRow.AsNumber(),
			bFailOpen ? TEXT("allowed") : TEXT("denied"));
		return bFailOpen
			? FVerseAccessDecision{ .bAllowed = true, .VisibleClass = OwnClass }
			: FVerseAccessDecision{ .Denial = FVerseAccessDenial{ .SubjectRow = Error.SubjectRow } };
	}

	// The Verse path row of Class, or InvalidRowHandle when it has none, which the provider reports as unresolved.
	static UE::Editor::DataStorage::RowHandle FindClassVersePathRow(UE::Editor::DataStorage::ICoreProvider& Storage, const UClass* Class)
	{
		using namespace UE::Editor::DataStorage;

		if (!ensure(Class))
		{
			return InvalidRowHandle;
		}

		const TValueOrError<FTedsRowHandle, UE::UnifiedError::FError> ClassRow = ResolveClassVersePathRow(Storage, *Class);
		if (!ensureMsgf(ClassRow.HasValue(), TEXT("Class %s has no Verse path!"), *Class->GetName()))
		{
			return InvalidRowHandle;
		}
		return ClassRow.GetValue();
	}

	using FProviderClassQuery = UE::Editor::DataStorage::FVerseAccessResult (UE::Editor::DataStorage::IVerseAccessSpecifierProvider::*)(
		UE::Editor::DataStorage::ICoreProvider&,
		UE::Editor::DataStorage::RowHandle,
		UE::Editor::DataStorage::RowHandle) const;

	// Asks Provider's Query about Class's Verse path row.
	static UE::Editor::DataStorage::FVerseAccessResult QueryClassAccess(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		const UE::Editor::DataStorage::IVerseAccessSpecifierProvider& Provider,
		UE::Editor::DataStorage::RowHandle ScopeVersePathRow,
		const UClass* Class,
		FProviderClassQuery Query)
	{
		using namespace UE::Editor::DataStorage;

		// Without a scope the provider can't answer, so skip the class lookup and its ensures.
		const RowHandle ClassRow = ScopeVersePathRow != InvalidRowHandle ? FindClassVersePathRow(Storage, Class) : InvalidRowHandle;
		return (Provider.*Query)(Storage, ScopeVersePathRow, ClassRow);
	}

	// ValueRow's own class, or null when it names none.
	static const UClass* GetValueClass(UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle ValueRow)
	{
		if (const FTypedElementClassTypeInfoColumn* Column = Storage.GetColumn<FTypedElementClassTypeInfoColumn>(ValueRow))
		{
			return Column->TypeInfo.Get();
		}
		if (const FTypedElementUObjectColumn* ObjectColumn = Storage.GetColumn<FTypedElementUObjectColumn>(ValueRow))
		{
			if (const UObject* Object = ObjectColumn->Object.Get())
			{
				return Object->GetClass();
			}
		}
		return nullptr;
	}
}

FText UE::EntityEditor::AccessSpecifier::DescribeAccessDenial(
	UE::Editor::DataStorage::ICoreProvider& Storage,
	const UE::Editor::DataStorage::FVerseAccessDecision& Decision)
{
	using namespace UE::Editor::DataStorage;

	if (Decision.bAllowed)
	{
		return FText::GetEmpty();
	}

	if (const IVerseAccessSpecifierProvider* Provider = Private::GetProvider())
	{
		FText Reason = Provider->DescribeDenial(Storage, Decision.Denial);
		if (Decision.Denial.AncestorRow == InvalidRowHandle)
		{
			return Reason;
		}

		// The reason is about the ancestor's field, not the target's
		return FText::Format(LOCTEXT("DeniedByAncestor", "An ancestor is hidden: {0}"), MoveTemp(Reason));
	}

	// Without a provider, only CanInheritClassFromScope's own <final> check denies.
	if (Decision.Denial.Reason == EVerseAccessDenial::Final)
	{
		return FText::Format(LOCTEXT("FinalNotInheritable", "'{0}' is final, so it cannot be inherited from."),
			FText::FromString(GetVersePathStringForRow(Storage, Decision.Denial.SubjectRow).GetValueOr(FString())));
	}
	return FText::GetEmpty();
}

UE::Editor::DataStorage::FVerseAccessDecision UE::EntityEditor::AccessSpecifier::CanReadClassFromScope(
	UE::Editor::DataStorage::ICoreProvider& Storage,
	UE::Editor::DataStorage::RowHandle ScopeVersePathRow,
	const UClass* Class)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AccessSpecifier::CanReadClassFromScope);

	using namespace UE::Editor::DataStorage;

	const IVerseAccessSpecifierProvider* Provider = Private::GetProvider();
	if (!AreAccessSpecifiersEnforced(Storage) || Provider == nullptr)
	{
		return FVerseAccessDecision{ .bAllowed = true };
	}
	return Private::ApplyFailurePolicy(
		Private::QueryClassAccess(Storage, *Provider, ScopeVersePathRow, Class, &IVerseAccessSpecifierProvider::CanRead));
}

UE::Editor::DataStorage::FVerseAccessDecision UE::EntityEditor::AccessSpecifier::CanConstructClassFromScope(
	UE::Editor::DataStorage::ICoreProvider& Storage,
	UE::Editor::DataStorage::RowHandle ScopeVersePathRow,
	const UClass* ClassToConstruct)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AccessSpecifier::CanConstructClassFromScope);

	using namespace UE::Editor::DataStorage;

	const IVerseAccessSpecifierProvider* Provider = Private::GetProvider();
	if (!AreAccessSpecifiersEnforced(Storage) || Provider == nullptr)
	{
		return FVerseAccessDecision{ .bAllowed = true };
	}
	return Private::ApplyFailurePolicy(
		Private::QueryClassAccess(Storage, *Provider, ScopeVersePathRow, ClassToConstruct, &IVerseAccessSpecifierProvider::CanConstruct));
}

UE::Editor::DataStorage::FVerseAccessDecision UE::EntityEditor::AccessSpecifier::CanInheritClassFromScope(
	UE::Editor::DataStorage::ICoreProvider& Storage,
	UE::Editor::DataStorage::RowHandle ScopeVersePathRow,
	const UClass* SuperClass)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AccessSpecifier::CanInheritClassFromScope);

	using namespace UE::Editor::DataStorage;

	FVerseAccessDecision Decision{ .bAllowed = true };
	const IVerseAccessSpecifierProvider* Provider = Private::GetProvider();
	if (AreAccessSpecifiersEnforced(Storage) && Provider != nullptr)
	{
		const FVerseAccessResult Result =
			Private::QueryClassAccess(Storage, *Provider, ScopeVersePathRow, SuperClass, &IVerseAccessSpecifierProvider::CanInherit);
		if (Result.HasValue())
		{
			return Result.GetValue();
		}
		Decision = Private::ApplyFailurePolicy(Result);
	}

	// The provider didn't answer. <final> is a language rule rather than an access specifier, so it holds regardless.
	if (SuperClass != nullptr)
	{
		const RowHandle ClassRow = ResolveClassVersePathRow(Storage, *SuperClass).GetValueOr(FTedsRowHandle{});
		if (HasVersePathFlag(Storage, ClassRow, EVersePathFlag::Final).GetValueOr(false))
		{
			return FVerseAccessDecision{
				.Denial = FVerseAccessDenial{ .Reason = EVerseAccessDenial::Final, .SubjectRow = ClassRow, .Verb = EVerseAccessVerb::Construct } };
		}
	}
	return Decision;
}

UE::Editor::DataStorage::FVerseAccessDecision UE::EntityEditor::AccessSpecifier::CanReadValueFieldFromScope(
	UE::Editor::DataStorage::ICoreProvider& Storage,
	UE::Editor::DataStorage::RowHandle ScopeVersePathRow,
	UE::Editor::DataStorage::RowHandle ValueRow,
	EVisibleAs VisibleAs)
{
	using namespace UE::Editor::DataStorage;

	// Allowed as its own class. Only VisibleClass is set, since VisibleTypeRow must be a TypeInfo row and ValueRow isn't one.
	if (!AreAccessSpecifiersEnforced(Storage) || !UE::EntityEditor::VerseFields::IsEnabled())
	{
		return FVerseAccessDecision{ .bAllowed = true, .VisibleClass = Private::GetValueClass(Storage, ValueRow) };
	}

	// Without a scope there is nothing to check the value against. Asking the provider anyway could show it as a supertype.
	const IVerseAccessSpecifierProvider* Provider = Private::GetProvider();
	if (ScopeVersePathRow == InvalidRowHandle || Provider == nullptr)
	{
		return FVerseAccessDecision{ .bAllowed = true, .VisibleClass = Private::GetValueClass(Storage, ValueRow) };
	}

	// Shared with FieldAccessUtil.cpp so both pick the same Field row when a value has more than one.
	const RowHandle FieldRow = UE::EntityEditor::VerseFields::FindFieldRowForValue(Storage, ValueRow);
	if (FieldRow == InvalidRowHandle)
	{
		// Legacy/non-verse values have no Verse field, so no access rule governs them.
		return FVerseAccessDecision{ .bAllowed = true, .VisibleClass = Private::GetValueClass(Storage, ValueRow) };
	}

	const FVerseAccessResult Result = Provider->CanRead(Storage, ScopeVersePathRow, FieldRow);
	if (Result.HasError())
	{
		return Private::ApplyFailurePolicy(Result, Private::GetValueClass(Storage, ValueRow));
	}

	// Only the provider limits a value to a supertype, and it always names the type row when it does.
	const FVerseAccessDecision& Decision = Result.GetValue();
	if (Decision.bAllowed && Decision.VisibleTypeRow != InvalidRowHandle)
	{
		// A supertype with no class to present the value as can't be shown at all, and a caller that needs the value's own class can't use one.
		if (Decision.VisibleClass == nullptr
			|| (VisibleAs == EVisibleAs::OwnClass && Decision.VisibleClass != Private::GetValueClass(Storage, ValueRow)))
		{
			return FVerseAccessDecision{ .Denial = FVerseAccessDenial{ .SubjectRow = FieldRow } };
		}
	}
	return Decision;
}

UE::Editor::DataStorage::FVerseAccessDecision UE::EntityEditor::AccessSpecifier::CanReadPropertyFromScope(
	UE::Editor::DataStorage::ICoreProvider& Storage,
	FTedsRowHandle ScopeVersePathRow,
	const FProperty& Property)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(AccessSpecifier::CanReadPropertyFromScope);

	using namespace UE::Editor::DataStorage;

	const IVerseAccessSpecifierProvider* Provider = Private::GetProvider();
	if (!AreAccessSpecifiersEnforced(Storage) || Provider == nullptr)
	{
		return FVerseAccessDecision{ .bAllowed = true };
	}

	const UE::Core::FVersePath FieldPath = UE::VersePathRegistry::GetFieldVersePath(Property);
	const FTedsRowHandle FieldRow = FieldPath.IsValid()
		? ResolveVersePathRow(Storage, FieldPath.ToString()).GetValueOr(FTedsRowHandle{})
		: FTedsRowHandle{};
	if (FieldRow == FTedsRowHandle{})
	{
		return FVerseAccessDecision{ .bAllowed = true };
	}
	return Private::ApplyFailurePolicy(Provider->CanRead(Storage, ScopeVersePathRow, FieldRow));
}

UE::Editor::DataStorage::FVerseAccessDecision UE::EntityEditor::AccessSpecifier::CanReachValueFieldFromScope(
	UE::Editor::DataStorage::ICoreProvider& Storage,
	FTedsRowHandle EditingContextRow,
	FTedsRowHandle ValueRow,
	EVisibleAs VisibleAs,
	FTedsRowHandle ScopeVersePathRowOverride)
{
	using namespace UE::Editor::DataStorage;

	if (!AreAccessSpecifiersEnforced(Storage, EditingContextRow))
	{
		return FVerseAccessDecision{ .bAllowed = true };
	}

	// The editing scope root is what's being edited, so it's reachable from its own scope even though the field holding it
	// is declared outside it. The ancestor walk below stops at the same boundary.
	const RowHandle ScopeRootRow = SceneGraphEditorUtil::ResolveEditingScopeRootRow(Storage, EditingContextRow, ValueRow);
	if (ScopeRootRow == ValueRow)
	{
		return FVerseAccessDecision{ .bAllowed = true };
	}

	// The override replaces the editing scope the row belongs to.
	const FTedsRowHandle ScopeVerseRow = ScopeVersePathRowOverride != FTedsRowHandle{}
		? ScopeVersePathRowOverride
		: FTedsRowHandle(SceneGraphEditorUtil::ResolveEditingScopeVerseRow(Storage, EditingContextRow, ValueRow));

	// The value's own field has to be readable before its pathway is worth walking.
	const FVerseAccessDecision ValueDecision = CanReadValueFieldFromScope(Storage, ScopeVerseRow, ValueRow, VisibleAs);
	if (!ValueDecision.bAllowed)
	{
		return ValueDecision;
	}

	const IVerseAccessSpecifierProvider* Provider = Private::GetProvider();
	const FHierarchyHandle ObjectHierarchy = Storage.FindHierarchyByName(UTedsEditorHierarchyFactory::EditorObjectHierarchyName);
	if (Provider == nullptr || !Storage.IsValidHierarchyHandle(ObjectHierarchy))
	{
		return ValueDecision;
	}

	// Every ancestor below ValueRow's scope root shares ValueRow's editing scope (for example inside a prefab opened for edit in place), so the
	// walk reuses that scope and stops at the root.
	for (RowHandle Ancestor = Storage.GetParentRow(ObjectHierarchy, ValueRow);
		Ancestor != InvalidRowHandle && Ancestor != ScopeRootRow;
		Ancestor = Storage.GetParentRow(ObjectHierarchy, Ancestor))
	{
		const RowHandle AncestorFieldRow = UE::EntityEditor::VerseFields::FindFieldRowForValue(Storage, Ancestor);
		if (AncestorFieldRow == InvalidRowHandle)
		{
			continue;
		}

		// An ancestor only has to be visible at all to form a pathway, so even one shown as a supertype passes. Ancestors skip the failure
		// policy: one the provider cannot answer for blocks the pathway.
		const FVerseAccessResult AncestorResult = Provider->CanRead(Storage, ScopeVerseRow, AncestorFieldRow);
		if (AncestorResult.HasError())
		{
			return FVerseAccessDecision{ .Denial = FVerseAccessDenial{ .SubjectRow = AncestorFieldRow, .AncestorRow = Ancestor } };
		}
		if (!AncestorResult.GetValue().bAllowed)
		{
			FVerseAccessDecision AncestorDecision = AncestorResult.GetValue();
			AncestorDecision.Denial.AncestorRow = Ancestor;
			return AncestorDecision;
		}
	}

	return ValueDecision;
}

namespace UE::EntityEditor::AccessSpecifier::Private
{
	// The class the editing scope can read the value as, or the preview's when it's a superclass of that. ValueClass stands in for a decision with no class.
	// Null when EditingScopeDecision is denied.
	static const UClass* GetReadableClass(
		const UE::Editor::DataStorage::FVerseAccessDecision& EditingScopeDecision,
		const UE::Editor::DataStorage::FVerseAccessDecision* NarrowingPreviewDecision,
		const UClass* ValueClass)
	{
		if (!EditingScopeDecision.bAllowed)
		{
			return nullptr;
		}

		const UClass* EditingScopeClass = EditingScopeDecision.VisibleClass ? EditingScopeDecision.VisibleClass : ValueClass;
		if (NarrowingPreviewDecision == nullptr || !NarrowingPreviewDecision->bAllowed)
		{
			return EditingScopeClass;
		}

		// A preview can show less than the editing scope can read, but never more
		const UClass* PreviewClass = NarrowingPreviewDecision->VisibleClass ? NarrowingPreviewDecision->VisibleClass : ValueClass;
		return EditingScopeClass && PreviewClass && EditingScopeClass->IsChildOf(PreviewClass) ? PreviewClass : EditingScopeClass;
	}

	// Class, or its nearest superclass, that the editing scope and PreviewVerseRow when set can both read. Null when none is.
	static const UClass* FindNearestReadableClass(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		const UClass* Class,
		FTedsRowHandle EditingScopeVerseRow,
		FTedsRowHandle PreviewVerseRow)
	{
		const bool bIsPreviewActive = PreviewVerseRow != FTedsRowHandle{};
		auto IsReadable = [&Storage, EditingScopeVerseRow, PreviewVerseRow, bIsPreviewActive](const UClass* CandidateClass) -> bool
		{
			return CanReadClassFromScope(Storage, EditingScopeVerseRow, CandidateClass).bAllowed
				&& (!bIsPreviewActive || CanReadClassFromScope(Storage, PreviewVerseRow, CandidateClass).bAllowed);
		};

		while (Class && !IsReadable(Class))
		{
			Class = Class->GetSuperClass();
		}
		return Class;
	}
}

const UClass* UE::EntityEditor::AccessSpecifier::FindCommonReadableClass(
	UE::Editor::DataStorage::ICoreProvider& Storage,
	FTedsRowHandle EditingContextRow,
	TConstArrayView<FTedsRowHandle> EntityOrComponentRows,
	const FVerseAccessPreviewColumn& AccessPreview)
{
	using namespace UE::Editor::DataStorage;

	const UClass* CommonReadableClass = nullptr;
	// Set when the common base is neither of the classes it came from.
	bool bCommonBaseMayBeUnreadable = false;
	bool bAnyVisibleToPreview = false;
	FTedsRowHandle EditingScopeVerseRow;
	for (FTedsRowHandle EntityOrComponentRow : EntityOrComponentRows)
	{
		EditingScopeVerseRow = UE::SceneGraphEditorUtil::ResolveEditingScopeVerseRow(Storage, EditingContextRow, EntityOrComponentRow);
		const FVerseAccessDecision EditingScopeDecision = CanReadValueFieldFromScope(Storage, EditingScopeVerseRow, EntityOrComponentRow, EVisibleAs::Supertype);
		TOptional<FVerseAccessDecision> NarrowingPreviewDecision;
		if (AccessPreview.HidesInaccessibleContent())
		{
			NarrowingPreviewDecision = GetAccessPreviewDecision(Storage, EditingContextRow, EntityOrComponentRow, AccessPreview);
			bAnyVisibleToPreview = bAnyVisibleToPreview || NarrowingPreviewDecision->bAllowed;
		}

		const UClass* ReadableClass = Private::GetReadableClass(EditingScopeDecision, NarrowingPreviewDecision.GetPtrOrNull(),
			Private::GetValueClass(Storage, EntityOrComponentRow));
		if (ReadableClass == nullptr)
		{
			return nullptr;
		}
		if (CommonReadableClass)
		{
			// FindCommonBase takes non-const classes but doesn't change them.
			const UClass* CommonBase = UClass::FindCommonBase(const_cast<UClass*>(CommonReadableClass), const_cast<UClass*>(ReadableClass));
			bCommonBaseMayBeUnreadable = bCommonBaseMayBeUnreadable || (CommonBase != CommonReadableClass && CommonBase != ReadableClass);
			CommonReadableClass = CommonBase;
		}
		else
		{
			CommonReadableClass = ReadableClass;
		}
	}

	if (bCommonBaseMayBeUnreadable)
	{
		// Any row's Verse path will do, since the rows share an editing scope. A preview that can see none of them is ignored, as
		// GetReadableClass does for one.
		CommonReadableClass = Private::FindNearestReadableClass(Storage, CommonReadableClass, EditingScopeVerseRow,
			bAnyVisibleToPreview ? AccessPreview.PreviewVerseRow : FTedsRowHandle{});
	}
	return CommonReadableClass;
}

UE::Editor::DataStorage::Queries::TConstQueryFunction<bool> UE::EntityEditor::AccessSpecifier::MakeHierarchyAccessFilter(
	UE::Editor::DataStorage::ICoreProvider& Storage,
	FTedsRowHandle EditingContextRow)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::Queries;

	return BuildConstQueryFunction<bool>([&Storage, EditingContextRow](TConstQueryContext<CurrentRowInfo> Context) -> bool
	{
		const RowHandle Row = Context.GetCurrentRow();

		// Only entities, components, the placeholders of removed ones and the rows of unloaded entities have access to check
		if (!Storage.HasColumns<FEntityComponentTag>(Row)
			&& !Storage.HasColumns<FEntityTag>(Row)
			&& !Storage.HasColumns<FPrefabRemovedEntityTag>(Row)
			&& !Storage.HasColumns<FPrefabRemovedComponentColumn>(Row)
			&& !UE::EntityEditor::MetaDataOutliner::IsMetaDataRow(Storage, Row))
		{
			return true;
		}

		// A row is reachable only when the rows above it are visible too
		const FTedsRowHandle ScopeRow = EditingContextRow != FTedsRowHandle{} ? EditingContextRow : FTedsRowHandle(Scope::GetCurrentScope());
		if (!CanReachValueFieldFromScope(Storage, ScopeRow, Row, EVisibleAs::OwnClass).bAllowed)
		{
			return false;
		}

		const TValueOrError<FVerseAccessPreviewColumn, UE::UnifiedError::FError> AccessPreview = GetAccessPreview(Storage, ScopeRow);
		return !AccessPreview.HasValue()
			|| AccessPreview.GetValue().Visualization != EVerseAccessPreviewVisualization::Preview
			|| GetAccessPreviewDecision(Storage, ScopeRow, Row, AccessPreview.GetValue()).bAllowed;
	});
}

bool UE::EntityEditor::AccessSpecifier::AreAccessSpecifiersEnforced(
	UE::Editor::DataStorage::ICoreProvider& Storage,
	FTedsRowHandle ScopeRow)
{
	using namespace UE::Editor::DataStorage;

	const RowHandle LookupScopeRow = Storage.IsRowAvailable(ScopeRow) ? ScopeRow : Storage.GetRootScope();
	if (const FVerseAccessSpecifierEnforcementColumn* Enforcement = Storage.GetScopeData<FVerseAccessSpecifierEnforcementColumn>(LookupScopeRow))
	{
		return Enforcement->bEnforced;
	}
	// Nothing published yet, such as during startup
	return Private::ComputeAccessSpecifiersEnforced();
}

bool UE::EntityEditor::AccessSpecifier::PublishAccessSpecifierEnforcement(UE::Editor::DataStorage::ICoreProvider& Storage)
{
	using namespace UE::Editor::DataStorage;

	const RowHandle RootScope = Storage.GetRootScope();
	const bool bEnforced = Private::ComputeAccessSpecifiersEnforced();

	// Every write bumps the scope data version, which readers refresh on, so only write when the value flips
	const FVerseAccessSpecifierEnforcementColumn* Published = Storage.GetScopeData<FVerseAccessSpecifierEnforcementColumn>(RootScope);
	if (Published != nullptr && Published->bEnforced == bEnforced)
	{
		return false;
	}

	FVerseAccessSpecifierEnforcementColumn Enforcement;
	Enforcement.bEnforced = bEnforced;
	Storage.SetScopeData<FVerseAccessSpecifierEnforcementColumn>(RootScope, MoveTemp(Enforcement));
	return true;
}

#undef LOCTEXT_NAMESPACE
