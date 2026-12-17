// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DefinitionValidationQueries.h"

#include "Compiler/BlockClauseQueries.h"
#include "Compiler/ClassValidationQueries.h"
#include "Compiler/DataDefinitionValidationQueries.h"
#include "Compiler/DefinitionConflictQueries.h"
#include "Compiler/DefinitionNameQueries.h"
#include "Compiler/DependencyValidationQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/FunctionDefinitionValidationQueries.h"
#include "Compiler/OverrideValidationQueries.h"
#include "Compiler/ParameterDefaultQueries.h"
#include "Compiler/PersistableValidationQueries.h"
#include "Compiler/TypeMacroDefaultQueries.h"
#include "QueryEngine/QueryRegistry.h"

// 1 - initial version
static constexpr uint32 GDefinitionValidationQueryVersion = 1;

static void RegisterDefinitionValidationQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&DefinitionValidationQuery, "DefinitionValidationQuery")
		.AddVersion(GDefinitionValidationQueryVersion);
	AddDefinitionNameCheck(Registration);
	AddDefinitionQualifierCheck(Registration);
	AddDefinitionConflictsCheck(Registration);
	AddDefinitionDependenciesCheck(Registration);
	AddDefinitionOverridesCheck(Registration);

	AddFunctionDefinitionCheck(Registration);
	AddParameterDefaultsCheck(Registration);
	AddDataMemberCheck(Registration);
	AddTypeMacroDefaultsCheck(Registration);
	AddBlockClausesCheck(Registration);
	AddClassChecks(Registration);
	AddClassPersistableCheck(Registration);

	// What the checks share: the lookup, the relations of types, the levels, the conflicts and the rest of what the
	// analysis of an expression reads
	AddExpressionAnalysis(Registration);
}
static const FQueryRegistrar GDefinitionValidationQueriesRegistrar(&RegisterDefinitionValidationQueries);

void DefinitionValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionChecksNotHandled> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition,
	EDefinitionCheck Checks)
{
	using FCheck = bool (*)(IQueryContext&, const TQueryHandle<FDesugaredProject>&, const TQueryHandle<FDefinition>&, FGlitchList&);
	static constexpr TPair<EDefinitionCheck, FCheck> AllChecks[] = {
		{EDefinitionCheck::Function, &CheckFunctionDefinition},
		{EDefinitionCheck::ParameterDefaults, &CheckParameterDefaults},
		{EDefinitionCheck::Data, &CheckDataMember},
		{EDefinitionCheck::BlockClauses, &CheckBlockClauses},
		{EDefinitionCheck::TypeMacroDefaults, &CheckTypeMacroDefaults},
		{EDefinitionCheck::ClassMembers, &CheckClassMembers},
		{EDefinitionCheck::ClassSuperTypes, &CheckClassSuperTypes},
		{EDefinitionCheck::Persistable, &CheckClassPersistable},
		{EDefinitionCheck::DefinitionName, &CheckDefinitionName},
		{EDefinitionCheck::Qualifier, &CheckDefinitionQualifier},
		{EDefinitionCheck::Conflicts, &CheckDefinitionConflicts},
		{EDefinitionCheck::Dependencies, &CheckDefinitionDependencies},
		{EDefinitionCheck::Overrides, &CheckDefinitionOverrides},
	};

	FDefinitionChecksNotHandled NotHandled;
	FGlitchList Glitches;
	for (const TPair<EDefinitionCheck, FCheck>& Check : AllChecks)
	{
		if (EnumHasAnyFlags(Checks, Check.Key) && !Check.Value(Context, Project, Definition, Glitches))
		{
			NotHandled.Checks |= static_cast<uint16>(Check.Key);
		}
	}

	if (NotHandled.Checks != 0)
	{
		FinalizeWithGlitches(OutHandle, MoveTemp(NotHandled), MoveTemp(Glitches));
	}
	else if (Glitches.IsEmpty())
	{
		OutHandle.FinalizeEmpty();
	}
	else
	{
		OutHandle.FinalizeEmptyWithMetadata(Glitches);
	}
}
