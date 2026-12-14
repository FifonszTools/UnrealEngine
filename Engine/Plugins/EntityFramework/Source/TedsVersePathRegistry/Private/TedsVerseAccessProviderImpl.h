// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "IVerseAccessSpecifierProvider.h"
#include "TedsVersePathRegistryFactory.h"
#include "VerseVM/VVMVerseAccessSpecifier.h"

// Pimpl that implements IVerseAccessSpecifierProvider. Three-branch dispatch on the
// target row's tag columns: entity/component field rows, type-info rows, VPR-mirrored
// rows. Holds no ICoreProvider reference; storage is supplied per call.
class UTedsVersePathRegistryFactory::FAccessProviderImpl final : public UE::Editor::DataStorage::IVerseAccessSpecifierProvider
{
	using FVerseAccessResult = UE::Editor::DataStorage::FVerseAccessResult;
	using FVerseAccessDecision = UE::Editor::DataStorage::FVerseAccessDecision;
	using RowHandle = UE::Editor::DataStorage::RowHandle;
	using EVerseAccessVerb = UE::Editor::DataStorage::EVerseAccessVerb;
	using EVerseAccessDenial = UE::Editor::DataStorage::EVerseAccessDenial;
	using FVerseAccessDenial = UE::Editor::DataStorage::FVerseAccessDenial;
	using FVerseAccessError = UE::Editor::DataStorage::FVerseAccessError;

public:
	struct FInit
	{
		RelationTypeHandle VersePathChildOfRelation = UE::Editor::DataStorage::InvalidRelationTypeHandle;
		RelationTypeHandle VersePathSubClassRelation = UE::Editor::DataStorage::InvalidRelationTypeHandle;
		RelationTypeHandle VersePathImplementsRelation = UE::Editor::DataStorage::InvalidRelationTypeHandle;
		RelationTypeHandle VersePathGrantsReadAccessRelation = UE::Editor::DataStorage::InvalidRelationTypeHandle;
		RelationTypeHandle VersePathGrantsWriteAccessRelation = UE::Editor::DataStorage::InvalidRelationTypeHandle;
		RelationTypeHandle VersePathGrantsConstructionAccessRelation = UE::Editor::DataStorage::InvalidRelationTypeHandle;
	};

	explicit FAccessProviderImpl(const FInit& Init);

	virtual ~FAccessProviderImpl() override = default;

	//~ Begin IVerseAccessSpecifierProvider
	virtual FVerseAccessResult CanRead(ICoreProvider& Storage, RowHandle ScopeVersePathRow, RowHandle TargetRow) const override;
	virtual FVerseAccessResult CanConstruct(ICoreProvider& Storage, RowHandle ScopeVersePathRow, RowHandle TargetRow) const override;
	virtual FVerseAccessResult CanInherit(ICoreProvider& Storage, RowHandle ScopeVersePathRow, RowHandle TargetRow) const override;
	virtual TOptional<EVerseAccessLevel> GetFieldAccessLevel(
		ICoreProvider& Storage, RowHandle FieldRow, EVerseAccessVerb Verb) const override;
	virtual FText DescribeDenial(ICoreProvider& Storage, const FVerseAccessDenial& Denial) const override;
	virtual FText DescribeError(ICoreProvider& Storage, const FVerseAccessError& Error) const override;
	//~ End IVerseAccessSpecifierProvider

private:
	// The verb selector is public API now; the private alias keeps the existing call sites unchanged.
	using EAccessVerb = UE::Editor::DataStorage::EVerseAccessVerb;

	// Three-branch dispatch: field rows, type-info rows, VPR-mirrored rows.
	FVerseAccessResult Dispatch(
		ICoreProvider& Storage,
		RowHandle ScopeVersePathRow,
		RowHandle TargetRow,
		EAccessVerb Verb) const;

	// Branch 1: entity/component field rows (IsFieldRow).
	// Three-phase access model -- runs the per-field check, the declared-type check, and the
	// value-type check (in that order). See CheckField impl for how they combine.
	FVerseAccessDecision CheckField(
		ICoreProvider& Storage,
		RowHandle ScopeVersePathRow,
		RowHandle FieldRow,
		EAccessVerb Verb) const;

	// Phase 1: binary field permission using the original declaration and its declaring scope.
	// Unset access uses Public; a known restriction with missing required scope remains denied.
	// A resolved declaring class must itself be readable from the scope, and Read caps every other verb.
	// Only Read grants implicit permission to the declaring class, and to any scope inside the module of a level
	// that declared the field, since a level is not a class and has no scope of its own. Write also requires the field to be var (IsFieldVar).
	TOptional<FVerseAccessDenial> CheckFieldAccess(
		ICoreProvider& Storage,
		RowHandle ScopeVersePathRow,
		RowHandle FieldRow,
		EAccessVerb Verb) const;

	// Phase 2: access to the field's declared type. Allowed or denied only; it never limits the type the value
	// is shown as. NOT IMPLEMENTED; stub allows.
	TOptional<FVerseAccessDenial> CheckDeclaredType(
		ICoreProvider& Storage,
		RowHandle ScopeVersePathRow,
		RowHandle FieldRow,
		EAccessVerb Verb) const;

	// Phase 3: access to the type of the value the field currently points to. Walks
	// VerseFieldValueOf to the value row, reads its FTypedElementClassTypeInfoColumn, resolves
	// both the TypeInfo row and the corresponding VPR-mirrored VersePath row, then delegates
	// to CheckTypeComposed for the direct-and-ancestor walk.
	FVerseAccessDecision CheckValueType(
		ICoreProvider& Storage,
		RowHandle ScopeVersePathRow,
		RowHandle FieldRow,
		EAccessVerb Verb) const;

	// Branch 2: type-info rows (carry FTypeInfoTag). Walk-up along the superclass chain of the TypeInheritsFrom relation.
	// Takes both a TypeInfo row (for the ancestor walk) and the
	// corresponding VersePath row (which carries the FVerse{Read,Write,Constructor}AccessColumn
	// data). Either may be InvalidRowHandle -- direct check is skipped when VersePathRow is
	// invalid, ancestor walk is skipped when TypeInfoRow is invalid.
	FVerseAccessDecision CheckTypeComposed(
		ICoreProvider& Storage,
		RowHandle ScopeVersePathRow,
		RowHandle TypeInfoRow,
		RowHandle VersePathRow,
		EAccessVerb Verb) const;

	// Helper: is a single type row accessible from ScopeVersePathRow for the given verb?
	TOptional<FVerseAccessDenial> TypeAccessibleAtRow(
		ICoreProvider& Storage,
		RowHandle ScopeVersePathRow,
		RowHandle TypeRow,
		EAccessVerb Verb) const;

	// Resolve a TypeInfo row's corresponding VPR-mirrored VersePath row via the
	// FTypeInfoVersePathColumn that TedsTypeInfoFactory stamps on TypeInfo rows. Returns
	// InvalidRowHandle when the column is absent, the path is empty, or the path string is
	// not registered in VersePathMappingDomain. Shared by CheckValueType and Dispatch's
	// TypeComposed branch to remove a copy-pasted block.
	RowHandle ResolveVersePathForTypeInfo(
		ICoreProvider& Storage,
		RowHandle TypeInfoRow,
		const TCHAR* DebugContext) const;

	// Branch 3: VPR-mirrored rows. Resolves CanRead/CanConstruct via TEDS relation
	// walking on the VersePathChildOf hierarchy for all access levels. Read requires every
	// enclosing definition to be readable too, and caps every other verb.
	TOptional<FVerseAccessDenial> CheckVprRowAccess(
		ICoreProvider& Storage,
		RowHandle ScopeVersePathRow,
		RowHandle TargetRow,
		EAccessVerb Verb) const;

	// Passes when every VersePathChildOf ancestor of Row is readable from the scope, mirroring the recursive
	// enclosing-definition check in uLang CScope::CanAccess. Row's own access is not checked. An ancestor
	// with no read access column takes uLang's default for a definition with no access specifier.
	TOptional<FVerseAccessDenial> AreEnclosingDefinitionsReadable(
		ICoreProvider& Storage,
		RowHandle ScopeVersePathRow,
		RowHandle Row) const;

	// Passes when Level on SubjectRow includes the scope; otherwise an AccessLevel denial about SubjectRow.
	TOptional<FVerseAccessDenial> ResolveScopedAccess(
		ICoreProvider& Storage,
		RowHandle ScopeVersePathRow,
		RowHandle SubjectRow,
		EVerseAccessLevel Level,
		EAccessVerb Verb) const;

	// Whether ContextModule is TargetModule, nested in it, or nested in one of GrantedModules
	bool IsModuleAccessible(
		ICoreProvider& Storage,
		RowHandle ContextModule,
		RowHandle TargetModule,
		TConstArrayView<RowHandle> GrantedModules) const;

	// Modules granted Verb access on Row itself; grants on its enclosing definitions don't apply.
	TArray<RowHandle> CollectGrantedModules(ICoreProvider& Storage, RowHandle Row, EAccessVerb Verb) const;

	// Returns the VersePathGrants*AccessRelation handle for the given verb.
	RelationTypeHandle SelectGrantsRelation(EAccessVerb Verb) const;

	// Who may access a definition at Level, following uLang's SAccessibilityScope::Describe, such as "from subpaths of /a/b".
	// ModuleRow and ClassRow are the module and class Level is relative to. Empty when Level is Public or the rows needed are missing.
	FText DescribeAccessibleScope(
		ICoreProvider& Storage,
		EVerseAccessLevel Level,
		RowHandle ModuleRow,
		RowHandle ClassRow,
		TConstArrayView<RowHandle> GrantedModules) const;

	// Walk VersePathChildOf ancestors until a FVersePathKindModuleTag row is found.
	RowHandle FindEnclosingModule(ICoreProvider& Storage, RowHandle Row) const;

	// Walk VersePathChildOf ancestors until a FVersePathKindClassTag or FVersePathKindInterfaceTag row is found.
	RowHandle FindEnclosingScopeClass(ICoreProvider& Storage, RowHandle Row) const;

	// Whether ContextClass is TargetClass, a subclass of it, or, when TargetClass is an interface, implements it directly, through a superclass
	// or through an interface that extends it. False when either is invalid.
	bool IsSubtypeOf(ICoreProvider& Storage, RowHandle ContextClass, RowHandle TargetClass) const;

	const RelationTypeHandle VersePathChildOfRelation;
	const RelationTypeHandle VersePathSubClassRelation;
	const RelationTypeHandle VersePathImplementsRelation;
	const RelationTypeHandle VersePathGrantsReadAccessRelation;
	const RelationTypeHandle VersePathGrantsWriteAccessRelation;
	const RelationTypeHandle VersePathGrantsConstructionAccessRelation;
};
