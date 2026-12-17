// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ExpressionAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ControlFlowAnalysis.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionConflictQueries.h"
#include "Compiler/DefinitionFormAnalysis.h"
#include "Compiler/DefinitionNameQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/ExpressionAttributeAnalysis.h"
#include "Compiler/LocalFunctionAnalysis.h"
#include "Compiler/LocalQualifierAnalysis.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ReactiveAnalysis.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeFormerAnalysis.h"
#include "Compiler/TypePositionValueQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UsingAnalysis.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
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
	static constexpr bool bUsesPackedSerializer = true;

	// The module and the name of the leaderboard class (CSemanticProgram::_leaderboardClassDefinition)
	FOffsetString LeaderboardModulePath;
	FOffsetString LeaderboardClassName;

	// As _LocalName
	FOffsetString LocalName;

	// `import`
	FOffsetString ImportCall;
};
NESS_REFLECT_STRUCT(, FDefinitionAnalysisWords, void, LeaderboardModulePath, LeaderboardClassName, LocalName, ImportCall);

static FDefinitionAnalysisWords MakeDefinitionAnalysisWords()
{
	FDefinitionAnalysisWords Words;
	Words.LeaderboardModulePath = "/Verse.org/Leaderboards";
	Words.LeaderboardClassName = "player_leaderboard";
	Words.LocalName = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Local));
	Words.ImportCall = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Import));
	return Words;
}

void AddDefinitionAnalysis(FQueryRegistration& Registration)
{
	Registration.AddData(MakeDefinitionAnalysisWords());

	// For the ambiguity of a local. Its name is checked with the reserved symbols AddTypeExpressionAnalysis adds.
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
	const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Project, VerseLegacy::EPackageRole::Source, Words.LeaderboardModulePath);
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

bool AnalyzeDataDefinitionValue(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Definition, const VerseInc::CExpressionBase& Value, const TQueryHandle<FType>& NegativeValueType,
	const TQueryHandle<FType>& PositiveValueType, const TQueryHandle<FType>& PointerType, bool bLive, const FEffectSet& ValueDomainEffects, const FExprCtx& ExprCtx, int32& OutNode)
{
	// The type of a definition with no value domain is not known yet, and is no leaderboard (GetAsLeaderboardType)
	if (Value.GetNodeType() == VerseInc::EAstNodeType::MacroCall && !PositiveValueType.IsNullOrEmpty())
	{
		bool bLeaderboard = false;
		// The type may be a flow type, of data typed by a call of a parametric type
		if (!IsLeaderboardType(Analysis.Context, Analysis.Project, Analysis.UploadedAtFNVersion, GetNormalType(Analysis, PositiveValueType), bLeaderboard) || bLeaderboard)
		{
			// TODO: a macro call that is the value of a leaderboard, which ValidateLeaderboard rewrites before it is analyzed
			// (LSA:21927-21931, 21221-21275), and bIsValidLeaderboard, which an archetype reads (LSA:19419): with archetypes
			return false;
		}
	}

	// The value of a definition is analyzed as that of any body is (EnqueueDeferredTask, LSA:22016)
	TGuardValue<bool> FormsNotImplementedGuard(Analysis.bFormsNotImplemented, false);

	// Analyze the value expression
	FExprCtx RightCtx = ExprCtx.WithResultIsUsed(NegativeValueType);

	// The effects the value of a live definition may have (LSA:21933-21939)
	if (bLive)
	{
		RightCtx = WithLiveDefinitionValueEffects(Analysis.Context, RightCtx);
	}

	// As AnyOf(_Context._DataMembers, EnclosingScopeIsNotControl) (LSA:21944-21954): the value is then in a default
	// initializer, a nested control scope
	TOptional<TGuardValue<int32>> MaybeScopeGuard;
	const bool bDefaultInitializer = Analysis.DataMembers.ContainsByPredicate(&EnclosingScopeIsNotControl);
	if (!bDefaultInitializer && IsInDataOfNoControlScope(Analysis))
	{
		// TODO: a local of a member of a class written in the value domain of data of a module, whose value the legacy
		// analyzer has in the default initializer of that data: the scope of it, which CollectLocals does not make
		return false;
	}
	if (bDefaultInitializer)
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

	// The value of a definition with `live` on its left side is in a capture scope, which a `return` or a `break` may not
	// leave (IsLiveValue, LSA:21955-21961)
	TOptional<TGuardValue<int32>> MaybeLiveScopeGuard;
	TOptional<TGuardValue<FSkipContext>> MaybeReturnableGuard;
	TOptional<TGuardValue<FSkipContext>> MaybeBreakableGuard;
	if (Analysis.DataMembers.Last().Get()->bLive)
	{
		int32 LiveScope = -1;
		if (!EnterControlScope(Analysis, GetSourceId(Analysis, Definition), LiveScope))
		{
			return false;
		}
		MaybeLiveScopeGuard.Emplace(Analysis.CurrentScope, LiveScope);
		const FSkipContext DataDefinition{true, VerseInc::EAstNodeType::Definition_Data, GetSourceId(Analysis, Definition)};
		MaybeReturnableGuard.Emplace(Analysis.Returnable, DataDefinition);
		MaybeBreakableGuard.Emplace(Analysis.Breakable, DataDefinition);
	}

	int32 ValueNode = -1;
	if (!AnalyzeExpression(Analysis, Value, RightCtx, ValueNode))
	{
		return false;
	}

	// The effects of the value domain, which are none of one that denotes a type (LSA:21966)
	if (!RequireEffects(Analysis, Definition, ValueDomainEffects, RightCtx.AllowedEffects, "default value"))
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

bool NamesVisibleLocal(FExpressionAnalysis& Analysis, const VerseInc::CAstNode& Node)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		const uLang::CUTF8StringView Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText();
		if (!Analysis.Tree.FindVisibleLocals(Analysis.CurrentScope, Name).IsEmpty() || MayNameUsingInstanceMember(Analysis, Analysis.CurrentScope, uLang::CUTF8String(Name)))
		{
			return true;
		}
	}

	bool bNames = false;
	Node.VisitChildrenLambda([&Analysis, &bNames](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bNames = bNames || NamesVisibleLocal(Analysis, Child);
	});
	return bNames;
}

bool ResolveDefinitionWithLocals(FExpressionAnalysis& Analysis, int32 Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier, TArray<TQueryHandle<FDefinition>>& OutDefinitions)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;

	// A local is of a control scope, whose qualifier is `(local:)` (CLogicalScope::AsQualifier): any other finds none
	const TArray<int32> Locals = Qualifier.IsUnspecified() || Qualifier.IsLocal() ? Tree.FindVisibleLocals(Scope, Name.ToStringView()) : TArray<int32>();

	// What the scopes around the tree's have: from the scope of the function Scope is in, or from that of the root
	TQueryHandle<FScope> FunctionScope = GetLookupScope(Analysis, Scope);
	const TConstArrayView<TQueryHandle<FDefinition>> Outer = Analysis.Context.Execute(ResolveDefinitionQuery, FunctionScope, Name, Qualifier, FunctionScope.Get()->Package).Get()->Definitions;

	// The locals of the scope of the root, and of that of a function written in it, are of the function's scope, which has
	// its parameters before them
	TArray<TQueryHandle<FDefinition>> Definitions;
	int32 NumParameters = 0;
	for (int32 TreeScope = Scope;; TreeScope = Tree.Scopes[TreeScope].Parent)
	{
		const bool bFunctionScope = TreeScope == -1 || !Tree.Scopes[TreeScope].Function.Identity.IsZero();
		while (bFunctionScope && NumParameters < Outer.Num() && IsFunctionMember(*Outer[NumParameters].Get()) && Outer[NumParameters].Get()->Scope == FunctionScope)
		{
			Definitions.Add(Outer[NumParameters++]);
		}
		for (const int32 Local : Locals)
		{
			if (Tree.Locals[Local].Scope == TreeScope)
			{
				Definitions.Add(Tree.Locals[Local].Definition);
			}
		}
		if (TreeScope == -1)
		{
			break;
		}
		if (bFunctionScope)
		{
			// The scope the function is written in: that of the function around it, or of the root
			FunctionScope = Tree.Scopes[TreeScope].Function.Get()->Scope;
		}
	}
	Definitions.Append(Outer.GetData() + NumParameters, Outer.Num() - NumParameters);
	OutDefinitions = MoveTemp(Definitions);

	// Finding definitions in any `using` instances
	return FindUsingInstanceMembers(Analysis, Scope, Name, Qualifier, OutDefinitions, nullptr);
}

bool SetLocalsNotMade(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	const int32 FirstPosition = GetPosition(Analysis, Node);
	const int32 LastPosition = GetLastPosition(Analysis, Node);
	for (int32 Analyzed = 0; Analyzed < Tree.Nodes.Num(); ++Analyzed)
	{
		const int32 Used = IsIdentifierNode(Tree.Nodes[Analyzed].GetNodeType()) ? Tree.FindLocal(Tree.GetIdentifier(Analyzed).Definition) : -1;
		if (Used != -1 && Tree.Locals[Used].Position >= FirstPosition && Tree.Locals[Used].Position <= LastPosition)
		{
			// TODO: a use that is written before the node and means a local under it: the legacy analyzer finds no definition
			return false;
		}
	}
	Tree.SetLocalsNotMade(FirstPosition, LastPosition);
	return true;
}

bool IsLocalWithNoTypeYet(const FExpressionAnalysis& Analysis, const FDefinition& Local)
{
	const VerseInc::CAstNode* LocalNode = IsLocal(Local) ? Local.Node.Get() : nullptr;
	return Analysis.bFormsNotImplemented && LocalNode != nullptr && !Local.bVar && !Local.bLive && LocalNode->GetNodeType() == VerseInc::EAstNodeType::Definition
		&& !static_cast<const VerseInc::CExprDefinition*>(LocalNode)->ValueDomain();
}

bool CheckLocals(FExpressionAnalysis& Analysis)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	TArray<bool> InConflict;
	InConflict.SetNumZeroed(Tree.Locals.Num());
	for (int32 Local = 0; Local < Tree.Locals.Num(); ++Local)
	{
		if (Tree.AnalyzedLocals[Local].bNotMade)
		{
			continue;
		}
		if (Tree.AnalyzedLocals[Local].Node == -1)
		{
			// TODO: a local the analysis did not come to, as one under a node that an error takes the place of: the legacy
			// analyzer makes no definition of it, and the lists have it, as CollectLocals repeats the dispatch of the analysis
			// functions. With the node it is under.
			return false;
		}
		if (IsGeneratedLocal(*Tree.Locals[Local].Definition.Get()))
		{
			// A generated symbol names nothing else: the local is ambiguous with nothing but a generated local of a scope around it
			if (Tree.FindVisibleLocals(Tree.Locals[Local].Scope, Tree.Locals[Local].Definition.Get()->Name.ToStringView(), true).Num() != 1)
			{
				// TODO: ErrSemantic_AmbiguousDefinition of a name that is generated in a nested scope before the scope around it
				// generates the same (GenerateUniqueName, LSA:23718-23731), as of `for{X : Xs, for{Y : Xs; Y}, X}`
				return false;
			}
			continue;
		}
		const FAnalyzedNode& LocalNode = Tree.Nodes[Tree.AnalyzedLocals[Local].Node];
		if (LocalNode.GetNodeType() == VerseInc::EAstNodeType::Definition_Data && Tree.GetDataDefinition(Tree.AnalyzedLocals[Local].Node).Element == -1)
		{
			// The value of a `case` and a binding of the pattern of an arm are made with no node of their name, and no task
			// is queued for them (AnalyzeMacroCall_Case, LSA:18043; DeclareBindingFromArg, LSA:17654)
			continue;
		}
		if (LocalNode.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			// The key or the value of an iteration whose other side is no identifier: nothing is required of it
			// (AnalyzeFilterExpressionAst, LSA:18947)
			continue;
		}

		// As the task RequireUnambiguousDefinition queues for the local (LSA:21773-21774), which runs when every definition
		// is made and has its type
		if (!RequireUnambiguousLocal(Analysis, Local, InConflict))
		{
			return false;
		}
		if (Tree.Locals[Local].Definition.Get()->Kind == EDeclarationKind::Function && !CheckLocalFunction(Analysis, Local))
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
	case VerseInc::EAstNodeType::MacroCall:
		// `type{..}`, whose names are looked up from scopes of its own
		return AreTypeMacroUsesHandled(Analysis, TypeScope, static_cast<const VerseInc::CExprMacroCall&>(Node),
			[&Analysis, &TypeScope](const VerseInc::CAstNode& Part) { return AreTypeUsesHandled(Analysis, TypeScope, Part); });
	default:
		// TODO: every other expression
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
	case ETypeKind::Union:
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
// analyzer reports nothing of it that is not reported here. False, with nothing reported, if it is not handled so.
static bool AnalyzeValueDomainType(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& ValueDomain, FTypeExpression& OutTypeExpression)
{
	IQueryContext& Context = Analysis.Context;
	if (NamesVisibleLocal(Analysis, ValueDomain))
	{
		// A type expression that names a local, this one too: the legacy analyzer analyzes it in the local's scope, and the
		// type expression analysis looks a name up from the scope of the root, which has no local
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
	// What it reports is the root's where the answer is taken: the type is analyzed as an expression where it is not
	FGlitchList TypeGlitches;
	TypeScope.Glitches = &TypeGlitches;
	FDefinitionUse TypeUse = MakeDefinitionUse(Analysis);
	TypeUse.Glitches = &TypeGlitches;
	TypeScope.UseChecks = &TypeUse;

	// What a declaration makes the unknown type of where its type is written is analyzed as an expression in a local's
	TArray<FTypePositionValue> NoTypes;
	TypeScope.Values = &NoTypes;
	AnalyzeTypeExpression(Context, Analysis.Project, TypeScope, ValueDomain, OutTypeExpression);
	if (OutTypeExpression.Kind != ETypeExpressionKind::IsType || !NoTypes.IsEmpty())
	{
		// Not handled, or not a type, as a function is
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
	if (!AnalyzeTypeMacroDefaults(Analysis, TypeScope, ValueDomain, TypeGlitches))
	{
		return false;
	}
	Append(Analysis.Glitches, TypeGlitches);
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

void RequireLocalQualifierInFunction(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Qualifier, int32 Local)
{
	// The enclosing scope of the local is a control scope, or the scope of the root
	bool bInFunction = Analysis.Tree.Locals[Local].Scope != -1 || Analysis.Scope.Get()->Kind == EScopeKind::Function;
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
		ReportGlitch(Analysis.Glitches, Qualifier, VerseLegacy::EDiagnostic::ErrSemantic_InvalidQualifier,
			uLang::CUTF8String("The (%s:) qualifier should only be used on identifiers within functions.", Analysis.Context.GetQueryData<FDefinitionAnalysisWords>()->LocalName.AsCString()));
	}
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
		// Don't allow extension data members (LSA:21645-21653): no definition is made of the name or of what is under the
		// definition, which is not analyzed, and the error has no mapping
		if (!SetLocalsNotMade(Analysis, DefinitionNode))
		{
			return false;
		}
		ReportGlitch(Analysis.Glitches, *Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Data member extension fields are not yet implemented.");
		OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Error_, GetSourceId(Analysis, DefinitionNode), false, TQueryHandle<FType>());
		return true;
	}

	// As ValidateDefinitionIdentifier (LSA:21655)
	RequireNonReservedSymbol(Context, *Identifier, Analysis.Scope.Get()->Package.Get()->EffectiveVerseVersion, Analysis.UploadedAtFNVersion, Analysis.Glitches);

	if (Declaration.bLive && !IsReactiveProgrammingEnabled(Context))
	{
		// As LSA:21666-21674. The scope of a local is a control scope: no class (LSA:21675-21681), and its logical scope no
		// module (LSA:21750-21758).
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier, "Unknown identifier `live`.");
	}

	// As SDefinitionElementAnalysis::VarAst and bIsLive: the `var` or the `live` the name is in (TryAnalyzeDefinitionLhs,
	// LSA:22913-22924). `var live` is the `var`.
	const VerseInc::CExpressionBase& Element = *DefinitionNode.Element();
	const VerseInc::CExprVar* Var = Declaration.bVar ? static_cast<const VerseInc::CExprVar*>(&Element) : nullptr;
	check(Var == nullptr || (Element.GetNodeType() == VerseInc::EAstNodeType::Definition_Var && Var->Operand().Get() == Identifier));
	check(!Declaration.bLive || Var != nullptr || Element.GetNodeType() == VerseInc::EAstNodeType::Definition_Live);

	// As IsVar() || IsLive(): the definition is a pointer to its value
	const bool bPointer = Declaration.bVar || Declaration.bLive;
	// `(local:)X` is the local, and the conflicts of the definition are looked for among the locals and the parameters
	// alone (CheckLocals)
	const bool bLocalQualifier = Identifier->Qualifier() && IsLocalQualifier(Context, Analysis.Scope, *Identifier->Qualifier());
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

	if (bLocalQualifier)
	{
		RequireLocalQualifierInFunction(Analysis, *Identifier->Qualifier(), Local);
	}
	else if (Identifier->Qualifier() && !AnalyzeLocalDefinitionQualifier(Analysis, *Identifier, Local))
	{
		// As AnalyzeDefinitionQualifier (LSA:21763-21771)
		return false;
	}

	// Analyze the data's type expression (LSA:21777-21890). The types of the value: null of a definition with no value domain.
	const VerseInc::CExpressionBase* ValueDomain = DefinitionNode.ValueDomain().Get();
	TQueryHandle<FType> NegativeDataType;
	TQueryHandle<FType> PositiveDataType;
	FTypeExpression TypeExpression;
	FEffectSet ValueDomainEffects;
	int32 ValueDomainNode = -1;
	if (ValueDomain != nullptr)
	{
		if (!AnalyzeValueDomainType(Analysis, *ValueDomain, TypeExpression))
		{
			// Not a type the type expression analysis has: as an expression, which may name a local and be a function
			FTypeTypes DataTypes;
			if (!AnalyzeValueDomainExpression(Analysis, *ValueDomain, Definition, ExprCtx, DataTypes, ValueDomainNode))
			{
				return false;
			}
			TypeExpression.Kind = ETypeExpressionKind::IsType;
			TypeExpression.NegativeType = DataTypes.NegativeType;
			TypeExpression.PositiveType = DataTypes.PositiveType;
			ValueDomainEffects = DataTypes.Effects;
			if ((ValueDomainEffects[EVerseEffect::Reads] && bPointer) || (ValueDomainEffects != FEffectSet() && IsInDataOfNoControlScope(Analysis)))
			{
				// TODO: a `var` or a `live` whose type is a function with `reads`, with reactive values. And the effects a
				// default initializer allows of a function as the type (LSA:21944-21966).
				return false;
			}
		}
		else
		{
			// What is under a type the type expression analysis has is its own: no local of the body is made of it
			Tree.SetLocalsNotMade(GetPosition(Analysis, *ValueDomain), GetLastPosition(Analysis, *ValueDomain));
		}
		NegativeDataType = TypeExpression.NegativeType;
		PositiveDataType = TypeExpression.PositiveType;
	}
	else if (bPointer)
	{
		// The pointer of a `var` or a `live` with no type takes any value and gives none (LSA:21865-21874)
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_MutableMissingType);
		NegativeDataType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
		PositiveDataType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
	}
	else if (Analysis.CurrentScope != -1 && Tree.Scopes[Analysis.CurrentScope].bType)
	{
		// TODO: data with no value domain in the scope of a `type{..}` of a body, ErrSemantic_ExpectedType and the unknown
		// type (LSA:21875-21887)
		return false;
	}
	// Else only locals may use type inference, and a local is of a control scope (LSA:21875-21890): the type is the value's

	// The definition has no attribute that makes it externally writable (LSA:21793-21800): the attributes of a local
	if (!AnalyzeLocalDefinitionAttributes(Analysis, DefinitionNode, *Identifier, Var, Declaration, TypeExpression))
	{
		return false;
	}

	// A function with `reads` as the type makes the data live (CDataDefinition::IsLive): reported of data that is no `var`
	// and has no `live` on its left side (LSA:21803-21810)
	const bool bLiveValueDomain = ValueDomainEffects[EVerseEffect::Reads];
	Tree.AnalyzedLocals[Local].ValueDomainEffects = ValueDomainEffects;
	if (bLiveValueDomain)
	{
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "Functions with `reads` effect may only be used in type position on mutable data.");
	}

	// The types of the definition, of its node and of its element (LSA:21832-21854). The element stays as it is, an
	// identifier that means nothing, of a `var` the CExprVar and of a `live` the CExprLive with it under it. A `var` or a
	// `live` with no type leaves each but the definition's unset. The element of data that is live by its value domain
	// is the identifier, a reference.
	TQueryHandle<FType> ResultType = PositiveDataType;
	TQueryHandle<FType> NameType = PositiveDataType;
	TQueryHandle<FType> PointerType;
	if (bPointer)
	{
		PointerType = Context.Execute(PointerTypeQuery, NegativeDataType, PositiveDataType);
		Tree.SetLocalType(Local, Context.Execute(PointerTypeQuery, PositiveDataType, NegativeDataType), PointerType);
		ResultType = ValueDomain != nullptr ? PositiveDataType : PointerType;
		NameType = ValueDomain != nullptr ? PointerType : TQueryHandle<FType>();
	}
	else if (bLiveValueDomain)
	{
		PointerType = Context.Execute(PointerTypeQuery, NegativeDataType, PositiveDataType);
		Tree.SetLocalType(Local, Context.Execute(PointerTypeQuery, PositiveDataType, NegativeDataType), PointerType);
		NameType = Context.Execute(ReferenceTypeQuery, NegativeDataType, PositiveDataType);
	}
	else if (ValueDomain != nullptr)
	{
		// When a value domain is present, it determines the type of the definition
		Tree.SetLocalType(Local, NegativeDataType, PositiveDataType);
	}

	FAnalyzedDataDefinition DataDefinition;
	DataDefinition.Definition = Definition;

	// As SetValueDomain (LSA:21784-21787), of a value domain that is analyzed as an expression
	DataDefinition.ValueDomain = ValueDomainNode;
	const int32 NameNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Identifier_Unresolved, GetSourceId(Analysis, *Identifier), IsMapped(*Identifier), NameType);
	DataDefinition.Element = NameNode;
	if (bPointer)
	{
		const TQueryHandle<FType> ReferenceType = ValueDomain != nullptr ? TQueryHandle<FType>(Context.Execute(ReferenceTypeQuery, NegativeDataType, PositiveDataType)) : TQueryHandle<FType>();
		DataDefinition.Element = Tree.AddAnalyzedNode(Element.GetNodeType(), GetSourceId(Analysis, Element), IsMapped(Element), ReferenceType, MakeArrayView(&NameNode, 1));
	}

	// Analyze the data's value expression (LSA:21894-22024)
	if (DefinitionNode.Value())
	{
		const int32 LastPosition = GetLastPosition(Analysis, DefinitionNode);
		if (Analysis.bFormsNotImplemented && Tree.Locals.ContainsByPredicate([&Tree, Local, LastPosition](const FCollectedLocal& Other)
			{
				return Other.Scope == Tree.Locals[Local].Scope && Other.Position > Tree.Locals[Local].Position && Other.Position <= LastPosition;
			}))
		{
			// TODO: a local of this scope written in the value of this one, in the body of a function with no return type
			// or in a type of a declaration: the legacy analyzer makes it with the value, after the rest, where a use of it
			// finds nothing (LSA:22016)
			return false;
		}

		Analysis.DataMembers.Push(Definition);
		ON_SCOPE_EXIT { Analysis.DataMembers.Pop(); };
		if (!AnalyzeDataDefinitionValue(Analysis, DefinitionNode, *DefinitionNode.Value(), NegativeDataType, PositiveDataType, PointerType, Declaration.bLive || bLiveValueDomain, FEffectSet(), ExprCtx,
				DataDefinition.Value))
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
	else if (!IsInsideTypeScope(Analysis))
	{
		// A control scope that is not inside a type scope (LSA:22018-22024)
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_MissingValueInitializer, "Data definitions at this scope must be initialized with a value.");
	}

	// The CExprDataDefinition takes the place of the definition, with its mapping (LSA:21706-21715)
	OutNode = Tree.AddDataDefinition(GetSourceId(Analysis, DefinitionNode), IsMapped(DefinitionNode), ResultType, DataDefinition);

	// The effects of a function that is the type, which the value is put through (LSA:21966): of the node the tree has by
	// now, against what the value may have
	const bool bLive = Declaration.bLive || bLiveValueDomain;
	if (DefinitionNode.Value() && ValueDomainEffects != FEffectSet()
		&& !RequireEffects(Analysis, OutNode, ValueDomainEffects, (bLive ? WithLiveDefinitionValueEffects(Context, ExprCtx) : ExprCtx).AllowedEffects, "default value"))
	{
		return false;
	}

	// What a value domain that is a function names is no less accessible than the local (LSA:22405-22423)
	if (ValueDomainNode != -1 && !RequireAccessibleValueDomain(Analysis, DefinitionNode, Definition, ValueDomainNode))
	{
		return false;
	}

	// A mutable data definition allocates. The scope of a local is a control scope, whose logical scope is no module
	// (LSA:21717-21729): required here, of the node the tree has by now.
	if (Var != nullptr && !RequireEffects(Analysis, OutNode, FEffectSet(EVerseEffect::Allocates), ExprCtx.AllowedEffects, "mutable data definition"))
	{
		return false;
	}

	// So does a live one that has a value domain (LSA:21855-21859)
	return !bLive || ValueDomain == nullptr || RequireEffects(Analysis, OutNode, FEffectSet(EVerseEffect::Allocates), ExprCtx.AllowedEffects, "live data definition");
}

bool AnalyzeGeneratedLocalDefinition(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Value, int32 Local, const FExprCtx& ExprCtx, int32& OutNode)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	check(Tree.Locals[Local].Scope == Analysis.CurrentScope && Tree.AnalyzedLocals[Local].Node == -1);
	const TQueryHandle<FDefinition> Definition = Tree.Locals[Local].Definition;

	// The definition is mapped as its value is, and is the node the scopes of the value are made of. Its name has no mapping.
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, Value);
	FAnalyzedDataDefinition DataDefinition;
	DataDefinition.Definition = Definition;
	DataDefinition.Element = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Identifier_Unresolved, Source, false, TQueryHandle<FType>());

	// Analyze the data's value expression (LSA:21894-22024)
	TQueryHandle<FType> ResultType;
	{
		Analysis.DataMembers.Push(Definition);
		ON_SCOPE_EXIT { Analysis.DataMembers.Pop(); };
		if (!AnalyzeDataDefinitionValue(Analysis, Value, Value, TQueryHandle<FType>(), TQueryHandle<FType>(), TQueryHandle<FType>(), Definition.Get()->bLive, FEffectSet(), ExprCtx, DataDefinition.Value))
		{
			return false;
		}
	}
	if (!IsExternalPackage(*Analysis.Scope.Get()))
	{
		// When no desired type is specified, the definition's type is the rhs's type (LSA:21979-21989)
		ResultType = Tree.Nodes[DataDefinition.Value].ResultType;
		Tree.SetResultType(DataDefinition.Element, ResultType);
		if (!IsUnknownType(Analysis, ResultType))
		{
			Tree.SetLocalType(Local, Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Any), ResultType);
		}
	}

	// The CExprDataDefinition takes the place of the definition, with its mapping (LSA:21706-21715)
	OutNode = Tree.AddDataDefinition(Source, IsMapped(Value), ResultType, DataDefinition);
	return true;
}

bool AnalyzeDefinition(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeDefinition (LSA:20869-20940, 21278-21385)
	if (IsMapRemoval(Analysis.Context, DefinitionNode))
	{
		return AnalyzeMapRemoval(Analysis, DefinitionNode, ExprCtx, OutNode);
	}
	if (ExprCtx.ResultContext == EResultContext::ResultIsUsedAsQualifier)
	{
		// TODO: ErrSemantic_InvalidQualifier (LSA:20923-20929)
		return false;
	}
	if (!IsDefinitionLhsDefineable(DefinitionNode))
	{
		return AnalyzeDefinitionLhsNotDefineable(Analysis, DefinitionNode, OutNode);
	}

	if (IsDirectlyInAttribute(Analysis))
	{
		return AnalyzeDefinitionInAttribute(Analysis, DefinitionNode, OutNode);
	}

	const bool bTypeScope = Analysis.CurrentScope != -1 ? Analysis.Tree.Scopes[Analysis.CurrentScope].bType : Analysis.bTypeScopeRoot;
	const VerseInc::CExpressionBase* Element = DefinitionNode.Element().Get();
	const VerseInc::CExpressionBase* Value = DefinitionNode.Value().Get();
	if (Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && Value != nullptr && Value->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation
		&& VerseInc::IsPlainIdentifier(*static_cast<const VerseInc::CExprInvocation&>(*Value).GetCallee(), Analysis.Context.GetQueryData<FDefinitionAnalysisWords>()->ImportCall))
	{
		// As AnalyzeImport: the left side is a simple name, and an `import` is a direct member of a module or snippet. One
		// in any other scope, or written in another definition, is an error.
		if (!IsControlScope(Analysis) && !bTypeScope && IsModuleOrSnippet(*Analysis.Scope.Get()) && Analysis.Owner.Get()->GetNodeType() != VerseInc::EAstNodeType::Definition)
		{
			// TODO: in the operand of a `using` of a module, where it is a definition of the module
			return false;
		}
		if (DefinitionNode.ValueDomain() || static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element).Context())
		{
			ReportGlitch(Analysis.Glitches, *Element, VerseLegacy::EDiagnostic::ErrSemantic_LhsNotDefineable);
		}
		else
		{
			ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "`import` may currently only occur in module scope.");
		}
		OutNode = AddError(Analysis, DefinitionNode);
		return true;
	}
	if (!IsControlScope(Analysis) && !bTypeScope)
	{
		// Data of the scope of a `type{..}` with a value domain is analyzed as a local is.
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
	if (Declaration.Kind == EDeclarationKind::Function)
	{
		return AnalyzeLocalFunctionDefinition(Analysis, DefinitionNode, Definition, ExprCtx, OutNode);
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

	// TODO: a left side that cannot be defined, ErrSemantic_LhsNotDefineable and the error that keeps what the definition
	// has under it (LSA:21299-21307), or of a type and an `import` the error that has no mapping (LSA:22617-22623, 22777-22793);
	// with no left side also ErrSemantic_ExpectedDefinition before it (TryAnalyzeDefinitionLhs, AppendExpectedDefinitionError).
	// A type the name of whose former may be defined (LSA:21333-21348), and `import` (AnalyzeImport, LSA:21349-21352).
	return false;
}
