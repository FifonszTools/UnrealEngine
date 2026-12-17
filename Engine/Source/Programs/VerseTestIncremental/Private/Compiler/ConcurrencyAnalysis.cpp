// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ConcurrencyAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Misc/AssertionMacros.h"
#include "Templates/Function.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The words the analysis of the macros takes by name
struct FConcurrencyWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// As _InnateMacros._spawn, _sync, _race, _rush and _branch
	FOffsetString SpawnMacro;
	FOffsetString SyncMacro;
	FOffsetString RaceMacro;
	FOffsetString RushMacro;
	FOffsetString BranchMacro;

	// The module and the name of the function of the task class (CSemanticProgram::_taskFunction)
	FOffsetString TaskModulePath;
	FOffsetString TaskFunctionName;
};
NESS_REFLECT_STRUCT(, FConcurrencyWords, void, SpawnMacro, SyncMacro, RaceMacro, RushMacro, BranchMacro, TaskModulePath, TaskFunctionName);

void AddConcurrencyAnalysis(FQueryRegistration& Registration)
{
	FConcurrencyWords Words;
	Words.SpawnMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Spawn));
	Words.SyncMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Sync));
	Words.RaceMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Race));
	Words.RushMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Rush));
	Words.BranchMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Branch));
	Words.TaskModulePath = "/Verse.org/Concurrency";
	Words.TaskFunctionName = "task";
	Registration.AddData(MoveTemp(Words));
}

const FOffsetString& GetConcurrencyMacroWord(IQueryContext& Context, EConcurrencyMacro Macro)
{
	const FConcurrencyWords& Words = *Context.GetQueryData<FConcurrencyWords>();
	switch (Macro)
	{
	case EConcurrencyMacro::Spawn:
		return Words.SpawnMacro;
	case EConcurrencyMacro::Sync:
		return Words.SyncMacro;
	case EConcurrencyMacro::Race:
		return Words.RaceMacro;
	case EConcurrencyMacro::Rush:
		return Words.RushMacro;
	case EConcurrencyMacro::Branch:
		return Words.BranchMacro;
	case EConcurrencyMacro::None:
	default:
		checkNoEntry();
		return Words.SpawnMacro;
	}
}

EConcurrencyMacro GetConcurrencyMacro(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall)
{
	const VerseInc::CExpressionBase& Name = *MacroCall.Name();
	if (Name.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return EConcurrencyMacro::None;
	}
	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Name);
	if (Identifier.Context() || Identifier.Qualifier())
	{
		return EConcurrencyMacro::None;
	}
	for (const EConcurrencyMacro Macro : {EConcurrencyMacro::Spawn, EConcurrencyMacro::Sync, EConcurrencyMacro::Race, EConcurrencyMacro::Rush, EConcurrencyMacro::Branch})
	{
		if (Identifier._Symbol.GetText() == GetConcurrencyMacroWord(Context, Macro).ToStringView())
		{
			return Macro;
		}
	}
	return EConcurrencyMacro::None;
}

// As ConcurrencyAddScope of the package: the macros make scopes
static bool ConcurrencyAddsScope(const FExpressionAnalysis& Analysis)
{
	return VerseLegacy::VerseFN::UploadedAtFNVersion::ConcurrencyAddScope(Analysis.UploadedAtFNVersion);
}

// How many expressions of the clause of a `spawn` or a `branch` are analyzed: `spawn` takes the first alone outside what
// can access `epic_internal` (LSA:20341-20351)
static int32 GetNumConcurrentExprs(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, EConcurrencyMacro Macro)
{
	const int32 NumExprs = MacroCall.Clauses()[0].Exprs().Num();
	return Macro == EConcurrencyMacro::Spawn && NumExprs > 1 && !CanAccessEpicInternal(Analysis.Context, Analysis.Scope) ? 1 : NumExprs;
}

void CollectConcurrencyLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, EConcurrencyMacro Macro, int32 Scope,
	TFunctionRef<void(const VerseInc::CExpressionBase&, int32)> CollectChild)
{
	FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);
	VerseLegacy::EDiagnostic Glitch{};

	// TODO: a `rush`, and a `branch` outside what can access `epic_internal`, in a loop is an error and nothing under it is
	// analyzed (LSA:20778, 20800): a local under one is collected, and its root is then not handled
	switch (Macro)
	{
	case EConcurrencyMacro::Spawn:
	case EConcurrencyMacro::Branch:
	{
		if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
		{
			return;
		}

		// As CreateNestedCaptureControlScope, and AnalyzeConcurrentExpr: one expression is analyzed in that scope, and
		// several as a code block in it
		const int32 CaptureScope = ConcurrencyAddsScope(Analysis) ? Tree.AddScope(Scope, Source) : Scope;
		const int32 NumExprs = GetNumConcurrentExprs(Analysis, MacroCall, Macro);
		const int32 ExprScope = NumExprs > 1 ? Tree.AddScope(CaptureScope, Source) : CaptureScope;
		for (int32 Index = 0; Index < NumExprs; ++Index)
		{
			CollectChild(*MacroCall.Clauses()[0].Exprs()[Index], ExprScope);
		}
		return;
	}
	case EConcurrencyMacro::Sync:
	case EConcurrencyMacro::Race:
	case EConcurrencyMacro::Rush:
	{
		// The form of two clauses is an error, and nothing under it is analyzed
		if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1, VerseInc::EMacroClauseTag::None, Glitch))
		{
			return;
		}

		// As AnalyzeConcurrentBlock: each expression in a scope of its own
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : MacroCall.Clauses()[0].Exprs())
		{
			CollectChild(*SubExpr, ConcurrencyAddsScope(Analysis) ? Tree.AddScope(Scope, GetSourceId(Analysis, *SubExpr)) : Scope);
		}
		return;
	}
	case EConcurrencyMacro::None:
	default:
		checkNoEntry();
		return;
	}
}

// As ReplaceNodeWithError(MacroCallAst): the error has the macro call
static int32 AddMacroCallAsError(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall)
{
	const int32 MacroCallNode = Analysis.Tree.AddAnalyzedNode(VerseInc::EAstNodeType::MacroCall, GetSourceId(Analysis, MacroCall), true, TQueryHandle<FType>());
	return Analysis.Tree.AddReplacingNode(VerseInc::EAstNodeType::Error_, TQueryHandle<FType>(), MacroCallNode);
}

// Whether Node, a node of the tree, is immediate and has a type that is not unknown: what the legacy analyzer reports of
// where an async expression is expected. False if not handled.
static bool IsImmediateExpr(FExpressionAnalysis& Analysis, int32 Node, bool& bOutImmediate)
{
	bool bAsync = false;
	if (!Analysis.Tree.IsAsync(Node, bAsync))
	{
		return false;
	}
	bOutImmediate = !bAsync && !IsUnknownType(Analysis, Analysis.Tree.Nodes[Node].ResultType);
	return true;
}

// As GetRequiredTupleType of a number of elements (LSA:17223-17244): what is required of each of NumElements elements of a
// tuple that RequiredType is required of, a flow type each. Empty if it cannot be. False if not handled.
static bool GetRequiredTupleType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& RequiredType, int32 NumElements, TArray<TQueryHandle<FType>>& OutElementTypes)
{
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);

	TArray<TQueryHandle<FType>> NegativeElementTypes;
	FTypeList PositiveElementTypes;
	for (int32 I = 0; I != NumElements; ++I)
	{
		const TQueryHandle<FType> NegativeType = CreateFlowType(Relation, ETypePolarity::Negative);
		const TQueryHandle<FType> PositiveType = CreateFlowType(Relation, ETypePolarity::Positive);
		AddFlowEdges(Relation, NegativeType, PositiveType);
		NegativeElementTypes.Add(NegativeType);
		PositiveElementTypes.Types.Add(PositiveType);
	}
	const TQueryHandle<FType> PositiveType = Analysis.Context.Execute(TupleTypeQuery, MoveTemp(PositiveElementTypes), NumElements);
	switch (Constrain(Relation, PositiveType, RequiredType))
	{
	case ESubtype::Yes:
		OutElementTypes = MoveTemp(NegativeElementTypes);
		return true;
	case ESubtype::No:
		return true;
	case ESubtype::NotHandled:
	default:
		return false;
	}
}

// As AnalyzeConcurrentBlock (LSA:19736-19855), of a `sync`, a `race` or a `rush` of one clause: OutNode is the node of
// NodeType. False if not handled.
static bool AnalyzeConcurrentBlock(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, VerseInc::EAstNodeType NodeType, const char* AsyncCStr, const FExprCtx& ExprCtx,
	int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, MacroCall);

	const FSkipContext CoPrimitive{true, NodeType, Source};
	TGuardValue<FSkipContext> BreakableGuard(Analysis.Breakable, CoPrimitive);

	// Analyze each subexpression in the body clause
	const TQueryHandle<FType> UnknownType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	TQueryHandle<FType> JoinedResultType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
	const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Exprs = MacroCall.Clauses()[0].Exprs();
	const int32 TopExprNum = Exprs.Num();

	// Must have at least two top-level expressions
	if (TopExprNum < 2)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedAsyncExprNumber,
			uLang::CUTF8String("The %s must have two or more top-level expressions to run concurrently and this has %s.", AsyncCStr, TopExprNum == 1 ? "only one expression" : "no expressions"));
	}

	const bool bSyncExpr = NodeType == VerseInc::EAstNodeType::Concurrent_Sync;
	TQueryHandle<FType> RequiredType = ExprCtx.RequiredType;
	const bool bRequiredVoid = !ExprCtx.RequiredType.IsNullOrEmpty() && GetNormalType(Analysis, ExprCtx.RequiredType).Get()->Kind == ETypeKind::Void;
	TArray<TQueryHandle<FType>> SyncRequiredType;

	FTypeList SyncElementTypes;
	if (!bRequiredVoid && bSyncExpr && !ExprCtx.RequiredType.IsNullOrEmpty())
	{
		if (!GetRequiredTupleType(Analysis, ExprCtx.RequiredType, TopExprNum, SyncRequiredType))
		{
			return false;
		}
		if (SyncRequiredType.IsEmpty())
		{
			// Drop required type to get rid of extra errors
			RequiredType = TQueryHandle<FType>();
		}
	}

	// The number of async top-level subexpressions of a `sync`
	int32 AsyncCount = 0;
	int32 FirstImmediateExpr = -1;
	TArray<int32> SubExprs;
	for (int32 Idx = 0; Idx < TopExprNum; ++Idx)
	{
		const VerseInc::CExpressionBase& SubExprAst = *Exprs[Idx];

		// Analyze the subexpression, in a local scope
		int32 SubExprScope = Analysis.CurrentScope;
		if (ConcurrencyAddsScope(Analysis) && !EnterControlScope(Analysis, GetSourceId(Analysis, SubExprAst), SubExprScope))
		{
			return false;
		}
		TGuardValue<int32> CurrentScopeGuard(Analysis.CurrentScope, SubExprScope);

		int32 SubExpr = -1;
		if (!AnalyzeExpression(Analysis, SubExprAst, ExprCtx.WithResultIsSpawned(SyncRequiredType.IsEmpty() ? RequiredType : SyncRequiredType[Idx]), SubExpr))
		{
			return false;
		}
		const TQueryHandle<FType> SubExprType = Tree.Nodes[SubExpr].ResultType.IsNullOrEmpty() ? UnknownType : Tree.Nodes[SubExpr].ResultType;

		// Determine if it is async
		bool bImmediate = false;
		if (!IsImmediateExpr(Analysis, SubExpr, bImmediate))
		{
			return false;
		}

		if (bSyncExpr)
		{
			SyncElementTypes.Types.Add(SubExprType);
			if (bImmediate)
			{
				if (FirstImmediateExpr == -1)
				{
					FirstImmediateExpr = SubExpr;
				}
			}
			else
			{
				AsyncCount++;
			}
		}
		else
		{
			if (bImmediate)
			{
				const VerseInc::CExpressionBase* GlitchNode = FindMappedNode(Analysis, SubExpr);
				if (GlitchNode == nullptr)
				{
					// TODO: the glitch of an expression with no mapping of its own
					return false;
				}
				ReportGlitch(Analysis.Glitches, *GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedAsyncExprs,
					uLang::CUTF8String("All the top level expressions in a `%s` must be async (such as a coroutine call) and not immediate.", AsyncCStr));
			}

			// Join the result type of the subexpression with the result type of the previous subexpressions in the body
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			JoinedResultType = Join(Relation, JoinedResultType, SubExprType);
			if (JoinedResultType.IsNullOrEmpty())
			{
				return false;
			}
		}

		SubExprs.Add(SubExpr);
	}

	if (bSyncExpr && TopExprNum >= 2 && AsyncCount < 2)
	{
		// Use first immediate expression encountered
		check(FirstImmediateExpr != -1);
		const VerseInc::CExpressionBase* GlitchNode = FindMappedNode(Analysis, FirstImmediateExpr);
		if (GlitchNode == nullptr)
		{
			// TODO: the glitch of an expression with no mapping of its own
			return false;
		}
		ReportGlitch(Analysis.Glitches, *GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedAsyncExprs,
			"At least two top level expressions in a `sync` must be async (such as a coroutine call) and not immediate. Have more async expressions or do not use a `sync`.");
	}

	// Resolve result type: of a `sync` the tuple of task results, of the other forms the result of one task
	const TQueryHandle<FType> ResultType = bRequiredVoid ? TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Void))
		: bSyncExpr ? TQueryHandle<FType>(Context.Execute(TupleTypeQuery, MoveTemp(SyncElementTypes), TopExprNum))
		: JoinedResultType;
	OutNode = Tree.AddAnalyzedNode(NodeType, Source, true, ResultType, SubExprs);
	return true;
}

// As AnalyzeConcurrentExpr (LSA:19859-19909), of the first NumExprs expressions of the clause of a `spawn` or a `branch`,
// whose node is of NodeType: OutExpr is the node of its expression, -1 if it has none. False if not handled.
static bool AnalyzeConcurrentExpr(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, VerseInc::EAstNodeType NodeType, int32 NumExprs, const FExprCtx& ExprCtx,
	int32& OutExpr)
{
	const FSkipContext CoPrimitive{true, NodeType, GetSourceId(Analysis, MacroCall)};
	TGuardValue<FSkipContext> ReturnableGuard(Analysis.Returnable, CoPrimitive);
	TGuardValue<FSkipContext> BreakableGuard(Analysis.Breakable, CoPrimitive);

	// `WithResultIsSpawned` allows `suspends` effect if the body is an invocation, but not generally `suspends` effect.
	// `branch` analysis passes `ExprCtx` with `suspends` allowed effect, while `spawn` analysis only allows general
	// `suspends` effect for what can access `epic_internal`.
	FAllowedEffects BodyAllowedEffects = ExprCtx.AllowedEffects;
	BodyAllowedEffects.RestrictAllowedEffects(~FEffectSet(EVerseEffect::Decides));
	BodyAllowedEffects.DecidesContext = NodeType == VerseInc::EAstNodeType::Concurrent_Branch ? EDecidesContext::DecidesForbiddenByBranchBody : EDecidesContext::DecidesForbiddenBySpawnBody;
	const FExprCtx BodyExprCtx = ExprCtx.With(BodyAllowedEffects).WithResultIsSpawned(TQueryHandle<FType>());

	OutExpr = -1;
	if (NumExprs == 0)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedAsyncExprNumber, "Expected one or more async expressions and found none.");
		return true;
	}
	if (NumExprs == 1)
	{
		if (!AnalyzeExpression(Analysis, *MacroCall.Clauses()[0].Exprs()[0], BodyExprCtx, OutExpr))
		{
			return false;
		}

		// Determine if it is async
		bool bImmediate = false;
		if (!IsImmediateExpr(Analysis, OutExpr, bImmediate))
		{
			return false;
		}
		if (bImmediate)
		{
			const VerseInc::CExpressionBase* GlitchNode = FindMappedNode(Analysis, OutExpr);
			if (GlitchNode == nullptr)
			{
				// TODO: the glitch of an expression with no mapping of its own
				return false;
			}
			ReportGlitch(Analysis.Glitches, *GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedAsyncExprs,
				"Found immediate expression (such as an immediate function call) when an async expression (such as a coroutine call) was desired.");
		}
		return true;
	}

	// Analyze the body clause as an async code block
	check(NumExprs == MacroCall.Clauses()[0].Exprs().Num());
	return AnalyzeMacroClauseAsCodeBlock(Analysis, MacroCall, BodyExprCtx, OutExpr);
}

bool InstantiateTaskType(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const TQueryHandle<FType>& TypeArgument, TQueryHandle<FType>& OutType)
{
	IQueryContext& Context = Analysis.Context;
	const FConcurrencyWords& Words = *Context.GetQueryData<FConcurrencyWords>();
	OutType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);

	// As GetTaskFunction: the function at that Verse path, none if the program has no definition there or one that is no
	// function
	const TArray<TQueryHandle<FDefinition>> Definitions = FindModuleDefinitions(Context, Context.Execute(ModulePartsQuery, Analysis.Project, VerseLegacy::EPackageRole::Source, Words.TaskModulePath), Words.TaskFunctionName);
	if (Definitions.IsEmpty())
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_AsyncRequiresTaskClass);
		return true;
	}
	if (Definitions.Num() > 1)
	{
		// TODO: the first definition of the name in the order the module has them: overloads
		return false;
	}
	const TQueryHandle<FDefinition>& TaskFunction = Definitions[0];
	if (TaskFunction.Get()->Kind != EDeclarationKind::Function)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_AsyncRequiresTaskClass);
		return true;
	}

	// TODO: ErrSemantic_Unimplemented of a macro that is analyzed before the signature of `task` is (LSA:23786-23796): no
	// stage is read here. A `task` whose signature is not that of a parametric type is not handled.
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Analysis.Project, TaskFunction).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || !Signature.bParametricTypeScope)
	{
		return false;
	}

	// The relations are asked for the package of `task`
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	Relation.UploadedAtFNVersion = GetUploadedAtFNVersion(*TaskFunction.Get()->Scope.Get());
	TArray<FTypeVariableSubstitution> Substitutions;
	const TQueryHandle<FFunctionType> InstTaskType = InstantiateFunction(Relation, Signature.PositiveType, Substitutions);
	if (InstTaskType.IsNullOrEmpty())
	{
		return false;
	}
	const FTypeType* ParamTypeType = GetNormalType(Analysis, InstTaskType.Get()->ParamsType).Get()->As<FTypeType>();
	const FTypeType* ReturnTypeType = GetNormalType(Analysis, InstTaskType.Get()->ReturnType).Get()->As<FTypeType>();
	if (ParamTypeType == nullptr || ReturnTypeType == nullptr)
	{
		return false;
	}

	// `task` does not make use of the negative part of the type argument. Any type at or above `TypeArgument` will do.
	const TQueryHandle<FType> AnyType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
	switch (Constrain(Relation, TQueryHandle<FType>(Context.Execute(TypeTypeQuery, AnyType, TypeArgument, Verse::ETypeConstraintFlags::None)), InstTaskType.Get()->ParamsType))
	{
	case ESubtype::Yes:
		break;
	case ESubtype::No:
	case ESubtype::NotHandled:
	default:
		return false;
	}

	// The negative part of the parameter type is now dead. Prune flow edges, as CFlowType::EmptyFlowEdges.
	const FSlotType* ParamNegativeFlowType = ParamTypeType->NegativeType.Get()->As<FSlotType>();
	if (ParamNegativeFlowType == nullptr)
	{
		return false;
	}
	TArray<FFlowSlot>& Slots = Analysis.FlowSlots.Slots;
	for (const int32 OtherFlowType : Slots[ParamNegativeFlowType->Index].FlowEdges)
	{
		Slots[OtherFlowType].FlowEdges.Remove(ParamNegativeFlowType->Index);
	}
	Slots[ParamNegativeFlowType->Index].FlowEdges.Empty();

	OutType = ReturnTypeType->PositiveType;
	return true;
}

// The capture scope a `spawn` or a `branch` makes, as the collection made it: the scope around where the package's
// version makes none. False if not handled.
static bool EnterCaptureScope(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32& OutScope)
{
	OutScope = Analysis.CurrentScope;
	return !ConcurrencyAddsScope(Analysis) || EnterControlScope(Analysis, GetSourceId(Analysis, MacroCall), OutScope);
}

// As AnalyzeMacroCall_Spawn (LSA:20316-20391)
static bool AnalyzeMacroCall_Spawn(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}
	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	const bool bCanAccessEpicInternal = CanAccessEpicInternal(Context, Analysis.Scope);
	FEffectSet RequiredEffects = EffectSets.Transacts & ~EffectSets.Dictates;
	if (!bCanAccessEpicInternal)
	{
		RequiredEffects |= EffectSets.NoRollback;
	}

	// As IsUserPredictsContext (LSA:8805-8808)
	bool bDictatesAllowed = false;
	if (!ExprCtx.AllowedEffects.Allows(EVerseEffect::Dictates, bDictatesAllowed))
	{
		return false;
	}
	if (!bDictatesAllowed && !bCanAccessEpicInternal)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_EffectNotAllowed, "'spawn' is not allowed in a <predicts> context.");
	}

	int32 SpawnScope = -1;
	if (!EnterCaptureScope(Analysis, MacroCall, SpawnScope))
	{
		return false;
	}
	TGuardValue<int32> ScopeGuard(Analysis.CurrentScope, SpawnScope);

	FExprCtx ExprExprCtx = ExprCtx;
	const int32 NumExprs = GetNumConcurrentExprs(Analysis, MacroCall, EConcurrencyMacro::Spawn);
	if (!bCanAccessEpicInternal)
	{
		if (MacroCall.Clauses()[0].Exprs().Num() > 1)
		{
			// Non-fatal error
			ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedNumberOfArguments,
				"Too many arguments. `spawn` will ignore everything except the first argument.");
		}
	}
	else
	{
		FAllowedEffects AllowedEffects = ExprCtx.AllowedEffects;
		AllowedEffects.AddAllowedEffects(EVerseEffect::Suspends);
		ExprExprCtx = ExprCtx.With(AllowedEffects);
	}
	int32 Expr = -1;
	if (!AnalyzeConcurrentExpr(Analysis, MacroCall, VerseInc::EAstNodeType::Concurrent_Spawn, NumExprs, ExprExprCtx, Expr))
	{
		return false;
	}
	if (!bCanAccessEpicInternal && Expr != -1 && Tree.Nodes[Expr].GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
	{
		const VerseInc::CExpressionBase* GlitchNode = FindMappedNode(Analysis, Expr);
		if (GlitchNode == nullptr)
		{
			// TODO: the glitch of an expression with no mapping of its own
			return false;
		}
		ReportGlitch(Analysis.Glitches, *GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			"Non-Coroutine argument. Currently, `spawn` expects a single coroutine call as an argument.");
	}
	// A `<suspends>` RPC that is spawned (LSA:20363-20370) is of the BPVerse dialect, which no package here has

	TQueryHandle<FType> ExprResultType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	if (Expr != -1 && !Tree.Nodes[Expr].ResultType.IsNullOrEmpty())
	{
		ExprResultType = Tree.Nodes[Expr].ResultType;
	}
	TQueryHandle<FType> ResultType;
	if (!InstantiateTaskType(Analysis, MacroCall, ExprResultType, ResultType))
	{
		return false;
	}

	// The CExprSpawn takes the place of the macro call, with its mapping and what it requires
	OutNode = Expr == -1 ? Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Concurrent_Spawn, GetSourceId(Analysis, MacroCall), true, ResultType)
		: Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Concurrent_Spawn, GetSourceId(Analysis, MacroCall), true, ResultType, MakeArrayView(&Expr, 1));
	return RequireEffects(Analysis, OutNode, RequiredEffects, ExprCtx.AllowedEffects, "'spawn' macro");
}

// As AnalyzeMacroCall_Branch (LSA:20798-20832)
static bool AnalyzeMacroCall_Branch(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	const bool bCanAccessEpicInternal = CanAccessEpicInternal(Context, Analysis.Scope);
	if (Analysis.bInLoop && !bCanAccessEpicInternal)
	{
		ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "'branch' is not currently supported in loops.");
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		OutNode = AddError(Analysis, MacroCall);
		return true;
	}
	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	FEffectSet RequiredEffects = (EffectSets.Transacts | EffectSets.Suspends) & ~EffectSets.Dictates;
	if (!bCanAccessEpicInternal)
	{
		RequiredEffects |= EffectSets.NoRollback;
	}

	int32 BranchScope = -1;
	if (!EnterCaptureScope(Analysis, MacroCall, BranchScope))
	{
		return false;
	}
	TGuardValue<int32> ScopeGuard(Analysis.CurrentScope, BranchScope);

	FAllowedEffects AllowedEffects = ExprCtx.AllowedEffects;
	AllowedEffects.AddAllowedEffects(EVerseEffect::Suspends);
	int32 Expr = -1;
	if (!AnalyzeConcurrentExpr(Analysis, MacroCall, VerseInc::EAstNodeType::Concurrent_Branch, GetNumConcurrentExprs(Analysis, MacroCall, EConcurrencyMacro::Branch), ExprCtx.With(AllowedEffects), Expr))
	{
		return false;
	}

	// The CExprBranch takes the place of the macro call, with its mapping and what it requires
	const TQueryHandle<FType> AnyType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
	OutNode = Expr == -1 ? Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Concurrent_Branch, GetSourceId(Analysis, MacroCall), true, AnyType)
		: Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Concurrent_Branch, GetSourceId(Analysis, MacroCall), true, AnyType, MakeArrayView(&Expr, 1));
	return RequireEffects(Analysis, OutNode, RequiredEffects, ExprCtx.AllowedEffects, "'branch' macro");
}

// As AnalyzePossiblyIteratedConcurrentMacroCall (LSA:20739-20767), of the node type and the name of a `sync`, a `rush` or a
// `race`
static bool AnalyzePossiblyIteratedConcurrentMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, VerseInc::EAstNodeType NodeType, const char* MacroName,
	const FExprCtx& ExprCtx, int32& OutNode)
{
	if (!ValidateMacroForm(Analysis, MacroCall, VerseInc::ESimpleMacroForm::m1m2))
	{
		OutNode = AddMacroCallAsError(Analysis, MacroCall);
		return true;
	}

	const FEffectSet RequiredEffects(EVerseEffect::Suspends);
	if (MacroCall.Clauses().Num() == 1)
	{
		// 1 clause block indicates non-iterating form - e.g. sync {_expr()}
		return AnalyzeConcurrentBlock(Analysis, MacroCall, NodeType, MacroName, ExprCtx, OutNode) && RequireEffects(Analysis, OutNode, RequiredEffects, ExprCtx.AllowedEffects, MacroName);
	}

	// 2 clause blocks indicates iterating form - e.g. sync(item:container) {item._expr()}
	if (!RequireEffects(Analysis, MacroCall, RequiredEffects, ExprCtx.AllowedEffects, MacroName))
	{
		return false;
	}
	ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "Concurrent macro with iterator is not currently supported.");
	OutNode = AddMacroCallAsError(Analysis, MacroCall);
	return true;
}

bool AnalyzeConcurrencyMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, EConcurrencyMacro Macro, const FExprCtx& ExprCtx, int32& OutNode)
{
	switch (Macro)
	{
	case EConcurrencyMacro::Spawn:
		return AnalyzeMacroCall_Spawn(Analysis, MacroCall, ExprCtx, OutNode);
	case EConcurrencyMacro::Sync:
		// As AnalyzeMacroCall_Sync (LSA:20770-20773)
		return AnalyzePossiblyIteratedConcurrentMacroCall(Analysis, MacroCall, VerseInc::EAstNodeType::Concurrent_Sync, "'sync' macro", ExprCtx, OutNode);
	case EConcurrencyMacro::Race:
		// As AnalyzeMacroCall_Race (LSA:20792-20795)
		return AnalyzePossiblyIteratedConcurrentMacroCall(Analysis, MacroCall, VerseInc::EAstNodeType::Concurrent_Race, "'race' macro", ExprCtx, OutNode);
	case EConcurrencyMacro::Rush:
		// As AnalyzeMacroCall_Rush (LSA:20776-20789)
		if (Analysis.bInLoop)
		{
			ReportGlitch(Analysis.Glitches, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "'rush' is not currently supported in loops.");
			OutNode = AddError(Analysis, MacroCall);
			return true;
		}
		return AnalyzePossiblyIteratedConcurrentMacroCall(Analysis, MacroCall, VerseInc::EAstNodeType::Concurrent_Rush, "'rush' macro", ExprCtx, OutNode);
	case EConcurrencyMacro::Branch:
		return AnalyzeMacroCall_Branch(Analysis, MacroCall, ExprCtx, OutNode);
	case EConcurrencyMacro::None:
	default:
		checkNoEntry();
		return false;
	}
}
