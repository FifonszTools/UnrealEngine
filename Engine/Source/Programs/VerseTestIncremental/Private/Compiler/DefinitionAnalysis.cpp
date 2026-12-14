// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ExpressionAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ControlFlowAnalysis.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionConflictQueries.h"
#include "Compiler/DefinitionNameQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// A definition in an expression, as AnalyzeDefinition and AnalyzeDataDefinition of the legacy analyzer, and the locals it
// makes: a local is a row of the root's tree, and no scope of a lookup query has it.
// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

struct FDefinitionAnalysisWords
{
	// The module and the name of the leaderboard class (CSemanticProgram::_leaderboardClassDefinition)
	uLang::CUTF8String LeaderboardModulePath;
	uLang::CUTF8String LeaderboardClassName;

	// As _LocalName
	uLang::CUTF8String LocalName;
};
NESS_REFLECT_STRUCT(, FDefinitionAnalysisWords, void, LeaderboardModulePath, LeaderboardClassName, LocalName);

static FDefinitionAnalysisWords MakeDefinitionAnalysisWords()
{
	FDefinitionAnalysisWords Words;
	Words.LeaderboardModulePath = "/Verse.org/Leaderboards";
	Words.LeaderboardClassName = "player_leaderboard";
	Words.LocalName = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Local));
	return Words;
}

void AddDefinitionAnalysis(FQueryRegistration& Registration)
{
	Registration.AddData(MakeDefinitionAnalysisWords());

	// For the name and the ambiguity of a local
	AddReservedSymbols(Registration);
	AddDefinitionConflicts(Registration);
}

// As GetAsLeaderboardType (LSA:21208-21217), of the type a data definition evaluates to, and of the class of an archetype
// (LSA:19419): whether it is a class that is a leaderboard. False if not handled.
bool IsLeaderboardType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, uint32 UploadedAtFNVersion, const TQueryHandle<FType>& Type, bool& bOutLeaderboard)
{
	bOutLeaderboard = false;
	if (GetNormalType(Type).Get()->Kind != ETypeKind::Class)
	{
		return true;
	}

	// As GetLeaderboardClassDefinition: the class at that Verse path, none if the program has no definition there or one
	// that is no class (FindDefinitionByVersePath, LegacySemanticProgram.cpp:2387-2433)
	const FDefinitionAnalysisWords& Words = *Context.GetQueryData<FDefinitionAnalysisWords>();
	const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Project, Words.LeaderboardModulePath);
	const TArray<TQueryHandle<FDefinition>> Definitions = FindModuleDefinitions(Context, Module, Words.LeaderboardClassName);
	if (Definitions.IsEmpty())
	{
		return true;
	}
	if (Definitions.Num() > 1)
	{
		// TODO: the first definition of the name in the order the module has them: overloads
		return false;
	}
	if (DefinesNoType(Definitions[0].Get()->Kind))
	{
		return true;
	}
	const FDeclaredType& LeaderboardClass = *Context.Execute(DeclaredTypeQuery, Project, Definitions[0]).Get();
	if (LeaderboardClass.Kind != ETypeExpressionKind::IsType)
	{
		return false;
	}
	if (LeaderboardClass.PositiveType.Get()->Kind != ETypeKind::Class)
	{
		return true;
	}

	// As SemanticTypeUtils::IsLeaderboardType (LegacySemanticTypes.cpp:5651-5658)
	FTypeRelationContext Relation{Context, Project, UploadedAtFNVersion};
	const ESubtype Subtype = IsSubtype(Relation, Type, LeaderboardClass.PositiveType);
	bOutLeaderboard = Subtype == ESubtype::Yes;
	return Subtype != ESubtype::NotHandled;
}

bool AnalyzeDataDefinitionValue(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& Definition, const TQueryHandle<FType>& NegativeValueType,
	const TQueryHandle<FType>& PositiveValueType, const TQueryHandle<FType>& PointerType, const FExprCtx& ExprCtx, int32& OutNode)
{
	// The type of a definition with no value domain is not known yet, and is no leaderboard (GetAsLeaderboardType)
	const VerseInc::CExpressionBase& Value = *Definition.Value();
	if (Value.GetNodeType() == VerseInc::EAstNodeType::MacroCall && !PositiveValueType.IsNullOrEmpty())
	{
		bool bLeaderboard = false;
		if (!IsLeaderboardType(Analysis.Context, Analysis.Project, Analysis.UploadedAtFNVersion, PositiveValueType, bLeaderboard) || bLeaderboard)
		{
			// TODO: a macro call that is the value of a leaderboard, which ValidateLeaderboard rewrites before it is analyzed
			// (LSA:21927-21931, 21221-21275), and bIsValidLeaderboard, which an archetype reads (LSA:19419): with archetypes
			return false;
		}
	}

	// Analyze the value expression
	FExprCtx RightCtx = ExprCtx.WithResultIsUsed(NegativeValueType);

	// As AnyOf(_Context._DataMembers, EnclosingScopeIsNotControl) (LSA:21944-21954): the value is then in a default
	// initializer, a nested control scope
	TOptional<TGuardValue<int32>> MaybeScopeGuard;
	if (Analysis.DataMembers.ContainsByPredicate(&EnclosingScopeIsNotControl))
	{
		if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceConvergesInDefaultInitializers(Analysis.UploadedAtFNVersion))
		{
			RightCtx = RightCtx.WithOuterIsDefaultInitializer(Analysis.UploadedAtFNVersion);
		}
		if (VerseLegacy::VerseFN::UploadedAtFNVersion::ScopeDefinitionsToDefaultInitializers(Analysis.UploadedAtFNVersion))
		{
			int32 InitializerScope = -1;
			if (!EnterControlScope(Analysis, GetSourceId(Analysis, Definition), InitializerScope))
			{
				return false;
			}
			MaybeScopeGuard.Emplace(Analysis.CurrentScope, InitializerScope);
		}
	}

	int32 ValueNode = -1;
	if (!AnalyzeExpression(Analysis, Value, RightCtx, ValueNode))
	{
		return false;
	}

	// The effects of the value domain, which are none of one that denotes a type (LSA:21966)
	if (!RequireEffects(Analysis, Definition, FEffectSet(), RightCtx.AllowedEffects, "default value"))
	{
		return false;
	}

	if (IsExternalPackage(*Analysis.Scope.Get()))
	{
		// If this package is external the value of the definition must be a single external{} macro: no type is applied to
		// it, and a `var` has no pointer made of it
		if (Analysis.Tree.Nodes[ValueNode].GetNodeType() != VerseInc::EAstNodeType::External)
		{
			ReportGlitch(Analysis.Glitches, Definition, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedExternal);
		}
		OutNode = ValueNode;
		return true;
	}

	// When no desired type is specified, the definition's type is the value's (LSA:21979-21989): the caller reads it
	if (!NegativeValueType.IsNullOrEmpty()
		&& !ApplyTypeToExpression(Analysis, NegativeValueType, PositiveValueType, ValueNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			"This variable expects to be initialized with", "this initializer", ValueNode))
	{
		return false;
	}

	if (!PointerType.IsNullOrEmpty())
	{
		ValueNode = AddNewPointer(Analysis, PointerType, ValueNode);
	}

	// If this data definition is outside of a function, validate the control flow in its default value expression
	FConditionalSkipFlags SkipFlags;
	if (Analysis.Function.IsNullOrEmpty() && !ValidateControlFlow(Analysis, ValueNode, SkipFlags))
	{
		return false;
	}

	OutNode = ValueNode;
	return true;
}

bool NamesVisibleLocal(const FExpressionAnalysis& Analysis, const VerseInc::CAstNode& Node)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
		&& !Analysis.Tree.FindVisibleLocals(Analysis.CurrentScope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText()).IsEmpty())
	{
		return true;
	}

	bool bNames = false;
	Node.VisitChildrenLambda([&Analysis, &bNames](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bNames = bNames || NamesVisibleLocal(Analysis, Child);
	});
	return bNames;
}

TArray<TQueryHandle<FDefinition>> ResolveDefinitionWithLocals(FExpressionAnalysis& Analysis, int32 Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;

	// A local is of a control scope, whose qualifier is `(local:)` (CLogicalScope::AsQualifier): any other finds none
	const TArray<int32> Locals = Qualifier.IsUnspecified() || Qualifier.IsLocal() ? Tree.FindVisibleLocals(Scope, Name.ToStringView()) : TArray<int32>();

	TArray<TQueryHandle<FDefinition>> Definitions;
	for (const int32 Local : Locals)
	{
		if (Tree.Locals[Local].Scope != -1)
		{
			Definitions.Add(Tree.Locals[Local].Definition);
		}
	}

	// The locals of the scope of the root are of the function's scope, which has its parameters before them
	const TArray<TQueryHandle<FDefinition>>& Outer = Analysis.Context.Execute(ResolveDefinitionQuery, Analysis.Scope, Name, Qualifier, Analysis.Scope.Get()->Package).Get()->Definitions;
	int32 NumParameters = 0;
	while (NumParameters < Outer.Num() && IsFunctionMember(*Outer[NumParameters].Get()) && Outer[NumParameters].Get()->Scope == Analysis.Scope)
	{
		++NumParameters;
	}
	Definitions.Append(Outer.GetData(), NumParameters);
	for (const int32 Local : Locals)
	{
		if (Tree.Locals[Local].Scope == -1)
		{
			Definitions.Add(Tree.Locals[Local].Definition);
		}
	}
	Definitions.Append(Outer.GetData() + NumParameters, Outer.Num() - NumParameters);
	return Definitions;
}

bool CheckLocals(FExpressionAnalysis& Analysis)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	TArray<bool> InConflict;
	InConflict.SetNumZeroed(Tree.Locals.Num());
	for (int32 Local = 0; Local < Tree.Locals.Num(); ++Local)
	{
		if (Tree.AnalyzedLocals[Local].Node == -1)
		{
			// TODO: a local the analysis did not come to, as one under a node that an error takes the place of: the legacy
			// analyzer makes no definition of it, and the lists have it, as CollectLocals repeats the dispatch of the analysis
			// functions. With the node it is under.
			return false;
		}

		// As the task RequireUnambiguousDefinition queues for the local (LSA:21773-21774), which runs when every definition
		// is made and has its type
		if (!RequireUnambiguousLocal(Analysis, Local, InConflict))
		{
			return false;
		}
	}

	for (const FUseBeforeLocal& Use : Tree.UsesBeforeLocal)
	{
		if (!InConflict[Use.Local])
		{
			// TODO: a name that means a local that is written after the use and another definition, where no conflict is
			// reported of the local: the legacy analyzer, which has not made the local where it analyzes the use, means the
			// other definition, and the code may be valid, as with `(local:)` on the local. A local that is ambiguous with
			// nothing it shares its name with too: of a package that treats modules as implicit or whose role is external,
			// and one of a function type beside a function of other parameters. Which the use means there is not decided.
			return false;
		}
	}
	return true;
}

// Whether the legacy analyzer reports nothing of the names under Node, a type expression that AnalyzeTypeExpression has
// analyzed in TypeScope, beside the checks of a use, which that analysis makes (FTypeExpressionScope::UseChecks). It
// analyzes the type expression as an expression, so each identifier of it means one definition and may have no attribute.
// False also where that is not known.
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static bool AreTypeUsesHandled(FExpressionAnalysis& Analysis, const FTypeExpressionScope& TypeScope, const VerseInc::CAstNode& Node)
{
	const VerseInc::CExpressionBase* Expression = Node.AsExpression();
	if (Expression == nullptr || Expression->HasAttributes())
	{
		// TODO: ErrSemantic_AttributeNotAllowed (MaybeAppendAttributesNotAllowedError)
		return false;
	}

	const VerseInc::CAstNode* NoUse = nullptr;
	switch (Node.GetNodeType())
	{
	case VerseInc::EAstNodeType::Literal_Path:
		// A path is no use of a definition
		return true;
	case VerseInc::EAstNodeType::Identifier_Unresolved:
	{
		// The checks of a use of the definition are the type expression analysis's (FTypeExpressionScope::UseChecks)
		const FIdentifierLookup Lookup = LookupIdentifier(Analysis.Context, TypeScope.Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node));
		if (Lookup.Kind != EIdentifierLookupKind::Scope || Lookup.Resolved.Kind != EResolvedKind::Definition)
		{
			return false;
		}
		break;
	}
	case VerseInc::EAstNodeType::Invoke_Invocation:
	{
		// The word of a type former is no use of a name
		const VerseInc::CExpressionBase* Callee = static_cast<const VerseInc::CExprInvocation&>(Node).GetCallee().Get();
		const ETypeFormerCall TypeFormer = Callee != nullptr ? GetTypeFormerCall(Analysis.Context, Analysis.Project, TypeScope, *Callee) : ETypeFormerCall::None;
		if (TypeFormer == ETypeFormerCall::NotHandled)
		{
			return false;
		}
		NoUse = TypeFormer != ETypeFormerCall::None ? Callee : nullptr;
		break;
	}
	case VerseInc::EAstNodeType::Invoke_MakeTuple:
	case VerseInc::EAstNodeType::Invoke_ArrayFormer:
	case VerseInc::EAstNodeType::Invoke_MapFormer:
	case VerseInc::EAstNodeType::Invoke_OptionFormer:
	case VerseInc::EAstNodeType::Invoke_Arrow:
		break;
	default:
		// TODO: `type{..}`, whose names are looked up from scopes of its own, and every other expression
		return false;
	}

	bool bHandled = true;
	Node.VisitChildrenLambda([&Analysis, &TypeScope, NoUse, &bHandled](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bHandled = bHandled && (&Child == NoUse || AreTypeUsesHandled(Analysis, TypeScope, Child));
	});
	return bHandled;
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

// As SemanticTypeUtils::IsAttributeType (LegacySemanticTypes.cpp:5094-5105) says no: Type is no class below the built-in
// class `attribute`. False also where that is not known.
static bool IsNoAttributeType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type)
{
	const FClassType* ClassType = GetNormalType(Type).Get()->As<FClassType>();
	if (ClassType == nullptr)
	{
		return true;
	}

	// A built-in class is `attribute` or below it. What a class of a ring of classes, or one above it, inherits is not known.
	const TQueryHandle<FDefinition>& Class = ClassType->Definition.Declaration;
	if (Class.Identity.IsZero())
	{
		return false;
	}
	const FInheritanceClosure& Closure = *Analysis.Context.Execute(InheritanceClosureQuery, Analysis.Project, Class).Get();
	return !Closure.bCyclic && !Closure.bNotHandled && IsAttributeType(Analysis.Context, Analysis.Project, Class) == ESpecifier::No;
}

// Whether the legacy compiler reports nothing of Type, a type AnalyzeTypeExpression has made in TypeScope, in the
// validations it makes when the types exist, which are a TODO of the type expression analysis: no type it is made of, down
// to the arguments of an instance, is an attribute class (ValidateNonAttributeType, LSA:24382-24403, and
// ErrSemantic_IncorrectUseOfAttributeType of an argument, LSA:13777-13792), and the key of each map type is checked
// (IsMapKeyTypeChecked). False also where that is not known, and for what only a type alias the expression names says.
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static bool IsTypeValidated(FExpressionAnalysis& Analysis, const FTypeExpressionScope& TypeScope, const TQueryHandle<FType>& Type)
{
	if (Type.IsNullOrEmpty())
	{
		return false;
	}

	const auto IsValidated = [&Analysis, &TypeScope](const TQueryHandle<FType>& Part) { return IsTypeValidated(Analysis, TypeScope, Part); };
	const FType& Made = *Type.Get();
	switch (Made.Kind)
	{
	case ETypeKind::False:
	case ETypeKind::True:
	case ETypeKind::Void:
	case ETypeKind::Any:
	case ETypeKind::Comparable:
	case ETypeKind::Logic:
	case ETypeKind::Int:
	case ETypeKind::Rational:
	case ETypeKind::Float:
	case ETypeKind::Char8:
	case ETypeKind::Char32:
	case ETypeKind::Path:
	case ETypeKind::Enumeration:
	case ETypeKind::Persistable:
		return true;
	case ETypeKind::Alias:
		return IsValidated(Made.As<FAliasType>()->AliasedType);
	case ETypeKind::Class:
		return IsNoAttributeType(Analysis, Type) && !Made.As<FClassType>()->TypeVariableSubstitutions.ContainsByPredicate([&IsValidated](const FTypeVariableSubstitution& Substitution)
		{
			return !IsValidated(Substitution.NegativeType) || !IsValidated(Substitution.PositiveType);
		});
	case ETypeKind::TypeType:
		return IsValidated(Made.As<FTypeType>()->NegativeType) && IsValidated(Made.As<FTypeType>()->PositiveType);
	case ETypeKind::Array:
		return IsValidated(Made.As<FArrayType>()->InnerType);
	case ETypeKind::Generator:
		return IsValidated(Made.As<FGeneratorType>()->InnerType);
	case ETypeKind::Map:
		return IsMapKeyTypeChecked(Analysis.Context, Analysis.Project, TypeScope, Made.As<FMapType>()->KeyType) && IsValidated(Made.As<FMapType>()->KeyType)
			&& IsValidated(Made.As<FMapType>()->ValueType);
	case ETypeKind::Option:
		return IsValidated(Made.As<FOptionType>()->ValueType);
	case ETypeKind::Tuple:
		return !Made.As<FTupleType>()->Elements.ContainsByPredicate([&IsValidated](const TQueryHandle<FType>& Element) { return !IsValidated(Element); });
	case ETypeKind::Named:
		return IsValidated(Made.As<FNamedType>()->ValueType);
	case ETypeKind::Function:
		return IsValidated(Made.As<FFunctionType>()->ParamsType) && IsValidated(Made.As<FFunctionType>()->ReturnType);
	case ETypeKind::Variable:
		// A type variable is no class
		return true;
	default:
		// The unknown type, and what no type expression that is handled here makes
		return false;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

// The value domain of a definition in a control scope, analyzed as a type: OutTypeExpression is a type, and the legacy
// analyzer reports nothing of it that is not reported here. False if not handled.
static bool AnalyzeValueDomainType(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& ValueDomain, FTypeExpression& OutTypeExpression)
{
	IQueryContext& Context = Analysis.Context;
	if (NamesVisibleLocal(Analysis, ValueDomain))
	{
		// TODO: a type expression that names a local, this one too: the legacy analyzer analyzes it in the local's scope, and
		// the type expression analysis looks a name up from the scope of the root, which has no local. With types as expressions.
		return false;
	}

	// The type expression is analyzed with the root, in the scope the root is analyzed in, and what that reports is the root's
	FFunctionState ClassFunction;
	FTypeExpressionScope TypeScope;
	if (!GetMemberScope(Context, Analysis.Project, Analysis.Scope, MakeAstNodeRef(Analysis.Owner, ValueDomain), ClassFunction, TypeScope))
	{
		// Not handled: the TODO is in GetMemberScope
		return false;
	}
	if (Analysis.FunctionState != nullptr)
	{
		// The type variables of the function whose body the root is
		TypeScope.Function = Analysis.FunctionState;
	}
	TypeScope.Glitches = &Analysis.Glitches;
	const FDefinitionUse TypeUse = MakeDefinitionUse(Analysis);
	TypeScope.UseChecks = &TypeUse;
	AnalyzeTypeExpression(Context, Analysis.Project, TypeScope, ValueDomain, OutTypeExpression);
	if (OutTypeExpression.Kind != ETypeExpressionKind::IsType)
	{
		// TODO: not handled, or not a type: ErrSemantic_ExpectedType and the unknown type (GetFunctionTypes), and a
		// function in type position
		return false;
	}
	if (IsUnknownType(OutTypeExpression.NegativeType) || IsUnknownType(OutTypeExpression.PositiveType))
	{
		// TODO: a type that is the unknown type or has it in it, as of a type alias in a ring or of a type former of what is
		// no type: what the legacy analyzer makes of the value constrained to it and of a use of the local (LSA:24036-24045)
		return false;
	}
	if (!AreTypeUsesHandled(Analysis, TypeScope, ValueDomain) || !IsTypeValidated(Analysis, TypeScope, OutTypeExpression.NegativeType)
		|| !IsTypeValidated(Analysis, TypeScope, OutTypeExpression.PositiveType))
	{
		// TODO: what the legacy analyzer reports of a type expression and AnalyzeTypeExpression does not:
		// ErrSemantic_Unsupported, "Attributes cannot be used as data types." (ValidateNonAttributeType),
		// ErrSemantic_IncorrectUseOfAttributeType, the key of a map type where the check is not made (ValidateMapKeyType),
		// an attribute on a name. With the glitches of type expressions.
		return false;
	}
	return true;
}

bool AnalyzeLocalValueDomain(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& ValueDomain, TQueryHandle<FType>& OutNegativeType, TQueryHandle<FType>& OutPositiveType)
{
	FTypeExpression TypeExpression;
	if (!AnalyzeValueDomainType(Analysis, ValueDomain, TypeExpression))
	{
		return false;
	}
	OutNegativeType = TypeExpression.NegativeType;
	OutPositiveType = TypeExpression.PositiveType;
	return true;
}

// The attributes of a local, which is of the control scope the analysis is in. As the access specifiers and attributes
// tasks of AnalyzeDataDefinition (LSA:22044-22292), of a local with none or with the one specifier `<public>` or
// `<internal>` on its name. False if not handled.
static bool AnalyzeLocalAttributes(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, const VerseInc::CExprIdentifierUnresolved& Identifier, const FDefinition& Declaration,
	const FTypeExpression& TypeExpression)
{
	if (!DefinitionNode.HasAttributes() && !Identifier.HasAttributes())
	{
		// The level is the default of the scope, `internal`, and nothing more is read of a local with no attribute
		return true;
	}

	IQueryContext& Context = Analysis.Context;
	const VerseInc::CExpressionBase* Specifier = !DefinitionNode.HasAttributes() && Identifier._Attributes.Num() == 1 && Identifier._Attributes[0]._Type == VerseInc::SAttribute::EType::Specifier
		? Identifier._Attributes[0]._Expression.Get()
		: nullptr;
	if (Specifier == nullptr || Specifier->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		// TODO: every other attribute of a local, with what each reports (AnalyzeNameAndDefAttributes,
		// GetAccessLevelFromAttributes, AnalyzeFinalAttribute, and the checks of `predicts`, `editable` and `native`,
		// LSA:22044-22289): with the attributes of a definition
		return false;
	}
	if (Specifier->HasAttributes())
	{
		return false;
	}

	// The name of a built-in access class is that class, whatever else has the name (FindAccessSpecifierClass): `public`
	// or `internal`
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	const TQueryHandle<FBuiltInDefinition>* AccessClass = FindAccessSpecifierClass(Table, *Specifier);
	const bool bPublic = AccessClass != nullptr && *AccessClass == Table.PublicClass;
	if (!bPublic && (AccessClass == nullptr || *AccessClass != Table.InternalClass))
	{
		// TODO: `private` and `protected`, ErrSemantic_InvalidAccessLevel outside a class (GetAccessLevelFromAttributes,
		// LSA:1748), and any other specifier: with the attributes of a definition
		return false;
	}
	if (bPublic && (TypeExpression.Definition.Identity.IsZero() || !IsBuiltIn(*TypeExpression.Definition.Get())))
	{
		// TODO: a public definition whose type has a definition that is less accessible (DetectInaccessibleTypeDependencies,
		// LSA:1606-1637, 22399-22404): the type is here a built-in definition alone. With the access checks of a type.
		return false;
	}

	// As ValidateLocalAccessLevelAttributes (LSA:21620-21638): disallow access level attributes on function local
	// definitions, those of a control scope. The scope of a function is none.
	if (Analysis.CurrentScope != -1)
	{
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_AccessSpecifierNotAllowedOnLocal,
			uLang::CUTF8String("Function-local definition '%s' is not allowed to use access level attributes (e.g. <public>, <internal>)", Declaration.Name.AsCString()));
	}
	return true;
}

// As AnalyzeDataDefinition (LSA:21641-22428), of a definition in a control scope: a local, Definition, whose node is
// DefinitionNode. False if not handled.
static bool AnalyzeLocalDataDefinition(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, const TQueryHandle<FDefinition>& Definition, const FExprCtx& ExprCtx,
	int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	const FDefinition& Declaration = *Definition.Get();

	const VerseInc::CExprIdentifierUnresolved* Identifier = GetDefinedName(DefinitionNode);
	check(Identifier != nullptr);
	if (Identifier->Context())
	{
		// TODO: ErrSemantic_Unimplemented, "Data member extension fields are not yet implemented.", and an error with no
		// mapping (LSA:21645-21653)
		return false;
	}

	// As ValidateDefinitionIdentifier (LSA:21655)
	RequireNonReservedSymbol(Context, *Identifier, Analysis.Scope.Get()->Package.Get()->EffectiveVerseVersion, Analysis.UploadedAtFNVersion, Analysis.Glitches);

	if (Declaration.bLive)
	{
		// TODO: `live` and `var live` (LSA:21666-21683, 21750-21758, 21855-21859, 21933-21961): with reactive values
		return false;
	}

	// As SDefinitionElementAnalysis::VarAst: the `var` the name is in (TryAnalyzeDefinitionLhs, LSA:22913-22918)
	const VerseInc::CExpressionBase& Element = *DefinitionNode.Element();
	const VerseInc::CExprVar* Var = Declaration.bVar ? static_cast<const VerseInc::CExprVar*>(&Element) : nullptr;
	check(Var == nullptr || (Element.GetNodeType() == VerseInc::EAstNodeType::Definition_Var && Var->Operand().Get() == Identifier));
	if (Var != nullptr && Var->HasAttributes())
	{
		// TODO: `var<..>`, ErrSemantic_VarAttributeMustBeInClassOrModule in a function or a control scope, after which its
		// attributes are analyzed and say who can write the local (LSA:22090-22121): with the attributes of a definition
		return false;
	}
	if (Identifier->Qualifier() && !IsLocalQualifier(Context, Analysis.Scope, *Identifier->Qualifier()))
	{
		// TODO: a qualifier of a definition in a control scope that is not `(local:)`, with what VerifyQualificationIsOk
		// reports of it (AnalyzeDefinitionQualifier, LSA:21763-21771, 21031-21041), and `local` with a qualifier or a
		// context of its own (ValidateBuiltInQualifier): with the qualifiers of definitions.
		// `(local:)X` is the local, and the conflicts of the definition are looked for among the locals and the parameters
		// alone (CheckLocals).
		return false;
	}
	if (DefinitionNode.IsNamed())
	{
		// TODO: `?X:t`, which is of a parameter
		return false;
	}

	// As CreateDataDefinition (LSA:21659): the local the collection made of the definition, in the scope the analysis is in
	const int32 Local = Tree.FindLocal(Definition);
	if (Local == -1 || Tree.Locals[Local].Scope != Analysis.CurrentScope || Tree.AnalyzedLocals[Local].Node != -1)
	{
		// TODO: a definition the collection made no local of, or one of another scope: one the analysis comes to another way
		// than CollectLocals walks
		return false;
	}

	if (Identifier->Qualifier())
	{
		// As VerifyQualificationIsOk of `(local:)` (LSA:21186-21197). The enclosing scope of the local is a control scope, or
		// the scope of the root.
		bool bInFunction = Tree.Locals[Local].Scope != -1 || Analysis.Scope.Get()->Kind == EScopeKind::Function;
		if (!VerseLegacy::VerseFN::UploadedAtFNVersion::ImprovedCheckForIncorrectUseOfLocal(Analysis.UploadedAtFNVersion))
		{
			// As GetScopeOfKind(CScope::EKind::Function)
			bInFunction = false;
			for (const FScope* Scope = Analysis.Scope.Get(); Scope != nullptr && !bInFunction; Scope = Scope->Parent.Identity.IsZero() ? nullptr : Scope->Parent.Get())
			{
				bInFunction = Scope->Kind == EScopeKind::Function;
			}
		}
		if (!bInFunction)
		{
			ReportGlitch(Analysis.Glitches, *Identifier->Qualifier(), VerseLegacy::EDiagnostic::ErrSemantic_InvalidQualifier,
				uLang::CUTF8String("The (%s:) qualifier should only be used on identifiers within functions.", Context.GetQueryData<FDefinitionAnalysisWords>()->LocalName.AsCString()));
		}
	}

	// Analyze the data's type expression (LSA:21777-21890). The types of the value: null of a definition with no value domain.
	const VerseInc::CExpressionBase* ValueDomain = DefinitionNode.ValueDomain().Get();
	TQueryHandle<FType> NegativeDataType;
	TQueryHandle<FType> PositiveDataType;
	FTypeExpression TypeExpression;
	if (ValueDomain != nullptr)
	{
		if (!AnalyzeValueDomainType(Analysis, *ValueDomain, TypeExpression))
		{
			return false;
		}
		NegativeDataType = TypeExpression.NegativeType;
		PositiveDataType = TypeExpression.PositiveType;
	}
	else if (Var != nullptr)
	{
		// The pointer of a `var` with no type takes any value and gives none (LSA:21865-21874)
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_MutableMissingType);
		NegativeDataType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
		PositiveDataType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
	}
	// Else only locals may use type inference, and a local is of a control scope (LSA:21875-21890): the type is the value's

	// The definition has no attribute that makes it externally writable (LSA:21793-21800): AnalyzeLocalAttributes
	if (!AnalyzeLocalAttributes(Analysis, DefinitionNode, *Identifier, Declaration, TypeExpression))
	{
		return false;
	}

	// The types of the definition, of its node and of its element (LSA:21832-21854). The element stays as it is, an
	// identifier that means nothing, of a `var` the CExprVar with it under it. A `var` with no type leaves each but the
	// definition's unset.
	TQueryHandle<FType> ResultType = PositiveDataType;
	TQueryHandle<FType> NameType = PositiveDataType;
	TQueryHandle<FType> PointerType;
	if (Var != nullptr)
	{
		PointerType = Context.Execute(PointerTypeQuery, NegativeDataType, PositiveDataType);
		Tree.SetLocalType(Local, Context.Execute(PointerTypeQuery, PositiveDataType, NegativeDataType), PointerType);
		ResultType = ValueDomain != nullptr ? PositiveDataType : PointerType;
		NameType = ValueDomain != nullptr ? PointerType : TQueryHandle<FType>();
	}
	else if (ValueDomain != nullptr)
	{
		// When a value domain is present, it determines the type of the definition
		Tree.SetLocalType(Local, NegativeDataType, PositiveDataType);
	}

	FAnalyzedDataDefinition DataDefinition;
	DataDefinition.Definition = Definition;
	const int32 NameNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Identifier_Unresolved, GetSourceId(Analysis, *Identifier), IsMapped(*Identifier), NameType);
	DataDefinition.Element = NameNode;
	if (Var != nullptr)
	{
		const TQueryHandle<FType> ReferenceType = ValueDomain != nullptr ? TQueryHandle<FType>(Context.Execute(ReferenceTypeQuery, NegativeDataType, PositiveDataType)) : TQueryHandle<FType>();
		DataDefinition.Element = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Definition_Var, GetSourceId(Analysis, *Var), IsMapped(*Var), ReferenceType, MakeArrayView(&NameNode, 1));
	}

	// Analyze the data's value expression (LSA:21894-22024)
	if (DefinitionNode.Value())
	{
		Analysis.DataMembers.Push(Definition);
		ON_SCOPE_EXIT { Analysis.DataMembers.Pop(); };
		if (!AnalyzeDataDefinitionValue(Analysis, DefinitionNode, NegativeDataType, PositiveDataType, PointerType, ExprCtx, DataDefinition.Value))
		{
			return false;
		}

		if (NegativeDataType.IsNullOrEmpty() && !IsExternalPackage(*Analysis.Scope.Get()))
		{
			// When no desired type is specified, the definition's type is the rhs's type (LSA:21979-21989): of the definition,
			// of its node and of its element. Every node that is analyzed has its type when it is made. A type that is a flow
			// type that can still change, as that of a call of a function with type variables, is the local's as it is: a use
			// of the local has the flow type.
			ResultType = Tree.Nodes[DataDefinition.Value].ResultType;
			Tree.SetResultType(NameNode, ResultType);
			if (!IsUnknownType(Analysis, ResultType))
			{
				Tree.SetLocalType(Local, Context.Execute(GlobalTypeQuery, ETypeKind::Any), ResultType);
			}
		}
	}
	else
	{
		// A control scope, and no scope a root is analyzed in is inside a type scope (IsInsideTypeScope, LSA:22018-22024)
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_MissingValueInitializer, "Data definitions at this scope must be initialized with a value.");
	}

	// The CExprDataDefinition takes the place of the definition, with its mapping (LSA:21706-21715)
	OutNode = Tree.AddDataDefinition(GetSourceId(Analysis, DefinitionNode), IsMapped(DefinitionNode), ResultType, DataDefinition);

	// A mutable data definition allocates. The scope of a local is a control scope, whose logical scope is no module
	// (LSA:21717-21729): required here, of the node the tree has by now.
	return Var == nullptr || RequireEffects(Analysis, OutNode, FEffectSet(EVerseEffect::Allocates), ExprCtx.AllowedEffects, "mutable data definition");
}

bool AnalyzeDefinition(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeDefinition (LSA:20869-20940, 21278-21385)
	const VerseInc::CExpressionBase* Element = DefinitionNode.Element().Get();
	if (Element == nullptr || Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Set)
	{
		// TODO: `set M[K] : false`, which removes a key of a map (LSA:20871-20913), any other `set` on the left and a
		// definition with no left side, ErrSemantic_LhsNotDefineable (LSA:20932-20938): a local that is set
		return false;
	}
	if (ExprCtx.ResultContext == EResultContext::ResultIsUsedAsQualifier)
	{
		// TODO: ErrSemantic_InvalidQualifier (LSA:20923-20929)
		return false;
	}

	if (!IsControlScope(Analysis))
	{
		// TODO: a definition directly in an attribute expression, ErrSemantic_InvalidAttribute (_Context._AttributeScope,
		// LSA:21282-21292): the root of an attribute is analyzed in no control scope
		// TODO: a definition in a default initializer that is in no nested control scope, of a package below the upload
		// version that scopes definitions to default initializers (LSA:21950-21953): it is a member of the scope of the
		// root, which the queries of that scope's members do not list
		return false;
	}

	// As TryAnalyzeDefinitionLhs and the branches of AnalyzeDefinition: what the definition defines, from its syntax
	const TQueryHandle<FDefinition> Definition = Analysis.Context.Execute(DefinitionQuery, MakeAstNodeRef(Analysis.Owner, DefinitionNode), TLazyQueryHandle<FScope>(Analysis.Scope), EDefinitionSite::Local);
	const FDefinition& Declaration = *Definition.Get();
	if (Declaration.Kind == EDeclarationKind::Data)
	{
		return AnalyzeLocalDataDefinition(Analysis, DefinitionNode, Definition, ExprCtx, OutNode);
	}
	if (Declaration.Kind == EDeclarationKind::TypeDefinition || Declaration.Kind == EDeclarationKind::Module)
	{
		// As AnalyzeTypeDefinition (LSA:22613-22641)
		const VerseInc::CExprIdentifierUnresolved* Identifier = GetDefinedName(DefinitionNode);
		if (Declaration.bLive)
		{
			// TODO: a live type
			return false;
		}

		// Require that the identifier isn't a reserved symbol. No class in a control scope is Epic's `markup` class.
		RequireNonReservedSymbol(Analysis.Context, *Identifier, Analysis.Scope.Get()->Package.Get()->EffectiveVerseVersion, Analysis.UploadedAtFNVersion, Analysis.Glitches);

		// For now, only allow type definitions at module scope
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Type definitions are not yet implemented outside of a module scope.");
		OutNode = AddError(Analysis, DefinitionNode);
		return true;
	}

	// TODO: a function, ErrSemantic_Unimplemented, "Functions declared at this scope are not supported.", after which it is
	// analyzed as any other (AnalyzeFunctionDefinition, LSA:9849): with functions in a body. A left side that cannot be
	// defined, ErrSemantic_LhsNotDefineable and the error that keeps what the definition has under it (LSA:21299-21307),
	// or of a type and an `import` the error that has no mapping (LSA:22617-22623, 22777-22793);
	// with no left side also ErrSemantic_ExpectedDefinition before it (TryAnalyzeDefinitionLhs, AppendExpectedDefinitionError).
	// A type the name of whose former may be defined (LSA:21333-21348), and `import` (AnalyzeImport, LSA:21349-21352).
	return false;
}
