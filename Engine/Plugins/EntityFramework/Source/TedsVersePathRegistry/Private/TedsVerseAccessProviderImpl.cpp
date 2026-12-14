// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TedsVerseAccessProviderImpl.h"

#include "Algo/Reverse.h"
#include "Containers/Set.h"
#include "Containers/StringFwd.h"
#include "Containers/VersePath.h"
#include "DataStorage/Features.h"
#include "DataStorage/MapKey.h"
#include "Elements/Columns/TedsTypeInfoColumns.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Engine/World.h"
#include "HAL/IConsoleManager.h"
#include "IVerseAccessSpecifierProvider.h"
#include "Misc/Paths.h"
#include "TedsVersePathRegistry.h"
#include "TedsVersePathRegistryColumns.h"
#include "UObject/Class.h"
#include "UObject/Object.h"
#include "Verse/VersePathRegistry.h"
#include "VerseFields/VerseFieldsAPI.h"
#include "VersePathRegistryView.h"
#include "VersePathRowUtils.h"
#include "VerseVM/VVMVerseAccessSpecifier.h"

DEFINE_LOG_CATEGORY_STATIC(LogTedsVerseAccess, Log, All);

#define LOCTEXT_NAMESPACE "TedsVerseAccessProvider"

namespace
{
	// Verbose logging of access checks. Off by default; flip to 1 to trace every
	// CanRead/CanConstruct/CanInherit call with the verse paths being compared.
	int32 GTedsVprAccessLogVerbose = 0;
	FAutoConsoleVariableRef CVarTedsVprAccessLogVerbose(
		TEXT("TVPR.AccessSpecifier.LogVerbose"),
		GTedsVprAccessLogVerbose,
		TEXT("If non-zero, IVerseAccessSpecifierProvider access checks log the scope and target verse paths plus the dispatched branch and final result."),
		ECVF_Default);

	// Resolve a TEDS row to its verse path string for logging. Tries the VPR
	// registry handle first (canonical), then falls back to walking
	// VersePathChildOf + FVersePathNameSegmentColumn (covers stub rows). Returns
	// a row-id placeholder when no path can be derived. Output is normalized so
	// it matches the key actually stored in VersePathMappingDomain.
	FString DebugGetVersePathForRow(
		const UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle Row,
		UE::Editor::DataStorage::RelationTypeHandle ChildOfRelation)
	{
		using namespace UE::Editor::DataStorage;

		if (Row == InvalidRowHandle)
		{
			return FString(TEXT("<invalid>"));
		}

		if (const FVersePathRegistryHandleColumn* HandleCol = Storage.GetColumn<FVersePathRegistryHandleColumn>(Row))
		{
			const UE::VersePathRegistry::FPathHandle Handle{HandleCol->Index, HandleCol->Generation};
			UE::VersePathRegistry::FPathData PathData;
			if (GetGlobalVersePathRegistryView().TryGetPathData(Handle, PathData))
			{
				return FString(PathData.Path.ToString());
			}
		}

		if (Storage.HasColumns<FVersePathKindRootTag>(Row))
		{
			return FString(VersePathRowUtils::RootVersePath);
		}

		// Stub-row fallback: walk parents and concatenate name segments, stopping below the root.
		TArray<RowHandle, TInlineAllocator<16>> Chain;
		Chain.Add(Row);
		for (RowHandle Current = Storage.GetRelationObject(ChildOfRelation, Row);
			Current != InvalidRowHandle && !Storage.HasColumns<FVersePathKindRootTag>(Current);
			Current = Storage.GetRelationObject(ChildOfRelation, Current))
		{
			Chain.Add(Current);
			if (Chain.Num() > 64)
			{
				break;
			}
		}
		Algo::Reverse(Chain);

		TStringBuilder<256> Builder;
		for (RowHandle R : Chain)
		{
			if (const FVersePathNameSegmentColumn* Seg = Storage.GetColumn<FVersePathNameSegmentColumn>(R))
			{
				Builder.AppendChar(TEXT('/'));
				Seg->NameSegment.AppendString(Builder);
			}
			else
			{
				Builder.AppendChar(TEXT('/'));
				Builder.Append(TEXTVIEW("?"));
			}
		}
		if (Builder.Len() == 0)
		{
			Builder.Appendf(TEXT("<row %llu>"), Row.AsNumber());
		}
		return FString(Builder);
	}

	const TCHAR* ResultToString(const UE::Editor::DataStorage::FVerseAccessResult& Result)
	{
		if (Result.HasError())
		{
			return TEXT("Error");
		}
		return Result.GetValue().bAllowed ? TEXT("Allowed") : TEXT("Denied");
	}

	UE::EntityEditor::VerseFields::EVerseFieldAccessVerb ToFieldAccessVerb(UE::Editor::DataStorage::EVerseAccessVerb Verb)
	{
		using namespace UE::Editor::DataStorage;

		switch (Verb)
		{
		case EVerseAccessVerb::Read: return UE::EntityEditor::VerseFields::EVerseFieldAccessVerb::Read;
		case EVerseAccessVerb::Write: return UE::EntityEditor::VerseFields::EVerseFieldAccessVerb::Write;
		case EVerseAccessVerb::Construct: return UE::EntityEditor::VerseFields::EVerseFieldAccessVerb::Construct;
		}
		return UE::EntityEditor::VerseFields::EVerseFieldAccessVerb::Read;
	}

	// Walk up via GetRelationObject(VersePathChildOf); returns the first row for which Predicate is true.
	template <typename PredicateType>
	UE::Editor::DataStorage::RowHandle FindEnclosingRow(
		const UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RelationTypeHandle ChildOfRelation,
		UE::Editor::DataStorage::RowHandle Row,
		PredicateType&& Predicate)
	{
		using namespace UE::Editor::DataStorage;

		RowHandle Current = Row;
		for (int32 Guard = 0; Current != InvalidRowHandle && Guard < VersePathMaxAncestorDepth; ++Guard)
		{
			if (Predicate(Current))
			{
				return Current;
			}
			Current = Storage.GetRelationObject(ChildOfRelation, Current);
		}
		return InvalidRowHandle;
	}

	// Read access of a VPR row, falling back to what uLang assumes for a definition with no access specifier when the
	// row has no FVersePathReadAccessColumn. 
	// If there is no defined access then:
	// * Top-level path, under the root or with no parent, is implied to be a public module.
	// * Anything nested defaults to internal.
	EVerseAccessLevel GetReadAccessLevel(
		const UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RelationTypeHandle ChildOfRelation,
		UE::Editor::DataStorage::RowHandle Row)
	{
		using namespace UE::Editor::DataStorage;

		if (const FVersePathReadAccessColumn* Access = Storage.GetColumn<FVersePathReadAccessColumn>(Row))
		{
			return Access->ReadAccess;
		}
		const RowHandle Parent = Storage.GetRelationObject(ChildOfRelation, Row);
		return Parent == InvalidRowHandle || Storage.HasColumns<FVersePathKindRootTag>(Parent)
			? EVerseAccessLevel::Public
			: EVerseAccessLevel::Internal;
	}
} // namespace

namespace
{
	// An allowed decision that presents the target as the TypeInfo row's type. VisibleClass mirrors the row's
	// FTypedElementClassTypeInfoColumn and stays null when the row names no UClass.
	UE::Editor::DataStorage::FVerseAccessDecision MakeAllowedAsType(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle TypeInfoRow)
	{
		using namespace UE::Editor::DataStorage;
		FVerseAccessDecision Out;
		Out.bAllowed = true;
		Out.VisibleTypeRow = TypeInfoRow;
		if (const FTypedElementClassTypeInfoColumn* Column = Storage.GetColumn<FTypedElementClassTypeInfoColumn>(TypeInfoRow))
		{
			Out.VisibleClass = Column->TypeInfo.Get();
		}
		return Out;
	}

	// The name a denial uses for Row: its Verse path, or a placeholder for rows that have none.
	FText GetRowLabel(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle Row,
		UE::Editor::DataStorage::RelationTypeHandle ChildOfRelation)
	{
		const FString VersePath = UE::Editor::DataStorage::GetVersePathStringForRow(Storage, Row).GetValueOr(FString());
		return FText::FromString(VersePath.IsEmpty() ? DebugGetVersePathForRow(Storage, Row, ChildOfRelation) : VersePath);
	}

	// The name a denial or error uses for Row: the field's name for a Field row, otherwise the row's label.
	FText GetSubjectLabel(
		UE::Editor::DataStorage::ICoreProvider& Storage,
		UE::Editor::DataStorage::RowHandle Row,
		UE::Editor::DataStorage::RelationTypeHandle ChildOfRelation)
	{
		if (UE::EntityEditor::VerseFields::IsFieldRow(Storage, Row))
		{
			const TValueOrError<FTedsRowHandle, UE::UnifiedError::FError> ValueRow = UE::EntityEditor::VerseFields::GetFieldValueRow(Storage, Row);
			const FTypedElementUObjectColumn* ValueColumn = ValueRow.HasValue() && ValueRow.GetValue() != UE::Editor::DataStorage::InvalidRowHandle
				? Storage.GetColumn<FTypedElementUObjectColumn>(ValueRow.GetValue())
				: nullptr;
			const UObject* Value = ValueColumn != nullptr ? ValueColumn->Object.Get() : nullptr;
			return Value != nullptr ? FText::FromName(Value->GetFName()) : LOCTEXT("UnnamedField", "<unnamed field>");
		}
		return GetRowLabel(Storage, Row, ChildOfRelation);
	}

	// "'Target' <can only be verbed> <Scope>.", with Scope in the Verse compiler's wording. Falls back to a plain refusal when
	// Scope is empty, which is when who may access the target cannot be described.
	FText FormatVerbDenial(UE::Editor::DataStorage::EVerseAccessVerb Verb, const FText& Target, const FText& Scope)
	{
		using namespace UE::Editor::DataStorage;

		if (Scope.IsEmpty())
		{
			switch (Verb)
			{
			case EVerseAccessVerb::Read: return FText::Format(LOCTEXT("ReadDeniedHere", "'{0}' is not accessible from here."), Target);
			case EVerseAccessVerb::Write: return FText::Format(LOCTEXT("WriteDeniedHere", "'{0}' cannot be assigned from here."), Target);
			case EVerseAccessVerb::Construct: return FText::Format(LOCTEXT("ConstructDeniedHere", "'{0}' cannot be constructed from here."), Target);
			}
			return FText::GetEmpty();
		}

		switch (Verb)
		{
		case EVerseAccessVerb::Read: return FText::Format(LOCTEXT("ReadDenied", "'{0}' is only accessible {1}."), Target, Scope);
		case EVerseAccessVerb::Write: return FText::Format(LOCTEXT("WriteDenied", "'{0}' can only be assigned {1}."), Target, Scope);
		case EVerseAccessVerb::Construct: return FText::Format(LOCTEXT("ConstructDenied", "'{0}' can only be constructed {1}."), Target, Scope);
		}
		return FText::GetEmpty();
	}

	// "'Field' is declared in 'DeclaringClass', which is only accessible <Scope>.", or a plain refusal when Scope is empty.
	FText FormatDeclaredInDenial(const FText& Field, const FText& DeclaringClass, const FText& Scope)
	{
		return Scope.IsEmpty()
			? FText::Format(LOCTEXT("DeclaredInDeniedHere", "'{0}' is declared in '{1}',\nwhich is not accessible from here."),
				Field, DeclaringClass)
			: FText::Format(LOCTEXT("DeclaredInDenied", "'{0}' is declared in '{1}',\nwhich is only accessible {2}."),
				Field, DeclaringClass, Scope);
	}

} // namespace

UTedsVersePathRegistryFactory::FAccessProviderImpl::FAccessProviderImpl(const FInit& Init)
	: VersePathChildOfRelation(Init.VersePathChildOfRelation)
	, VersePathSubClassRelation(Init.VersePathSubClassRelation)
	, VersePathImplementsRelation(Init.VersePathImplementsRelation)
	, VersePathGrantsReadAccessRelation(Init.VersePathGrantsReadAccessRelation)
	, VersePathGrantsWriteAccessRelation(Init.VersePathGrantsWriteAccessRelation)
	, VersePathGrantsConstructionAccessRelation(Init.VersePathGrantsConstructionAccessRelation)
{
}

UE::Editor::DataStorage::RowHandle UTedsVersePathRegistryFactory::FAccessProviderImpl::FindEnclosingModule(ICoreProvider& Storage, RowHandle Row) const
{
	return FindEnclosingRow(Storage, VersePathChildOfRelation, Row, [&Storage](RowHandle Candidate)
		{
			return Storage.HasColumns<FVersePathKindModuleTag>(Candidate);
		});
}

UE::Editor::DataStorage::RowHandle UTedsVersePathRegistryFactory::FAccessProviderImpl::FindEnclosingScopeClass(ICoreProvider& Storage, RowHandle Row) const
{
	return FindEnclosingRow(Storage, VersePathChildOfRelation, Row, [&Storage](RowHandle Candidate)
		{
			return Storage.HasColumns<FVersePathKindClassTag>(Candidate)
				|| Storage.HasColumns<FVersePathKindInterfaceTag>(Candidate);
		});
}

bool UTedsVersePathRegistryFactory::FAccessProviderImpl::IsSubtypeOf(ICoreProvider& Storage, RowHandle ContextClass, RowHandle TargetClass) const
{
	using namespace UE::Editor::DataStorage;

	if (ContextClass == InvalidRowHandle || TargetClass == InvalidRowHandle)
	{
		return false;
	}

	// A class has one superclass, so the subclass hierarchy answers this with a single lookup.
	if (ContextClass == TargetClass || Storage.IsDescendantOf(VersePathSubClassRelation, ContextClass, TargetClass))
	{
		return true;
	}

	if (!Storage.HasColumns<FVersePathKindInterfaceTag>(TargetClass))
	{
		return false;
	}

	// Interfaces can have many parents and aren't in that hierarchy, so walk them. A class inherits its superclasses' interfaces, and an
	// interface extends the interfaces it implements.
	TArray<RowHandle, TInlineAllocator<16>> TypesToVisit;
	for (RowHandle Class = ContextClass; Class != InvalidRowHandle && TypesToVisit.Num() < VersePathMaxAncestorDepth;
		Class = Storage.GetRelationObject(VersePathSubClassRelation, Class))
	{
		// A superclass edge can outlive its object being a class.
		if (Class != ContextClass && !Storage.HasColumns<FVersePathKindClassTag>(Class))
		{
			break;
		}
		TypesToVisit.Add(Class);
	}

	TSet<RowHandle> VisitedInterfaces;
	bool bImplementsTarget = false;
	while (!TypesToVisit.IsEmpty() && !bImplementsTarget)
	{
		const RowHandle Current = TypesToVisit.Pop(EAllowShrinking::No);
		Storage.ForEachRelationObject(VersePathImplementsRelation, Current,
			[&Storage, TargetClass, &TypesToVisit, &VisitedInterfaces, &bImplementsTarget](RowHandle Interface)
			{
				// An implements edge can outlive its object being an interface.
				if (!Storage.HasColumns<FVersePathKindInterfaceTag>(Interface))
				{
					return;
				}
				bool bAlreadyVisited = false;
				VisitedInterfaces.Add(Interface, &bAlreadyVisited);
				if (bAlreadyVisited)
				{
					return;
				}
				bImplementsTarget |= Interface == TargetClass;
				TypesToVisit.Add(Interface);
			});
	}
	return bImplementsTarget;
}

UE::Editor::DataStorage::RelationTypeHandle UTedsVersePathRegistryFactory::FAccessProviderImpl::SelectGrantsRelation(EAccessVerb Verb) const
{
	using namespace UE::Editor::DataStorage;

	switch (Verb)
	{
	case EAccessVerb::Read: return VersePathGrantsReadAccessRelation;
	case EAccessVerb::Write: return VersePathGrantsWriteAccessRelation;
	case EAccessVerb::Construct: return VersePathGrantsConstructionAccessRelation;
	}
	return InvalidRelationTypeHandle;
}

TOptional<UE::Editor::DataStorage::FVerseAccessDenial> UTedsVersePathRegistryFactory::FAccessProviderImpl::ResolveScopedAccess(
	ICoreProvider& Storage,
	RowHandle ScopeVersePathRow,
	RowHandle SubjectRow,
	EVerseAccessLevel Level,
	EAccessVerb Verb) const
{
	using namespace UE::Editor::DataStorage;

	const bool bLog = GTedsVprAccessLogVerbose != 0;
	const TCHAR* VerbStr = TEXT("?");
	FString ScopeRowPath, TargetRowPath;
	if (bLog)
	{
		switch (Verb)
		{
		case EAccessVerb::Read: VerbStr = TEXT("Read"); break;
		case EAccessVerb::Write: VerbStr = TEXT("Write"); break;
		case EAccessVerb::Construct: VerbStr = TEXT("Construct"); break;
		}

		ScopeRowPath = DebugGetVersePathForRow(Storage, ScopeVersePathRow, VersePathChildOfRelation);
		TargetRowPath = DebugGetVersePathForRow(Storage, SubjectRow, VersePathChildOfRelation);
	}

	auto DoResolve = [this, &Storage, ScopeVersePathRow, SubjectRow, Level, Verb]()
		{
			switch (Level)
			{
			case EVerseAccessLevel::Public:
				return true;

			case EVerseAccessLevel::EpicInternal:
				// Granted if the scope row sits under a Domain row tagged FVersePathEpicInternalTag
				return FindEnclosingRow(Storage, VersePathChildOfRelation, ScopeVersePathRow,
					[&Storage](RowHandle Candidate)
					{
						return Storage.HasColumns<FVersePathEpicInternalTag>(Candidate);
					}) != InvalidRowHandle;

			case EVerseAccessLevel::Internal:
			case EVerseAccessLevel::Scoped:
				{
					// Scoped is Internal plus its grants, matching uLang CScope::CanAccess.
					const RowHandle ContextModule = FindEnclosingModule(Storage, ScopeVersePathRow);
					// A module's content always reaches it. The checks below start at the module enclosing the subject, so a
					// module with none above it would otherwise be closed to its own content.
					const bool bIncludeSelf = true;
					if (Storage.HasColumns<FVersePathKindModuleTag>(SubjectRow)
						&& Storage.IsDescendantOf(VersePathChildOfRelation, ContextModule, SubjectRow, bIncludeSelf))
					{
						return true;
					}
					// Start above the subject so it is checked against its enclosing module (subject could be any of a class, module, etc)
					const RowHandle TargetModule = FindEnclosingModule(Storage, Storage.GetRelationObject(VersePathChildOfRelation, SubjectRow));
					const TArray<RowHandle> GrantedModules = Level == EVerseAccessLevel::Scoped
						? CollectGrantedModules(Storage, SubjectRow, Verb)
						: TArray<RowHandle>();
					return IsModuleAccessible(Storage, ContextModule, TargetModule, GrantedModules);
				}

			case EVerseAccessLevel::Protected:
				return IsSubtypeOf(Storage, FindEnclosingScopeClass(Storage, ScopeVersePathRow), FindEnclosingScopeClass(Storage, SubjectRow));

			case EVerseAccessLevel::Private:
				{
					RowHandle ContextClass = FindEnclosingScopeClass(Storage, ScopeVersePathRow);
					RowHandle TargetClass = FindEnclosingScopeClass(Storage, SubjectRow);
					return ContextClass != InvalidRowHandle && ContextClass == TargetClass;
				}

			default:
				return false;
			}
		};

	const bool bGranted = DoResolve();

	if (bLog)
	{
		UE_LOGF(LogTedsVerseAccess, Log,
			"ResolveScopedAccess verb=%ls level=%ls scope='%ls' subject='%ls' -> %s",
			VerbStr,
			*LexToString(Level),
			*ScopeRowPath,
			*TargetRowPath,
			bGranted ? "true" : "false");
	}

	if (bGranted)
	{
		return {};
	}
	return FVerseAccessDenial{ .Reason = EVerseAccessDenial::AccessLevel, .SubjectRow = SubjectRow, .Verb = Verb, .AccessLevel = Level };
}

bool UTedsVersePathRegistryFactory::FAccessProviderImpl::IsModuleAccessible(
	ICoreProvider& Storage,
	RowHandle ContextModule,
	RowHandle TargetModule,
	TConstArrayView<RowHandle> GrantedModules) const
{
	using namespace UE::Editor::DataStorage;

	if (ContextModule == InvalidRowHandle)
	{
		return false;
	}

	if (ContextModule == TargetModule || Storage.IsDescendantOf(VersePathChildOfRelation, ContextModule, TargetModule))
	{
		return true;
	}

	for (RowHandle GrantedModule : GrantedModules)
	{
		if (ContextModule == GrantedModule || Storage.IsDescendantOf(VersePathChildOfRelation, ContextModule, GrantedModule))
		{
			return true;
		}
	}
	return false;
}

TArray<UE::Editor::DataStorage::RowHandle> UTedsVersePathRegistryFactory::FAccessProviderImpl::CollectGrantedModules(
	ICoreProvider& Storage,
	RowHandle Row,
	EAccessVerb Verb) const
{
	using namespace UE::Editor::DataStorage;

	TArray<RowHandle> GrantedModules;
	const RelationTypeHandle GrantsRelation = SelectGrantsRelation(Verb);
	if (!Storage.IsValidRelationType(GrantsRelation))
	{
		return GrantedModules;
	}

	// Only Row's own grants: a scoped enclosing definition doesn't grant the definitions inside it, as CheckScopedAccessLevelHelper
	// skips that walk from FN 42.00
	Storage.ForEachRelationObject(GrantsRelation, Row, [&GrantedModules](RowHandle GrantedModule)
		{
			GrantedModules.AddUnique(GrantedModule);
		});
	return GrantedModules;
}

FText UTedsVersePathRegistryFactory::FAccessProviderImpl::DescribeAccessibleScope(
	ICoreProvider& Storage,
	EVerseAccessLevel Level,
	RowHandle ModuleRow,
	RowHandle ClassRow,
	TConstArrayView<RowHandle> GrantedModules) const
{
	using namespace UE::Editor::DataStorage;

	switch (Level)
	{
	case EVerseAccessLevel::EpicInternal:
		return LOCTEXT("EpicInternalScope", "from Epic-internal paths");

	case EVerseAccessLevel::Internal:
	case EVerseAccessLevel::Scoped:
		{
			if (ModuleRow == InvalidRowHandle)
			{
				return FText::GetEmpty();
			}
			TArray<FText> Paths;
			Paths.Add(GetRowLabel(Storage, ModuleRow, VersePathChildOfRelation));
			for (RowHandle GrantedModule : GrantedModules)
			{
				if (GrantedModule != ModuleRow)
				{
					Paths.Add(GetRowLabel(Storage, GrantedModule, VersePathChildOfRelation));
				}
			}
			return FText::Format(LOCTEXT("SubpathsScope", "from subpaths of {0}"), FText::Join(LOCTEXT("ScopeSeparator", ", "), Paths));
		}

	case EVerseAccessLevel::Private:
		return ClassRow != InvalidRowHandle
			? FText::Format(LOCTEXT("PrivateScope", "from subpaths of {0}"), GetRowLabel(Storage, ClassRow, VersePathChildOfRelation))
			: FText::GetEmpty();

	case EVerseAccessLevel::Protected:
		return ClassRow != InvalidRowHandle
			? FText::Format(LOCTEXT("ProtectedScope", "from subtypes of {0}"), GetRowLabel(Storage, ClassRow, VersePathChildOfRelation))
			: FText::GetEmpty();

	default:
		return FText::GetEmpty();
	}
}

FText UTedsVersePathRegistryFactory::FAccessProviderImpl::DescribeDenial(ICoreProvider& Storage, const FVerseAccessDenial& Denial) const
{
	using namespace UE::Editor::DataStorage;

	const FText Subject = GetSubjectLabel(Storage, Denial.SubjectRow, VersePathChildOfRelation);

	switch (Denial.Reason)
	{
	case EVerseAccessDenial::NotAClass:
		return FText::Format(LOCTEXT("NotAClass", "'{0}' is not a class, so it cannot be constructed."), Subject);

	case EVerseAccessDenial::NotAClassOrInterface:
		return FText::Format(LOCTEXT("NotAClassOrInterface", "'{0}' is not a class or interface, so it cannot be inherited from."), Subject);

	case EVerseAccessDenial::Interface:
		return FText::Format(LOCTEXT("InterfaceNotConstructible", "'{0}' is an interface, which cannot be constructed."), Subject);

	case EVerseAccessDenial::Abstract:
		return FText::Format(LOCTEXT("AbstractNotConstructible", "'{0}' is abstract, so it cannot be constructed."), Subject);

	case EVerseAccessDenial::Final:
		return FText::Format(LOCTEXT("FinalNotInheritable", "'{0}' is final, so it cannot be inherited from."), Subject);

	case EVerseAccessDenial::AccessLevel:
	case EVerseAccessDenial::SupertypeConstructorAccess:
		{
			// A field's level is relative to its declaring class; any other subject's is relative to where it sits in the Verse path tree.
			const bool bDeclaredByClass = Denial.DeclaringClassRow != InvalidRowHandle;
			const RowHandle ModuleRow = FindEnclosingModule(Storage, bDeclaredByClass
				? Denial.DeclaringClassRow
				: Storage.GetRelationObject(VersePathChildOfRelation, Denial.SubjectRow));
			const RowHandle ClassRow = bDeclaredByClass ? Denial.DeclaringClassRow : FindEnclosingScopeClass(Storage, Denial.SubjectRow);
			const TArray<RowHandle> GrantedModules = Denial.AccessLevel == EVerseAccessLevel::Scoped
				? CollectGrantedModules(Storage, Denial.SubjectRow, Denial.Verb)
				: TArray<RowHandle>();
			const FText Scope = DescribeAccessibleScope(Storage, Denial.AccessLevel, ModuleRow, ClassRow, GrantedModules);
			if (Denial.Reason == EVerseAccessDenial::SupertypeConstructorAccess)
			{
				return Scope.IsEmpty()
					? FText::Format(LOCTEXT("InheritDeniedHere", "'{0}' cannot be inherited from here."), Subject)
					: FText::Format(LOCTEXT("InheritDenied", "'{0}' can only be inherited {1}."), Subject, Scope);
			}
			return Denial.DeclaredFieldRow != InvalidRowHandle
				? FormatDeclaredInDenial(GetSubjectLabel(Storage, Denial.DeclaredFieldRow, VersePathChildOfRelation), Subject, Scope)
				: FormatVerbDenial(Denial.Verb, Subject, Scope);
		}

	case EVerseAccessDenial::Unspecified:
		return Denial.DeclaredFieldRow != InvalidRowHandle
			? FormatDeclaredInDenial(GetSubjectLabel(Storage, Denial.DeclaredFieldRow, VersePathChildOfRelation), Subject, FText::GetEmpty())
			: FormatVerbDenial(Denial.Verb, Subject, FText::GetEmpty());

	default:
		ensureMsgf(false, TEXT("DescribeDenial: unhandled EVerseAccessDenial %d."), static_cast<int32>(Denial.Reason));
		return FormatVerbDenial(Denial.Verb, Subject, FText::GetEmpty());
	}
}

FText UTedsVersePathRegistryFactory::FAccessProviderImpl::DescribeError(ICoreProvider& Storage, const FVerseAccessError& Error) const
{
	using namespace UE::Editor::DataStorage;

	switch (Error.Reason)
	{
	case EVerseAccessError::ScopeUnresolved:
		return LOCTEXT("ScopeUnresolved", "There is no editing scope in the Verse path registry to check access from.");

	case EVerseAccessError::TargetUnresolved:
		return Error.SubjectRow != InvalidRowHandle
			? FText::Format(LOCTEXT("TargetUnresolved", "'{0}' is not a definition the Verse access rules apply to."),
				GetSubjectLabel(Storage, Error.SubjectRow, VersePathChildOfRelation))
			: LOCTEXT("NoTargetUnresolved", "The target is not in the Verse path registry.");

	default:
		ensureMsgf(false, TEXT("DescribeError: unhandled EVerseAccessError %d."), static_cast<int32>(Error.Reason));
		return FText::GetEmpty();
	}
}

TOptional<UE::Editor::DataStorage::FVerseAccessDenial> UTedsVersePathRegistryFactory::FAccessProviderImpl::CheckVprRowAccess(
	ICoreProvider& Storage,
	RowHandle ScopeVersePathRow,
	RowHandle TargetRow,
	EAccessVerb Verb) const
{
	using namespace UE::Editor::DataStorage;

	if (ScopeVersePathRow == InvalidRowHandle || TargetRow == InvalidRowHandle)
	{
		return FVerseAccessDenial{ .Reason = EVerseAccessDenial::Unspecified, .SubjectRow = TargetRow, .Verb = Verb };
	}

	if (Verb == EAccessVerb::Read)
	{
		if (TOptional<FVerseAccessDenial> EnclosingDenial = AreEnclosingDefinitionsReadable(Storage, ScopeVersePathRow, TargetRow))
		{
			return EnclosingDenial;
		}
	}
	// Read visibility caps every verb
	else if (TOptional<FVerseAccessDenial> ReadDenial = CheckVprRowAccess(Storage, ScopeVersePathRow, TargetRow, EAccessVerb::Read))
	{
		return ReadDenial;
	}

	EVerseAccessLevel Level;

	switch (Verb)
	{
	case EAccessVerb::Read:
		Level = GetReadAccessLevel(Storage, VersePathChildOfRelation, TargetRow);
		// IgnoreAccessSpecifiers waives the field's own specifier, epic_internal included, matching the editor before
		// access specifiers were enforced. Field rows reach this check from the details panel, which only asks about the
		// properties it shows, so on a field without @editable the waiver is never consulted. The enclosing definitions
		// were checked above.
		if (Storage.HasColumns<FVersePathIgnoreAccessSpecifiersTag>(TargetRow))
		{
			Level = EVerseAccessLevel::Public;
		}
		break;
	case EAccessVerb::Write:
		{
			if (!Storage.HasColumns<FVersePathIsVarTag>(TargetRow))
			{
				return FVerseAccessDenial{ .Reason = EVerseAccessDenial::Unspecified, .SubjectRow = TargetRow, .Verb = Verb };
			}
			const FVersePathWriteAccessColumn* Access = Storage.GetColumn<FVersePathWriteAccessColumn>(TargetRow);
			if (!Access)
			{
				return FVerseAccessDenial{ .Reason = EVerseAccessDenial::Unspecified, .SubjectRow = TargetRow, .Verb = Verb };
			}
			Level = Access->WriteAccess;
			break;
		}
	case EAccessVerb::Construct:
		{
			// Dispatch denies anything that is neither a class nor an interface as NotAClass before getting here.
			if (!Storage.HasColumns<FVersePathKindClassTag>(TargetRow))
			{
				const EVerseAccessDenial Rule = Storage.HasColumns<FVersePathKindInterfaceTag>(TargetRow)
					? EVerseAccessDenial::Interface
					: EVerseAccessDenial::Unspecified;
				return FVerseAccessDenial{ .Reason = Rule, .SubjectRow = TargetRow, .Verb = Verb };
			}
			if (Storage.HasColumns<FVersePathIsAbstractTag>(TargetRow))
			{
				return FVerseAccessDenial{ .Reason = EVerseAccessDenial::Abstract, .SubjectRow = TargetRow, .Verb = Verb };
			}
			const FVersePathConstructorAccessColumn* Access = Storage.GetColumn<FVersePathConstructorAccessColumn>(TargetRow);
			if (!Access)
			{
				return FVerseAccessDenial{ .Reason = EVerseAccessDenial::Unspecified, .SubjectRow = TargetRow, .Verb = Verb };
			}
			Level = Access->ConstructorAccess;
			break;
		}
	default:
		return FVerseAccessDenial{ .Reason = EVerseAccessDenial::Unspecified, .SubjectRow = TargetRow, .Verb = Verb };
	}

	return ResolveScopedAccess(Storage, ScopeVersePathRow, TargetRow, Level, Verb);
}

TOptional<UE::Editor::DataStorage::FVerseAccessDenial> UTedsVersePathRegistryFactory::FAccessProviderImpl::AreEnclosingDefinitionsReadable(
	ICoreProvider& Storage,
	RowHandle ScopeVersePathRow,
	RowHandle Row) const
{
	using namespace UE::Editor::DataStorage;

	RowHandle Enclosing = Storage.GetRelationObject(VersePathChildOfRelation, Row);
	for (int32 Depth = 0; Enclosing != InvalidRowHandle; ++Depth)
	{
		if (!ensureMsgf(Depth < VersePathMaxAncestorDepth, TEXT("AreEnclosingDefinitionsReadable: VersePathChildOf chain exceeded %d rows, possible cycle."), VersePathMaxAncestorDepth))
		{
			return FVerseAccessDenial{ .Reason = EVerseAccessDenial::Unspecified, .SubjectRow = Enclosing, .Verb = EAccessVerb::Read };
		}

		const EVerseAccessLevel Level = GetReadAccessLevel(Storage, VersePathChildOfRelation, Enclosing);
		if (TOptional<FVerseAccessDenial> Denial = ResolveScopedAccess(Storage, ScopeVersePathRow, Enclosing, Level, EAccessVerb::Read))
		{
			return Denial;
		}
		Enclosing = Storage.GetRelationObject(VersePathChildOfRelation, Enclosing);
	}
	return {};
}

UE::Editor::DataStorage::FVerseAccessDecision UTedsVersePathRegistryFactory::FAccessProviderImpl::CheckField(
	ICoreProvider& Storage,
	RowHandle ScopeVersePathRow,
	RowHandle FieldRow,
	EAccessVerb Verb) const
{
	using namespace UE::Editor::DataStorage;

	// Three-phase access model: a field's effective access is the conjunction of
	//   Phase 1 -- access to the field itself (per-field specifier on the Field row),
	//   Phase 2 -- access to the field's declared type,
	//   Phase 3 -- access to the type of the value the field currently points to.
	// Phases 1 and 2 only allow or deny. Phase 3 may also limit the type the value is shown as to a readable
	// supertype, which is what the field's decision reports. Any denial denies the whole field.
	if (const TOptional<FVerseAccessDenial> Denial = CheckFieldAccess(Storage, ScopeVersePathRow, FieldRow, Verb))
	{
		return FVerseAccessDecision{ .Denial = *Denial };
	}

	if (const TOptional<FVerseAccessDenial> Denial = CheckDeclaredType(Storage, ScopeVersePathRow, FieldRow, Verb))
	{
		return FVerseAccessDecision{ .Denial = *Denial };
	}

	return CheckValueType(Storage, ScopeVersePathRow, FieldRow, Verb);
}

TOptional<EVerseAccessLevel> UTedsVersePathRegistryFactory::FAccessProviderImpl::GetFieldAccessLevel(
	ICoreProvider& Storage,
	RowHandle FieldRow,
	EVerseAccessVerb Verb) const
{
	using namespace UE::Editor::DataStorage;

	if (!Storage.IsRowAssigned(FieldRow))
	{
		return TOptional<EVerseAccessLevel>{};
	}
	// Write is meaningless on a let-bound field; same gate CheckFieldAccess applies before resolving.
	if (Verb == EAccessVerb::Write && !UE::EntityEditor::VerseFields::IsFieldVar(Storage, FieldRow))
	{
		return TOptional<EVerseAccessLevel>{};
	}
	return UE::EntityEditor::VerseFields::FindFieldDeclaration(Storage, FieldRow, ToFieldAccessVerb(Verb)).AuthoredAccess;
}

TOptional<UE::Editor::DataStorage::FVerseAccessDenial> UTedsVersePathRegistryFactory::FAccessProviderImpl::CheckFieldAccess(
	ICoreProvider& Storage,
	RowHandle ScopeVersePathRow,
	RowHandle FieldRow,
	EAccessVerb Verb) const
{
	using namespace UE::Editor::DataStorage;

	// Non-var fields are not writable at all. Var-ness describes the field being asked about, so it
	// is read off FieldRow rather than off whatever row supplies the level, and it is checked first
	// so a let-bound field costs no archetype resolution.
	if (Verb == EAccessVerb::Write && !UE::EntityEditor::VerseFields::IsFieldVar(Storage, FieldRow))
	{
		return FVerseAccessDenial{ .Reason = EVerseAccessDenial::Unspecified, .SubjectRow = FieldRow, .Verb = Verb };
	}

	// Read visibility caps every verb
	if (Verb != EAccessVerb::Read)
	{
		if (TOptional<FVerseAccessDenial> ReadDenial = CheckFieldAccess(Storage, ScopeVersePathRow, FieldRow, EAccessVerb::Read))
		{
			return ReadDenial;
		}
	}

	const UE::EntityEditor::VerseFields::FFieldDeclaration Source =
		UE::EntityEditor::VerseFields::FindFieldDeclaration(Storage, FieldRow, ToFieldAccessVerb(Verb));
	const EVerseAccessLevel FieldVerseAccessLevel = Source.AuthoredAccess.Get(EVerseAccessLevel::Public);

	const UObject* DeclaringObject = Source.Object;
	if (Source.Row != InvalidRowHandle)
	{
		const TValueOrError<FTedsRowHandle, UE::UnifiedError::FError> OwnerRowResult =
			UE::EntityEditor::VerseFields::GetFieldOwnerRow(Storage, Source.Row);
		const RowHandle OwnerRow = OwnerRowResult.HasValue() ? RowHandle(OwnerRowResult.GetValue()) : InvalidRowHandle;
		const FTypedElementUObjectColumn* OwnerColumn = OwnerRow != InvalidRowHandle
			? Storage.GetColumn<FTypedElementUObjectColumn>(OwnerRow) : nullptr;
		DeclaringObject = OwnerColumn != nullptr ? OwnerColumn->Object.Get() : nullptr;
	}

	const UObject* DeclaringRoot = DeclaringObject != nullptr ? DeclaringObject->GetOutermostObject() : nullptr;
	const UWorld* DeclaringWorld = Cast<UWorld>(DeclaringRoot);

	const RowHandle DeclaringClassVersePathRow = DeclaringRoot != nullptr
		? ResolveObjectDeclaringClassVersePathRow(Storage, *DeclaringRoot) : InvalidRowHandle;

	if (Verb == EAccessVerb::Read && DeclaringClassVersePathRow != InvalidRowHandle)
	{
		if (TOptional<FVerseAccessDenial> DeclaringClassDenial =
			CheckVprRowAccess(Storage, ScopeVersePathRow, DeclaringClassVersePathRow, EAccessVerb::Read))
		{
			// Record the field when its own class hides it, so the denial names both. Denials from something enclosing the class are left as is.
			if (DeclaringClassDenial->SubjectRow == DeclaringClassVersePathRow)
			{
				DeclaringClassDenial->DeclaredFieldRow = FieldRow;
			}
			return DeclaringClassDenial;
		}
	}

	const TOptional<FVerseAccessDenial> NoDenial;
	const TOptional<FVerseAccessDenial> AccessLevelDenial = FVerseAccessDenial{
		.Reason = EVerseAccessDenial::AccessLevel,
		.SubjectRow = FieldRow,
		.Verb = Verb,
		.AccessLevel = FieldVerseAccessLevel,
		.DeclaringClassRow = DeclaringClassVersePathRow };

	if (FieldVerseAccessLevel == EVerseAccessLevel::Public)
	{
		return NoDenial;
	}

	if (GTedsVprAccessLogVerbose != 0 && Source.Row != FieldRow)
	{
		if (Source.Row != InvalidRowHandle)
		{
			UE_LOGF(LogTedsVerseAccess, Log,
				"CheckFieldAccess: Field row %" UINT64_FMT " resolves to declaration row %" UINT64_FMT ", field access level %ls.",
				FieldRow.AsNumber(), Source.Row.AsNumber(), *LexToString(FieldVerseAccessLevel));
		}
		else
		{
			UE_LOGF(LogTedsVerseAccess, Log,
				"CheckFieldAccess: Field row %" UINT64_FMT " resolves to unregistered declaration %ls, field access level %ls.",
				FieldRow.AsNumber(), *GetPathNameSafe(Source.Object), *LexToString(FieldVerseAccessLevel));
		}
	}

	// A scope nested in a class, such as one of its functions, counts as that class.
	const RowHandle ContextClass = FindEnclosingScopeClass(Storage, ScopeVersePathRow);
	
	if (Verb == EAccessVerb::Read && DeclaringClassVersePathRow != InvalidRowHandle && ContextClass == DeclaringClassVersePathRow)
	{
		return NoDenial;
	}
	// A level is not a Verse class, so fields declared in it are readable from anywhere in the level's module regardless of specifier.
	// The level's module is the parent of its Verse path, matching what the level editor publishes as its editing scope.
	if (Verb == EAccessVerb::Read && DeclaringWorld != nullptr)
	{
		const RowHandle DeclaringModule = Storage.LookupMappedRow(VersePathMappingDomain,
			FMapKeyView(NormalizeVersePathForLookup(FPaths::GetPath(DeclaringWorld->GetVersePath().ToString()))));
		const RowHandle ContextModule = FindEnclosingModule(Storage, ScopeVersePathRow);
		if (ContextModule != InvalidRowHandle && DeclaringModule != InvalidRowHandle &&
			(ContextModule == DeclaringModule || Storage.IsDescendantOf(VersePathChildOfRelation, ContextModule, DeclaringModule)))
		{
			return NoDenial;
		}
	}

	switch (FieldVerseAccessLevel)
	{
	case EVerseAccessLevel::Internal:
	// TODO: Field rows don't support scoped grants yet
	// Scoped resolves as its Internal half but future change will need to resolve the grants that scope provides
	case EVerseAccessLevel::Scoped:
		{
			const RowHandle ContextModule = FindEnclosingModule(Storage, ScopeVersePathRow);
			const RowHandle DeclaringModule = FindEnclosingModule(Storage, DeclaringClassVersePathRow);
			return ContextModule != InvalidRowHandle && DeclaringModule != InvalidRowHandle &&
				(ContextModule == DeclaringModule || Storage.IsDescendantOf(VersePathChildOfRelation, ContextModule, DeclaringModule))
				? NoDenial
				: AccessLevelDenial;
		}

	case EVerseAccessLevel::Private:
		return ContextClass != InvalidRowHandle && ContextClass == DeclaringClassVersePathRow
			? NoDenial
			: AccessLevelDenial;

	case EVerseAccessLevel::Protected:
		return IsSubtypeOf(Storage, ContextClass, DeclaringClassVersePathRow)
			? NoDenial
			: AccessLevelDenial;

	case EVerseAccessLevel::EpicInternal:
		return FindEnclosingRow(Storage, VersePathChildOfRelation, ScopeVersePathRow,
			[&Storage](RowHandle Candidate)
			{
				return Storage.HasColumns<FVersePathEpicInternalTag>(Candidate);
			}) != InvalidRowHandle
			? NoDenial
			: AccessLevelDenial;

	default:
		// Scoped isn't supported for fields yet, so there is no scope to name.
		return FVerseAccessDenial{ .Reason = EVerseAccessDenial::Unspecified, .SubjectRow = FieldRow, .Verb = Verb };
	}
}

TOptional<UE::Editor::DataStorage::FVerseAccessDenial> UTedsVersePathRegistryFactory::FAccessProviderImpl::CheckDeclaredType(
	ICoreProvider& Storage,
	RowHandle ScopeVersePathRow,
	RowHandle FieldRow,
	EAccessVerb Verb) const
{
	// Phase 2: access to the field's declared type. Allowed or denied only; it never limits the type the value
	// is shown as. NOT IMPLEMENTED; stub allows.
	// Field rows in VerseEntityFields don't currently hold the declared type. The FieldTable archetype
	// is only the kind tag and the value-memento (see VerseFieldsFactory.cpp); the per-field access
	// columns are added per row, since their presence is what marks the verb's declaration site.
	// The UClass* is plumbed into FindOrCreate{Entity,Component}FieldRow (EntityClass / KeyClass
	// parameters in VerseFieldsAPI.cpp) but discarded inside FindOrCreateFieldRowInternal.
	(void)Storage; (void)ScopeVersePathRow; (void)FieldRow; (void)Verb;
	return {};
}

UE::Editor::DataStorage::FVerseAccessDecision UTedsVersePathRegistryFactory::FAccessProviderImpl::CheckValueType(
	ICoreProvider& Storage,
	RowHandle ScopeVersePathRow,
	RowHandle FieldRow,
	EAccessVerb Verb) const
{
	using namespace UE::Editor::DataStorage;

	// VerseFieldValueOf direction: Value=Subject, Field=Object. The relation may be unregistered if its factory has not run.
	const RelationTypeHandle ValueRelation = UE::EntityEditor::VerseFields::FindFieldValueOfRelationType(Storage);
	if (ValueRelation == InvalidRelationTypeHandle)
	{
		// No relation, so no value to gate against on this phase.
		return FVerseAccessDecision{ .bAllowed = true };
	}
	const RowHandle ValueRow = Storage.GetRelationSubject(ValueRelation, FieldRow);
	if (ValueRow == InvalidRowHandle)
	{
		// No value yet -- nothing to gate against on this phase.
		return FVerseAccessDecision{ .bAllowed = true };
	}

	const FTypedElementClassTypeInfoColumn* ValueClass = Storage.GetColumn<FTypedElementClassTypeInfoColumn>(ValueRow);
	if (!ValueClass || !ValueClass->TypeInfo.IsValid())
	{
		return FVerseAccessDecision{ .Denial = FVerseAccessDenial{ .SubjectRow = FieldRow, .Verb = Verb } };
	}

	const RowHandle ValueTypeRow = Storage.LookupMappedRow(
		TypeInfo::TypeMappingDomain, FMapKey(ValueClass->TypeInfo.Get()));
	const RowHandle ValueVersePathRow = ResolveVersePathForTypeInfo(Storage, ValueTypeRow, TEXT("CheckValueType"));

	return CheckTypeComposed(Storage, ScopeVersePathRow, ValueTypeRow, ValueVersePathRow, Verb);
}

UE::Editor::DataStorage::RowHandle UTedsVersePathRegistryFactory::FAccessProviderImpl::ResolveVersePathForTypeInfo(
	ICoreProvider& Storage,
	RowHandle TypeInfoRow,
	const TCHAR* DebugContext) const
{
	using namespace UE::Editor::DataStorage;

	// TypeInfo type-mapping-domain rows don't carry the FVerse*AccessColumn family -- those live
	// on VPR-mirrored VersePath rows. Bridge via FTypeInfoVersePathColumn (stamped by
	// TedsTypeInfoFactory) VersePathMappingDomain lookup. Returns InvalidRowHandle on any
	// failure so callers can degrade to ancestor-only checks gracefully.
	if (TypeInfoRow == InvalidRowHandle)
	{
		return InvalidRowHandle;
	}
	const FTypeInfoVersePathColumn* VersePathColumn = Storage.GetColumn<FTypeInfoVersePathColumn>(TypeInfoRow);
	if (!VersePathColumn)
	{
		UE_LOGF(LogTedsVerseAccess, Warning,
			"%ls: TypeInfo row %" UINT64_FMT " is missing FTypeInfoVersePathColumn; type-composition will only attempt ancestor walk.",
			DebugContext, TypeInfoRow.AsNumber());
		return InvalidRowHandle;
	}
	if (VersePathColumn->VersePath.IsEmpty())
	{
		UE_LOGF(LogTedsVerseAccess, Warning,
			"%ls: TypeInfo row %" UINT64_FMT " has empty FTypeInfoVersePathColumn; type-composition will only attempt ancestor walk.",
			DebugContext, TypeInfoRow.AsNumber());
		return InvalidRowHandle;
	}
	const FString VersePathStr = NormalizeVersePathForLookup(VersePathColumn->VersePath.ToString());
	return Storage.LookupMappedRow(VersePathMappingDomain, FMapKeyView(VersePathStr));
}

TOptional<UE::Editor::DataStorage::FVerseAccessDenial> UTedsVersePathRegistryFactory::FAccessProviderImpl::TypeAccessibleAtRow(
	ICoreProvider& Storage,
	RowHandle ScopeVersePathRow,
	RowHandle TypeRow,
	EAccessVerb Verb) const
{
	// TypeRow here is expected to be a VPR-mirrored VersePath row (CheckTypeComposed only ever
	// hands us those). VPR rows carry the FVersePath{Read,Constructor}AccessColumn family -- not
	// the FVerse*AccessColumn family used on VerseEntityFields Field rows. The two are parallel
	// but distinct USTRUCTs.
	bool bHasAnyColumn = false;
	EVerseAccessLevel Level = EVerseAccessLevel::Public;

	switch (Verb)
	{
	case EAccessVerb::Read:
		if (const FVersePathReadAccessColumn* Column = Storage.GetColumn<FVersePathReadAccessColumn>(TypeRow))
		{
			Level = Column->ReadAccess;
			bHasAnyColumn = true;
		}
		break;

	case EAccessVerb::Construct:
		if (const FVersePathConstructorAccessColumn* Column = Storage.GetColumn<FVersePathConstructorAccessColumn>(TypeRow))
		{
			Level = Column->ConstructorAccess;
			bHasAnyColumn = true;
		}
		break;
	default:
		// Asking this with the "Write" verb has no meaning
		return FVerseAccessDenial{ .Reason = EVerseAccessDenial::Unspecified, .SubjectRow = TypeRow, .Verb = Verb };
	}

	// Read visibility caps Construct
	if (Verb == EAccessVerb::Read)
	{
		if (TOptional<FVerseAccessDenial> EnclosingDenial = AreEnclosingDefinitionsReadable(Storage, ScopeVersePathRow, TypeRow))
		{
			return EnclosingDenial;
		}
	}
	else if (TOptional<FVerseAccessDenial> ReadDenial = TypeAccessibleAtRow(Storage, ScopeVersePathRow, TypeRow, EAccessVerb::Read))
	{
		return ReadDenial;
	}

	if (Verb == EAccessVerb::Construct && Storage.HasColumns<FVersePathKindInterfaceTag>(TypeRow))
	{
		return FVerseAccessDenial{ .Reason = EVerseAccessDenial::Interface, .SubjectRow = TypeRow, .Verb = Verb };
	}
	if (Verb == EAccessVerb::Construct && Storage.HasColumns<FVersePathIsAbstractTag>(TypeRow))
	{
		return FVerseAccessDenial{ .Reason = EVerseAccessDenial::Abstract, .SubjectRow = TypeRow, .Verb = Verb };
	}

	if (!bHasAnyColumn)
	{
		return {};
	}

	return ResolveScopedAccess(Storage, ScopeVersePathRow, TypeRow, Level, Verb);
}

UE::Editor::DataStorage::FVerseAccessDecision UTedsVersePathRegistryFactory::FAccessProviderImpl::CheckTypeComposed(
	ICoreProvider& Storage,
	RowHandle ScopeVersePathRow,
	RowHandle TypeInfoRow,
	RowHandle VersePathRow,
	EAccessVerb Verb) const
{
	using namespace UE::Editor::DataStorage;

	// TypeInfo rows drive the concrete-superclass walk through VerseType inheritance edges,
	// while VersePath rows carry the FVerse{Read,Write,Constructor}AccessColumn data consulted by
	// TypeAccessibleAtRow. There is no TEDS relation linking the two today, so callers are
	// responsible for resolving the VersePath row via FTypeInfoVersePathColumn before invoking.
	// Each ancestor visited in the hierarchy walk needs its own VersePath resolution.

	// Local helper: log when a row that is expected to carry the verb-specific access column
	// doesn't. This is the symptom of a row-kind mismatch (e.g. passing a TypeInfo row where a
	// VersePath row was expected); fail-open behavior in TypeAccessibleAtRow would otherwise mask
	// the misuse.
	auto LogMissingExpectedColumn = [this, &Storage, Verb](RowHandle Row, const TCHAR* RowDescriptor)
	{
		if (Row == InvalidRowHandle)
		{
			return;
		}
		// VPR rows carry FVersePath*AccessColumn (parallel to but distinct from the
		// FVerse*AccessColumn family used on VerseEntityFields Field rows). Note that VPR
		// class/interface tables don't register a write-access column at all, so a Write probe
		// here will always log when called with a type row -- that's a sign the caller picked the
		// wrong branch, since Write isn't a meaningful verb on types.
		bool bHasExpectedColumn = false;
		switch (Verb)
		{
		case EAccessVerb::Read:
			bHasExpectedColumn = Storage.HasColumns<FVersePathReadAccessColumn>(Row);
			break;
		case EAccessVerb::Write:
			bHasExpectedColumn = Storage.HasColumns<FVersePathWriteAccessColumn>(Row);
			break;
		case EAccessVerb::Construct:
			bHasExpectedColumn = Storage.HasColumns<FVersePathConstructorAccessColumn>(Row);
			break;
		}
		if (!bHasExpectedColumn)
		{
			UE_LOGF(LogTedsVerseAccess, Warning,
				"CheckTypeComposed: %ls row %" UINT64_FMT " (verse path '%ls') is missing the verb-specific FVersePath*AccessColumn; access check will fail open at this row.",
				RowDescriptor,
				Row.AsNumber(),
				*DebugGetVersePathForRow(Storage, Row, VersePathChildOfRelation));
		}
	};

	// Step 1: direct access check against the supplied VersePath row. If no ancestor passes either, the denial is the target's own,
	// or a plain one about the TypeInfo row when it has no VersePath row to check.
	FVerseAccessDecision Denied{ .Denial = FVerseAccessDenial{ .SubjectRow = TypeInfoRow, .Verb = Verb } };
	if (VersePathRow != InvalidRowHandle)
	{
		LogMissingExpectedColumn(VersePathRow, TEXT("supplied VersePath"));
		const TOptional<FVerseAccessDenial> DirectDenial = TypeAccessibleAtRow(Storage, ScopeVersePathRow, VersePathRow, Verb);
		if (!DirectDenial)
		{
			return MakeAllowedAsType(Storage, TypeInfoRow);
		}
		Denied.Denial = *DirectDenial;
	}

	// Step 2: walk the TypeInfo class hierarchy for ancestors we might be able to clamp to. For
	// each ancestor, resolve its corresponding VersePath row via FTypeInfoVersePathColumn and run
	// the access check against THAT row. Only a read can be satisfied by a supertype; constructing
	// a supertype isn't constructing the target.
	if (TypeInfoRow == InvalidRowHandle || Verb != EAccessVerb::Read)
	{
		return Denied;
	}

	const RelationTypeHandle TypeRelation = Storage.FindRelationType(TypeInfo::TypeInheritsFromRelationName);
	if (!Storage.IsValidRelationType(TypeRelation))
	{
		return Denied;
	}

	// Only the superclass is a clamp candidate; interface bases share the relation and are recognized by their tag.
	auto GetSuperClassRow = [&Storage, TypeRelation](RowHandle TypeRow) -> RowHandle
	{
		RowHandle SuperClassRow = InvalidRowHandle;
		Storage.ForEachRelationObject(TypeRelation, TypeRow, [&Storage, &SuperClassRow](RowHandle BaseRow)
			{
				if (SuperClassRow == InvalidRowHandle && !Storage.HasColumns<FTypeInfoInterfaceTag>(BaseRow))
				{
					SuperClassRow = BaseRow;
				}
			});
		return SuperClassRow;
	};

	constexpr int32 MaxAncestorWalkDepth = 65536;
	int32 Depth = 0;
	for (RowHandle Ancestor = GetSuperClassRow(TypeInfoRow); Ancestor != InvalidRowHandle && Depth < MaxAncestorWalkDepth; Ancestor = GetSuperClassRow(Ancestor), ++Depth)
	{
		const FTypeInfoVersePathColumn* AncestorVersePathColumn = Storage.GetColumn<FTypeInfoVersePathColumn>(Ancestor);
		if (!AncestorVersePathColumn || AncestorVersePathColumn->VersePath.IsEmpty())
		{
			UE_LOGF(LogTedsVerseAccess, Warning,
				"CheckTypeComposed: ancestor TypeInfo row %" UINT64_FMT " is missing FTypeInfoVersePathColumn or has an empty path; cannot resolve VersePath row for ancestor check.",
				Ancestor.AsNumber());
			continue;
		}
		const FString AncestorVersePathStr = AncestorVersePathColumn->VersePath.ToString();
		const RowHandle AncestorVersePathRow = Storage.LookupMappedRow(
			VersePathMappingDomain, FMapKeyView(NormalizeVersePathForLookup(AncestorVersePathStr)));
		if (AncestorVersePathRow == InvalidRowHandle)
		{
			UE_LOGF(LogTedsVerseAccess, Warning,
				"CheckTypeComposed: ancestor verse path '%ls' is not registered in VersePathMappingDomain; cannot perform ancestor access check.",
				*AncestorVersePathStr);
			continue;
		}

		LogMissingExpectedColumn(AncestorVersePathRow, TEXT("ancestor VersePath"));
		if (!TypeAccessibleAtRow(Storage, ScopeVersePathRow, AncestorVersePathRow, Verb))
		{
			return MakeAllowedAsType(Storage, Ancestor);
		}
	}
	ensureMsgf(Depth < MaxAncestorWalkDepth, TEXT("CheckTypeComposed: superclass chain depth exceeded limit, possible cycle in the TypeInheritsFrom relation."));

	return Denied;
}

UE::Editor::DataStorage::FVerseAccessResult UTedsVersePathRegistryFactory::FAccessProviderImpl::Dispatch(
	ICoreProvider& Storage,
	RowHandle ScopeVersePathRow,
	RowHandle TargetRow,
	EAccessVerb Verb) const
{
	using namespace UE::Editor::DataStorage;

	const bool bLog = GTedsVprAccessLogVerbose != 0;
	if (bLog)
	{
		const TCHAR* VerbStr = TEXT("?");
		switch (Verb)
		{
		case EAccessVerb::Read: VerbStr = TEXT("Read"); break;
		case EAccessVerb::Write: VerbStr = TEXT("Write"); break;
		case EAccessVerb::Construct: VerbStr = TEXT("Construct"); break;
		}
		UE_LOGF(LogTedsVerseAccess, Log,
			"Dispatch verb=%ls scope='%ls' (row=%" UINT64_FMT ") target='%ls' (row=%" UINT64_FMT ")",
			VerbStr,
			*DebugGetVersePathForRow(Storage, ScopeVersePathRow, VersePathChildOfRelation),
			ScopeVersePathRow.AsNumber(),
			*DebugGetVersePathForRow(Storage, TargetRow, VersePathChildOfRelation),
			TargetRow.AsNumber());
	}

	auto LogResult = [bLog](FVerseAccessResult Result) -> FVerseAccessResult
	{
		if (bLog)
		{
			UE_LOGF(LogTedsVerseAccess, Log, "Dispatch result=%ls", ResultToString(Result));
		}
		return Result;
	};

	if (TargetRow == InvalidRowHandle)
	{
		return LogResult(MakeError(FVerseAccessError{ .Reason = EVerseAccessError::TargetUnresolved, .SubjectRow = TargetRow }));
	}

	if (ScopeVersePathRow == InvalidRowHandle)
	{
		return LogResult(MakeError(FVerseAccessError{ .Reason = EVerseAccessError::ScopeUnresolved, .SubjectRow = TargetRow }));
	}

	FVerseAccessDecision Decision;

	// Branch 1: entity/component field rows.
	if (UE::EntityEditor::VerseFields::IsFieldRow(Storage, TargetRow))
	{
		if (bLog)
		{
			UE_LOGF(LogTedsVerseAccess, Log, "Dispatch branch=Field");
		}
		Decision = CheckField(Storage, ScopeVersePathRow, TargetRow, Verb);
	}

	// Branch 2: type-info rows.
	else if (Storage.HasColumns<FTypeInfoTag>(TargetRow))
	{
		if (bLog)
		{
			UE_LOGF(LogTedsVerseAccess, Log, "Dispatch branch=TypeComposed");
		}
		const RowHandle VersePathRow = ResolveVersePathForTypeInfo(Storage, TargetRow, TEXT("Dispatch"));
		Decision = CheckTypeComposed(Storage, ScopeVersePathRow, TargetRow, VersePathRow, Verb);
	}

	// Branch 3: VPR-mirrored rows. Every VPR row has read access; the verb-specific column is checked as part of the verb.
	else if (Storage.HasColumns<FVersePathReadAccessColumn>(TargetRow)
		|| (Verb == EAccessVerb::Write && Storage.HasColumns<FVersePathWriteAccessColumn>(TargetRow))
		|| (Verb == EAccessVerb::Construct && Storage.HasColumns<FVersePathConstructorAccessColumn>(TargetRow)))
	{
		if (bLog)
		{
			UE_LOGF(LogTedsVerseAccess, Log, "Dispatch branch=VprRow");
		}
		// Only a class can be constructed. An interface is denied by its own rule further in.
		if (Verb == EAccessVerb::Construct
			&& !Storage.HasColumns<FVersePathKindClassTag>(TargetRow) && !Storage.HasColumns<FVersePathKindInterfaceTag>(TargetRow))
		{
			return LogResult(MakeValue(FVerseAccessDecision{
				.Denial = FVerseAccessDenial{ .Reason = EVerseAccessDenial::NotAClass, .SubjectRow = TargetRow, .Verb = Verb } }));
		}
		// TargetRow is a VersePath row, not a TypeInfo row, so VisibleTypeRow and VisibleClass are deliberately left unset.
		const TOptional<FVerseAccessDenial> Denial = CheckVprRowAccess(Storage, ScopeVersePathRow, TargetRow, Verb);
		Decision = Denial ? FVerseAccessDecision{ .Denial = *Denial } : FVerseAccessDecision{ .bAllowed = true };
	}
	else
	{
		if (bLog)
		{
			UE_LOGF(LogTedsVerseAccess, Log, "Dispatch no-matching-branch");
		}
		return LogResult(MakeError(FVerseAccessError{ .Reason = EVerseAccessError::TargetUnresolved, .SubjectRow = TargetRow }));
	}

	return LogResult(MakeValue(Decision));
}

UE::Editor::DataStorage::FVerseAccessResult UTedsVersePathRegistryFactory::FAccessProviderImpl::CanRead(
	ICoreProvider& Storage, RowHandle ScopeVersePathRow, RowHandle TargetRow) const
{
	return Dispatch(Storage, ScopeVersePathRow, TargetRow, EAccessVerb::Read);
}

UE::Editor::DataStorage::FVerseAccessResult UTedsVersePathRegistryFactory::FAccessProviderImpl::CanConstruct(
	ICoreProvider& Storage, RowHandle ScopeVersePathRow, RowHandle TargetRow) const
{
	return Dispatch(Storage, ScopeVersePathRow, TargetRow, EAccessVerb::Construct);
}

UE::Editor::DataStorage::FVerseAccessResult UTedsVersePathRegistryFactory::FAccessProviderImpl::CanInherit(
	ICoreProvider& Storage, RowHandle ScopeVersePathRow, RowHandle TargetRow) const
{
	using namespace UE::Editor::DataStorage;

	const RowHandle ClassRow = TargetRow != InvalidRowHandle && Storage.HasColumns<FTypeInfoTag>(TargetRow)
		? ResolveVersePathForTypeInfo(Storage, TargetRow, TEXT("CanInherit"))
		: TargetRow;
	if (ClassRow == InvalidRowHandle)
	{
		return MakeError(FVerseAccessError{ .Reason = EVerseAccessError::TargetUnresolved, .SubjectRow = TargetRow });
	}

	// Only VersePath rows describe a definition that could be inherited, as Dispatch's VersePath branch requires.
	if (!Storage.HasColumns<FVersePathReadAccessColumn>(ClassRow))
	{
		return MakeError(FVerseAccessError{ .Reason = EVerseAccessError::TargetUnresolved, .SubjectRow = TargetRow });
	}

	if (ScopeVersePathRow == InvalidRowHandle)
	{
		return MakeError(FVerseAccessError{ .Reason = EVerseAccessError::ScopeUnresolved, .SubjectRow = TargetRow });
	}

	if (!Storage.HasColumns<FVersePathKindClassTag>(ClassRow) && !Storage.HasColumns<FVersePathKindInterfaceTag>(ClassRow))
	{
		return MakeValue(FVerseAccessDecision{ .Denial = FVerseAccessDenial{
			.Reason = EVerseAccessDenial::NotAClassOrInterface, .SubjectRow = ClassRow, .Verb = EAccessVerb::Construct } });
	}

	if (Storage.HasColumns<FVersePathIsFinalTag>(ClassRow))
	{
		return MakeValue(FVerseAccessDecision{
			.Denial = FVerseAccessDenial{ .Reason = EVerseAccessDenial::Final, .SubjectRow = ClassRow, .Verb = EAccessVerb::Construct } });
	}

	if (const TOptional<FVerseAccessDenial> ReadDenial = CheckVprRowAccess(Storage, ScopeVersePathRow, ClassRow, EAccessVerb::Read))
	{
		return MakeValue(FVerseAccessDecision{ .Denial = *ReadDenial });
	}

	// The compiler requires every supertype's constructor to be accessible from the class that names it.
	const FVersePathConstructorAccessColumn* Access = Storage.GetColumn<FVersePathConstructorAccessColumn>(ClassRow);
	if (Access == nullptr)
	{
		return MakeValue(FVerseAccessDecision{ .Denial = FVerseAccessDenial{
			.Reason = EVerseAccessDenial::SupertypeConstructorAccess, .SubjectRow = ClassRow, .Verb = EAccessVerb::Construct } });
	}
	if (TOptional<FVerseAccessDenial> ConstructDenial =
		ResolveScopedAccess(Storage, ScopeVersePathRow, ClassRow, Access->ConstructorAccess, EAccessVerb::Construct))
	{
		ConstructDenial->Reason = EVerseAccessDenial::SupertypeConstructorAccess;
		return MakeValue(FVerseAccessDecision{ .Denial = *ConstructDenial });
	}

	return MakeValue(FVerseAccessDecision{ .bAllowed = true });
}

#undef LOCTEXT_NAMESPACE
