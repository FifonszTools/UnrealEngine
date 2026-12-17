// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionUseChecks.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Misc/EnumClassFlags.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

class FQueryRegistration;
struct FFunctionState;
struct FTypeExpressionScope;

// The analysis of an expression in value position, as AnalyzeExpressionAst of the legacy analyzer (LegacySemanticAnalyzer.cpp).
// No expression is a query: the query of what owns a root, as DataDefinitionValueQuery of a data definition's value and
// FunctionBodyQuery of a function's body, calls AnalyzeExpression, which builds the root's FAnalyzedExpression. A query that
// calls it registers with AddExpressionAnalysis.
// A node or a branch that is not analyzed yet makes the whole root not handled: the caller outputs no tree.

// As EResultContext
enum class EResultContext : uint8
{
	ResultIsUsed,
	ResultIsUsedAsType,
	ResultIsUsedAsAttribute,
	ResultIsUsedAsQualifier,
	ResultIsCalled,
	ResultIsCalledAsMacro,
	ResultIsDotted,
	ResultIsReturned,
	ResultIsIgnored,
	ResultIsIterated,
	ResultIsSpawned,
	ResultIsImported,
};

// As EReturnContext
enum class EReturnContext : uint8
{
	ReturnIsAllowed = 0,
	ReturnIsDisallowedDueToNoFunction = 1,
	ReturnIsDisallowedDueToFailureContext = 2,
	ReturnIsDisallowedDueToSubexpressionOfAnotherReturn = 4,
	ReturnIsDisallowedInTypePosition = 8,
};
ENUM_CLASS_FLAGS(EReturnContext);

// As EDecidesContext: which construct forbade the `decides` effect in the allowed effects, if any
enum class EDecidesContext : uint8
{
	DecidesIsNotForbidden,
	DecidesForbiddenByFunction,
	DecidesForbiddenByLoopBody,
	DecidesForbiddenByDeferBody,
	DecidesForbiddenBySpawnBody,
	DecidesForbiddenByBranchBody,
};

// As SAllowedEffects: the effects an expression may have where it is. They are not known until a root sets them, and of a
// class whose effect specifiers are not handled (ClassSpecifiersQuery): a reader asks through the functions, and is not
// handled where one answers false.
struct FAllowedEffects
{
	// Not known
	FAllowedEffects() = default;

	// Effects, of an expression and of the constructor of what an archetype makes there
	FAllowedEffects(const FEffectSet& Effects)
		: AllowedEffects(Effects)
		, AllowedConstructorEffects(Effects)
		, bKnown(true)
	{
	}

	// Whether Effect is allowed. False if that is not known.
	[[nodiscard]] bool Allows(EVerseEffect Effect, bool& bOutAllowed) const
	{
		bOutAllowed = bKnown && AllowedEffects[Effect];
		return bKnown;
	}

	// As SAllowedEffects::AllowedEffects. False if they are not known.
	[[nodiscard]] bool GetAllowedEffects(FEffectSet& OutEffects) const
	{
		OutEffects = bKnown ? AllowedEffects : FEffectSet();
		return bKnown;
	}

	// As SAllowedEffects::AllowedConstructorEffects. False if they are not known.
	[[nodiscard]] bool GetAllowedConstructorEffects(FEffectSet& OutEffects) const
	{
		OutEffects = bKnown ? AllowedConstructorEffects : FEffectSet();
		return bKnown;
	}

	// The effects of an expression alone are those of them that are in Effects, or Effects itself: as known as they were
	void IntersectAllowedEffects(const FEffectSet& Effects) { AllowedEffects &= Effects; }
	void SetAllowedEffects(const FEffectSet& Effects) { AllowedEffects = Effects; }

	// As operator|=: Effects are allowed too, of an expression and of a constructor. As known as they were.
	void AddAllowedEffects(const FEffectSet& Effects);

	// As With(Effect, false): Effect is not allowed, of an expression and of a constructor. As known as they were.
	FAllowedEffects Without(EVerseEffect Effect) const;

	// As operator&=: of them those that are in Effects stay allowed, of an expression and of a constructor. As known as they were.
	void RestrictAllowedEffects(const FEffectSet& Effects);

	// As SAllowedEffects::With (LSA:852-859): Effect is allowed or is not. As known as they were.
	FAllowedEffects With(EVerseEffect Effect, bool bEnable = true) const;

	EDecidesContext DecidesContext = EDecidesContext::DecidesIsNotForbidden;

private:
	FEffectSet AllowedEffects;
	FEffectSet AllowedConstructorEffects;
	bool bKnown = false;
};

// As SExprCtx: what the expression around one says of it, passed down by value.
// Of its With functions those that are here are called. Another comes with the node that first calls it.
struct FExprCtx
{
	// Not known until a root sets them: the context of a root is made from MakeDefaultExprCtx
	FAllowedEffects AllowedEffects;

	EResultContext ResultContext = EResultContext::ResultIsUsed;
	EReturnContext ReturnContext = EReturnContext::ReturnIsDisallowedDueToNoFunction;

	// TODO: whether `decides` became allowed is not known (With): a reader of ReturnIsDisallowedDueToFailureContext is not handled
	bool bFailureContextNotHandled = false;
	bool bInReferenceableContext = false;
	bool bInSetContext = false;
	bool bInUsingContext = false;

	// As RequiredType of SExprCtx: null if no type is required. It can be a flow type of the analysis.
	TQueryHandle<FType> RequiredType;

	bool bAllowReservedUnderscoreFunctionIdentifier = false;
	bool bAllowExternalMacroCallInNonExternalRole = false;
	bool bAllowNonInvokedReferenceToOverloadedFunction = false;
	bool bOuterIsAssignmentLhs = false;
	bool bIsMapRemoval = false;

	FExprCtx With(const FAllowedEffects& NewAllowedEffects) const;

	// As WithDecides (LSA:1083-1086): a failure context, which has no other mark
	FExprCtx WithDecides() const;

	// The effects of the default of a definition that is in no control scope
	FExprCtx WithOuterIsDefaultInitializer(uint32 UploadedAtFNVersion) const;

	FExprCtx WithResultIsUsed(const TQueryHandle<FType>& NewRequiredType) const;

	FExprCtx WithResultIsDotted() const;

	FExprCtx WithResultIsCalled() const;

	// The effects are those of an expression of compile time (WithCompileTimeOnlyEffects)
	FExprCtx WithResultIsCalledAsMacro(const FEffectSets& EffectSets) const;

	// As WithResultIsUsedAsAttribute (LSA:999-1006): the effects are those of an expression of compile time
	FExprCtx WithResultIsUsedAsAttribute(const FEffectSets& EffectSets, const TQueryHandle<FType>& NewRequiredType) const;

	// As WithResultIsUsedAsQualifier (LSA:951-957)
	FExprCtx WithResultIsUsedAsQualifier(const FEffectSets& EffectSets) const;

	FExprCtx WithIsMapRemoval(bool bNewIsMapRemoval) const;

	FExprCtx WithAllowNonInvokedReferenceToOverloadedFunction(bool bAllow) const;

	FExprCtx WithInReferenceableContext() const;

	FExprCtx WithInSetContext() const;

	FExprCtx WithOuterIsAssignmentLhs(bool bNewOuterIsAssignmentLhs) const;

	FExprCtx WithResultIsIgnored() const;

	// ReturnKind: the kind of the normal type of ReturnType, of a flow type that of its child
	FExprCtx WithResultIsReturned(const TQueryHandle<FType>& ReturnType, ETypeKind ReturnKind) const;

	// As WithResultIsIterated (LSA:1027-1033)
	FExprCtx WithResultIsIterated() const;

	// As WithResultIsSpawned (LSA:1035-1041)
	FExprCtx WithResultIsSpawned(const TQueryHandle<FType>& NewRequiredType) const;

	FExprCtx AllowReturnFromLeadingStatementsAsSubexpressionOfReturn() const;

	// As WithResultIsUsedAsType (LSA:935-949): the effects are those of an expression of compile time
	FExprCtx WithResultIsUsedAsType(const FEffectSets& EffectSets, uint32 UploadedAtFNVersion) const;
};

// As SMacroCallDefinitionContext, of what the analysis reads of it: the definition a macro is the value of
struct FMacroCallDefinitionContext
{
	// The name of what the macro defines: of the body of a function, as GetFunctionBodyMacroName. Empty where no macro reads it.
	uLang::CUTF8String Name;

	bool bIsExplicitlyTypedFunctionBody = false;
};

// As EReadWriteContext
enum class EReadWriteContext : uint8
{
	Partial,
	Complete
};

// As SExprArgs: what the caller says of the node alone, and no node passes down. Of its members those that are read.
// As EArchetypeInstantiationContext
enum class EArchetypeInstantiationContext : uint8
{
	ArchetypeInstantiationArgument,
	ConstructorInvocationCallee,
	NotInArchetypeInstantiationContext,
};

struct FExprArgs
{
	// Partial of the callee of a call: of a `var` what is read or written is a part, as `ModuleVar[Player]`
	EReadWriteContext ReadWriteContext = EReadWriteContext::Complete;

	// Null where the node is not the value of a definition
	const FMacroCallDefinitionContext* MacroCallDefinitionContext = nullptr;

	// The node is the one statement of a code block
	bool bIsSoleCodeBlockExpression = false;

	// The node is an argument of an archetype that is no definition, or the callee of the call such an argument is
	EArchetypeInstantiationContext ArchetypeInstantiationContext = EArchetypeInstantiationContext::NotInArchetypeInstantiationContext;
};

// As what _Context._Returnable and _Context._Breakable point at: the node around that says what a `return` or a `break`
// under it may do. A node of the tree has no index while what is under it is analyzed, so it is its class and what it is made of.
struct FSkipContext
{
	// False as a null pointer: no such node is around
	bool bSet = false;

	// As GetNodeType of the node
	VerseInc::EAstNodeType NodeType = VerseInc::EAstNodeType::Error_;

	// The desugared node the node of the tree is made of
	VerseInc::SAstNodeId Source;
};

// One root's analysis, as the SContext of the legacy analyzer while it is in the root
struct FExpressionAnalysis
{
	IQueryContext& Context;
	TQueryHandle<FDesugaredProject> Project;

	// The node of the definition that owns the root: the nodes of the root are under it
	SAstNodeRef Owner;

	// As _Context._Scope where the root starts
	TQueryHandle<FScope> Scope;

	// As _Context._Package->_UploadedAtFNVersion
	uint32 UploadedAtFNVersion = 0;

	// As _Context._DataMembers: the data definitions whose value the analysis is in, the one the root is the value of and
	// then the locals
	TArray<TQueryHandle<FDefinition>> DataMembers;

	// The tree that is built, and what is reported on the way
	FAnalyzedExpression& Tree;
	FGlitchList& Glitches;

	// As _Context._Scope where the analysis is now: a scope of Tree, -1 while it is in Scope
	int32 CurrentScope = -1;

	// The root is the expression of a `type{..}`: the scope it is analyzed in is the scope of the `type`
	bool bTypeScopeRoot = false;

	// Where the root is written, of a value where a type of a declaration is written: what a use of it may close a ring of
	// types with. Null of any other root.
	const FTypeExpressionScope* TypeRoot = nullptr;

	// The analysis is under a root written where the type of a declaration is, or in the body of a function with no
	// return type, and under no value of a definition, no body of a function with a return type and no clause whose result
	// is not used: `if`, `X^`, `for`, `first` and `case` are not implemented there, and a local with no type stated has none
	bool bFormsNotImplemented = false;

	// The root is read by the link of no function that is linked by its type (IsLinkedByType): the body of a function with
	// a return type. A use in it asks the lookup that asks those links (LookupNameReadByNoLink).
	bool bReadByNoLink = false;

	// As _Context._Self: the class, struct or interface the owner of the root is a member of. Null outside one.
	TQueryHandle<FDefinition> Self;

	// As _Context._Function: the function whose body the root is. Null of any other root.
	TQueryHandle<FDefinition> Function;

	// As the one of _Context._EnclosingDefinitions an attribute is written on. Null of any other root, and where it is none.
	TQueryHandle<FDefinition> EnclosingDefinition;

	// What the signature of Function says of its parameters and type variables. Null of any other root.
	FFunctionState* FunctionState = nullptr;

	// As _Context._bIsAnalyzingArgumentsInInvocation: the node is the argument of a call, or in a tuple or a named value of it
	bool bIsAnalyzingArgumentsInInvocation = false;

	// As _Context._VstNode: the nearest node around what is analyzed that has a mapping, null where none has
	const VerseInc::CExpressionBase* VstNode = nullptr;

	// The flow types the analysis made, which the relations change. No type of the tree names one when the root is done.
	FFlowSlotTable FlowSlots{Owner};

	// As _Context._Returnable and _Context._Breakable, each set and put back around what is under the node it names
	FSkipContext Returnable;
	FSkipContext Breakable;

	// As _Context._Loop is not null: a `loop` or a `for` is around
	bool bInLoop = false;

	// As CScope::_NextUniqueSymbolId of each scope of the tree a name is generated in, -1 of the scope of the root
	TMap<int32, uint64> NextUniqueSymbolIds;

	// As _Context._AttributeScope: the scope an attribute is analyzed in. Null of any other root.
	TQueryHandle<FScope> AttributeScope;

	// The root is collected for what the signatures of the functions written in it read (BodyFunctionsQuery): no such
	// signature is read, and what takes one is not collected
	bool bCollectedForSignatures = false;
};

void AddExpressionAnalysis(FQueryRegistration& Registration);

// The context of a relation that is asked in the analysis: with its flow types
FTypeRelationContext MakeTypeRelationContext(FExpressionAnalysis& Analysis);

// What the owner of a root does when the root is analyzed: each type of the tree with a slot type in it is replaced by the
// type with the child of each slot (ReplaceFlowTypes). False if not handled.
[[nodiscard]] bool ReplaceFlowTypes(FExpressionAnalysis& Analysis);

// The type of a node or of a local may be a flow type of the analysis that can still change, or have one in it: what
// reads one inside the analysis reads it with the table. Each as the function of its name of TypeQueries.h, which asserts
// on a slot type: of a flow type its child as it is now.
TQueryHandle<FType> GetNormalType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type);
bool IsUnknownType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type);

// Type as a message prints it now: with the child of each flow type in its place (CFlowType::AsCodeRecursive). Null where
// that, or the code of the type (IsCodeNotHandled), is not handled.
[[nodiscard]] TQueryHandle<FType> GetPrintedType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type);

// As SExprCtx::Default(): its allowed effects are `computes` and `dictates`
FExprCtx MakeDefaultExprCtx(IQueryContext& Context);

// What AnalyzeMemberDefinitions analyzes the members of Scope with: the context, and _Context._Self. Of a snippet and of
// the part of a `module{..}` the default with the effects of a module, and no Self (LSA:4407, 5317). Of a class, struct or
// interface the effects of its constructor, and the class (LSA:6305-6310). The one place a root whose owner is a member
// of Scope starts from: the value of a data definition, the body of a function. False if not handled.
[[nodiscard]] bool GetMemberContext(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, FExprCtx& OutExprCtx,
	TQueryHandle<FDefinition>& OutSelf);

// As _Context._Scope->GetPackage()->_Role == EPackageRole::External, for what is analyzed in Scope
bool IsExternalPackage(const FScope& Scope);

// What the owner of a root does when a step of its analysis answered false: the whole root is not handled, so it has no
// tree, and nothing is reported of it
void DiscardRoot(FAnalyzedExpression& Tree, FGlitchList& Glitches);

// As AnalyzeExpressionAst: analyzes Node, a node under Analysis.Owner, and OutNode is the node of the tree it is analyzed to.
// False if not handled: the tree is then no answer.
[[nodiscard]] bool AnalyzeExpression(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const FExprCtx& ExprCtx, int32& OutNode,
	const FExprArgs& ExprArgs = FExprArgs());

// As AppendAttributesNotAllowedError (LSA:24224-24230). ErrorDesc: as GetErrorDesc of the node the legacy analyzer reports it on.
void AppendAttributesNotAllowedError(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const uLang::CUTF8String& ErrorDesc);

// As the head of AnalyzeExpressionAstImpl (LSA:11567-11570): reports the attributes of a node that may have none.
// False if not handled.
[[nodiscard]] bool MaybeAppendAttributesNotAllowedError(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node);

// As AnalyzeMacroCall of MacroCall, a `class`, `struct`, `interface`, `enum`, `union` or `module` macro (GetDefinitionMacro),
// which reads no context of the expression: where it is not written where it may define, OutNode is the error it is.
// False if not handled: where it defines.
[[nodiscard]] bool AnalyzeDefinitionMacroCall(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprArgs& ExprArgs, int32& OutNode);

// Whether Node is the word `type`, with no qualifier and no context
bool IsTypeWord(IQueryContext& Context, const VerseInc::CExpressionBase& Node);

// What the files of the analysis share

// As ValidateMacroForm (LSA:4553-4622), with the glitch it reports
[[nodiscard]] bool ValidateMacroForm(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, VerseInc::ESimpleMacroForm AllowedForms);

// The id of Node, a node under Analysis.Owner
VerseInc::SAstNodeId GetSourceId(const FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node);

// Whether Node has a Vst node, as its GetMappedVstNode
bool IsMapped(const VerseInc::CExpressionBase& Node);

// As ReplaceMapping(Node, TSRef<CExprError>::New()): the error that takes the place of Node, and its mapping
int32 AddError(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node);

// As ReplaceNodeWithError of a macro call (LSA:12190-12195): the error has the macro call, which has its analyzed name
int32 AddMacroCallError(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, int32 NameNode);

// As ValidateMacroForm (LSA:4553-4622), with the glitch it reports
bool ValidateMacroForm(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, VerseInc::ESimpleMacroForm AllowedForms);

// As WithControlFlowResultReferenceableContext (LSA:11532-11540), of the Verse VM
FExprCtx WithControlFlowResultReferenceableContext(const FExprCtx& ExprCtx);

// As AnalyzeCodeBlock (LSA:11747-11793), of a code block of the desugarer. False if not handled.
[[nodiscard]] bool AnalyzeCodeBlock(FExpressionAnalysis& Analysis, const VerseInc::CExprCodeBlock& CodeBlock, const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeMacroClauseAsCodeBlock (LSA:11811-11852), of the clause ClauseIndex of MacroCall, which the code block is mapped
// to: the one clause of a macro, the second of an iteration. bResultTypeRequired: the type of the block is read where its
// result is not used. False if not handled.
[[nodiscard]] bool AnalyzeMacroClauseAsCodeBlock(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode, int32 ClauseIndex = 0,
	bool bResultTypeRequired = false);

// Whether MacroCall is `logic{..}` by its name: the word `logic` with no qualifier and no context. CollectLocals and
// AnalyzeTypeMacroCall both tell it by this.
bool IsLogicMacroCall(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall);

// Whether Node or a node under it is a `for{..}` or a `first{..}`: a call of the macro with one clause
bool HasBraceIteration(IQueryContext& Context, const VerseInc::CAstNode& Node);

// Whether InterpretMacroClauseAsExpression makes a code block of Clause (LSA:11854-11878): several expressions that no
// commas separate. The collection makes the scope of that block in the scope of the macro.
bool IsMacroClauseCodeBlock(const VerseInc::CExprMacroCall::CClause& Clause);

// As AnalyzeExpressionAst of what InterpretMacroClauseAsExpression makes of the one clause of MacroCall (LSA:11854-11878):
// its one expression, or the tuple or the code block of its expressions, which is mapped to the macro call.
// False if not handled.
[[nodiscard]] bool AnalyzeMacroClauseAsExpression(FExpressionAnalysis& Analysis, const VerseInc::CExprMacroCall& MacroCall, const FExprCtx& ExprCtx, int32& OutNode);

// As what RequireEffects reports (LSA:8730-8795), but the text of a construct that forbids `decides`
// (TryEmitNiceDecidesErrorMessage): those of RequiredEffects that AllowedEffects has not, on Node, by Diagnostic.
// RequiredEffectSourceString and AllowedEffectSourceString: what the message calls what has the effects and what allows
// them, as "data access" and "its context".
void ReportMissingEffects(FGlitchList& Glitches, const FBuiltInTable& Table, const VerseInc::CExpressionBase& Node, FEffectSet RequiredEffects, const FEffectSet& AllowedEffects,
	const char* RequiredEffectSourceString, const char* AllowedEffectSourceString, VerseLegacy::EDiagnostic Diagnostic);

// As RequireEffects (LSA:8710-8797): Node, a node of the tree, has RequiredEffects, and those AllowedEffects has not are
// reported on it. RequiredEffectSourceString: what the message calls the node, as "data access". False if not handled.
[[nodiscard]] bool RequireEffects(FExpressionAnalysis& Analysis, int32 Node, const FEffectSet& RequiredEffects, const FAllowedEffects& AllowedEffects, const char* RequiredEffectSourceString);

// The same of Node, a desugared node that is no node of the tree, as the definition that owns the root
[[nodiscard]] bool RequireEffects(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const FEffectSet& RequiredEffects, const FAllowedEffects& AllowedEffects,
	const char* RequiredEffectSourceString);

// The same with a ConversionTargetType (LSA:8693-8708), of the call of a type that can fail: the type a message names
[[nodiscard]] bool RequireEffects(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node, const FEffectSet& RequiredEffects, const FAllowedEffects& AllowedEffects,
	const char* RequiredEffectSourceString, const TQueryHandle<FType>& ConversionTargetType);

// As &Function == _Program->_InitializerSelf: the built-in function `InitializerSelf`
bool IsInitializerSelf(FExpressionAnalysis& Analysis, const FDefinition& Function);

// As CDefinition::AsNameCString of a function: the name of a built-in function is its built-in definition's
const uLang::CUTF8String& GetFunctionName(const FDefinition& Function);

// As ValidateMapKeyType (LSA:15229-15284), of the key type of a map type former or, bIsInferred, the one a map literal
// infers. ErrorNode has a Vst node. False if not handled.
[[nodiscard]] bool ValidateMapKeyType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& KeyType, const VerseInc::CExpressionBase& ErrorNode, bool bIsInferred);

// As _Context._Scope->IsControlScope(): the analysis is in a function's scope or in a nested control scope
bool IsControlScope(const FExpressionAnalysis& Analysis);

// As _Context._Scope->IsInsideTypeScope(): the analysis is in the scope of a `type{..}` or in a scope under one
bool IsInsideTypeScope(const FExpressionAnalysis& Analysis);

// As the test AnalyzeDefinition makes of a definition (LSA:21282): the analysis is of an attribute, in the scope the
// attribute is analyzed in or in a scope under it that is no control scope, as that of `type{..}`
bool IsDirectlyInAttribute(const FExpressionAnalysis& Analysis);

// The root is the operand of a `using` of a module or snippet: what is under it is analyzed before any type is
bool IsModuleUsingOperand(const FExpressionAnalysis& Analysis);

// As EnclosingScopeIsNotControl (LSA:119-122), of a definition among Analysis.DataMembers: a local is of a control scope,
// and so is a parameter
bool EnclosingScopeIsNotControl(const TQueryHandle<FDefinition>& Definition);

// As AnyOf(_Context._DataMembers, EnclosingScopeIsNotControl): of Analysis.DataMembers, and of the data of a module in whose
// value domain the class the root is in is written, which the legacy analyzer is in where it comes to the class
bool IsInDataOfNoControlScope(const FExpressionAnalysis& Analysis);

// A use of a name where the analysis is now, for the checks of a use (DefinitionUseChecks.h): what they report is the root's
FDefinitionUse MakeDefinitionUse(FExpressionAnalysis& Analysis);

// As CScope::KindToCString and GetScopePath of _Context._Scope itself, for a message: "file" of a snippet, "module part" of
// the body of a module, and a control scope has the path of what it is in. False where the scope the analysis is in is in
// no module, class, function or enumeration.
[[nodiscard]] bool GetScopeDescription(const FExpressionAnalysis& Analysis, const char*& OutKind, uLang::CUTF8String& OutPath);

// As CreateContextString (LSA:14338-14352): the scope of the root is in what the message names, and a control scope is not
uLang::CUTF8String CreateContextString(const FExpressionAnalysis& Analysis);

// As SemanticTypeUtils::IsLeaderboardType: whether Type is a class that is a leaderboard. False if not handled.
[[nodiscard]] bool IsLeaderboardType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, uint32 UploadedAtFNVersion, const TQueryHandle<FType>& Type, bool& bOutLeaderboard);

// The scopes, the locals and the `using`s of the root, the value of Owner, into the tree, from its syntax: before the root
// is analyzed, so that a name is looked up in every local of a scope whatever the order of the statements. A local has the
// scope it is written in and its position; its type is written where the analysis reaches it. Analysis.DataMembers is as
// the root starts with.
void CollectLocals(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& Owner);

// As CollectLocals, of Root, a root that is the value of no definition: Analysis.DataMembers is empty
void CollectRootLocals(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Root);

// What is reported of the locals of the root once it is analyzed, as the tasks the legacy analyzer runs after every
// definition is made. False if not handled.
[[nodiscard]] bool CheckLocals(FExpressionAnalysis& Analysis);

// No local written under Node is made, as of a node the legacy analyzer leaves as it is under an error. False if not handled.
[[nodiscard]] bool SetLocalsNotMade(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node);

// Whether Local, data of the root, has no type where the analysis is: one with no type stated that is no `var` and not
// live, where FExpressionAnalysis::bFormsNotImplemented. Its type is that of its value, which is analyzed later.
bool IsLocalWithNoTypeYet(const FExpressionAnalysis& Analysis, const FDefinition& Local);

// Where Node, a node under Analysis.Owner, is written: its place among the nodes under the owner, a node before what is under it
int32 GetPosition(const FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Node);

// As CreateNestedControlScope of _Context._Scope (LSA:11749-11753): the scope a guard of CurrentScope enters, which the
// collection made of the node Source. False if not handled: it made none.
[[nodiscard]] bool EnterControlScope(FExpressionAnalysis& Analysis, const VerseInc::SAstNodeId& Source, int32& OutScope);

// As AnalyzeDefinition (DefinitionAnalysis.cpp): a definition in an expression, which makes a local. False if not handled.
[[nodiscard]] bool AnalyzeDefinition(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& Definition, const FExprCtx& ExprCtx, int32& OutNode);

// As the AnalyzeValueExpression task of AnalyzeDataDefinition (LSA:21905-22013), of a member of a scope and of a local
// alike: Definition has a value, and OutNode is that value with the definition's type applied to it. The value types are
// null of a definition with no value domain: the value is then as it is analyzed, and its type the definition's.
// PointerType: of a `var` and of a live definition the type of its pointer, else null. bLive: as IsLive of the definition,
// which has `live` on its left side or a function with `reads` as its value domain. ValueDomainEffects: those of a
// function that is the value domain, which are reported on Definition where the value may not have them. The caller has
// put the definition among the data members. False if not handled.
[[nodiscard]] bool AnalyzeDataDefinitionValue(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Definition, const VerseInc::CExpressionBase& Value, const TQueryHandle<FType>& NegativeValueType,
	const TQueryHandle<FType>& PositiveValueType, const TQueryHandle<FType>& PointerType, bool bLive, const FEffectSet& ValueDomainEffects, const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeDataDefinition (LSA:21641-22428) of `Name := Value`, a definition the legacy analyzer makes of Value with a
// name it generated: Local, a local of the tree that Analysis.CurrentScope has. It has no value domain, no qualifier and
// no attribute. False if not handled.
[[nodiscard]] bool AnalyzeGeneratedLocalDefinition(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Value, int32 Local, const FExprCtx& ExprCtx, int32& OutNode);

// As VerifyQualificationIsOk of `(local:)` (LSA:21186-21197), of Qualifier, the `(local:)` of the name of Local, a local
// of the tree
void RequireLocalQualifierInFunction(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Qualifier, int32 Local);

// As AnalyzeQualifier (LSA:20942-21028) of Qualifier, the qualifier of the name a definition in a root defines: what it
// names, and what is reported of it. Unspecified where it is an error. False if not handled.
[[nodiscard]] bool AnalyzeDefinitionQualifierExpression(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Qualifier, FQualifier& OutQualifier);

// Whether the legacy compiler makes no function of the name Name in Class for a `var` of it or of a class it inherits
// from: with the words of the identifier analysis (HasNoPropertyChangedHook). False if not known.
[[nodiscard]] bool ClassHasNoPropertyChangedHook(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Class, const uLang::CUTF8String& Name);

// The value domain of a definition in a control scope, analyzed as a type from the scope the root is analyzed in, with what
// that reports: the types of a value of the definition. False if not handled.
[[nodiscard]] bool AnalyzeLocalValueDomain(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& ValueDomain, TQueryHandle<FType>& OutNegativeType, TQueryHandle<FType>& OutPositiveType);

// Whether Node or an identifier under it has the name of a local that is visible where the analysis is, or one an instance
// of a `using` that is visible there may have a member of
bool NamesVisibleLocal(FExpressionAnalysis& Analysis, const VerseInc::CAstNode& Node);

// As what CScope::ResolveDefinition finds of Name from Scope, a scope of the tree or -1, before any filter: the locals of
// the name that are visible from Scope, the nearest scope first, and what ResolveDefinitionQuery finds from the scope of
// the function Scope is in, or of the root, with Qualifier, the parameters of a function before the locals of its scope,
// and then what the `using` instances that are visible from Scope have. The caller has asked whether the lookup from the scope of the root is handled
// (LookupName, GetResolveDefinitionKind). False if not handled.
[[nodiscard]] bool ResolveDefinitionWithLocals(FExpressionAnalysis& Analysis, int32 Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier,
	TArray<TQueryHandle<FDefinition>>& OutDefinitions);

// The data of AnalyzeDefinition and of what it calls. AddExpressionAnalysis adds them.
void AddDefinitionAnalysis(FQueryRegistration& Registration);

// Whether Name, the name of a macro call, is the word of a built-in macro with a qualifier: an error whatever the qualifier
// is, under which nothing of the macro call is analyzed (IdentifierAnalysis.cpp)
bool IsQualifiedMacroName(const FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Name);

// As AnalyzeIdentifier (IdentifierAnalysis.cpp). False if not handled.
[[nodiscard]] bool AnalyzeIdentifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs,
	int32& OutNode);

// What the resolution of an identifier reads of its CExprIdentifierUnresolved: one of the root, or the one the legacy
// analyzer makes of the name of an operator and sets as the callee of the operator's node, which no node of the root is
struct FIdentifierUse
{
	// As _Symbol
	uLang::CUTF8String Name;

	// As FindMappedVstNode (LSA:24109-24119): the identifier or the nearest mapped node around it, for glitches and Source
	const VerseInc::CExpressionBase* MappedNode = nullptr;

	// Whether the mapping is the identifier's own: the node made of it then has it
	bool bMapped = false;

	// Where an identifier the legacy analyzer makes is analyzed (GetPosition). -1: where MappedNode is written.
	int32 Position = -1;

	// As _bAllowUnrestrictedAccess
	bool bAllowUnrestrictedAccess = false;

	// The qualifier is `(super:)`
	bool bSuperQualified = false;

	// As ExprArgs.ReadWriteContext
	EReadWriteContext ReadWriteContext = EReadWriteContext::Complete;
};

// As CExprIdentifierOverloadedFunction: the callee of a call whose name means several functions, until the call chooses one
// by its argument. No node of the tree is made of it: a tree the legacy analyzer leaves one in is the tree of an error.
// One that is not called, which an accessor attribute takes, is a node of the tree (FAnalyzedOverloadedFunction).
struct FOverloadedCallee
{
	// The identifier it is made of
	FIdentifierUse Identifier;

	// As _FunctionOverloads: the functions, in the lookup's order
	TArray<TQueryHandle<FDefinition>> FunctionOverloads;

	// As _TypeOverload: the definition of the one type the name means too. Null if it means none.
	TQueryHandle<FDefinition> TypeOverload;

	// As Context(): a node of the tree, what is on the left of the dot. -1 if nothing is.
	int32 Context = -1;

	// As _bConstructor: the identifier has `<constructor>`
	bool bConstructor = false;
};

// As AnalyzeExpression of the callee of a call. Where it is an identifier that means several functions OutNode is -1 and
// OutOverloaded has them. False if not handled.
[[nodiscard]] bool AnalyzeCallee(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Callee, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode,
	FOverloadedCallee& OutOverloaded);

// As AnalyzeIdentifier of the callee of a call (IdentifierAnalysis.cpp): OutNode and OutOverloaded as AnalyzeCallee gives them
[[nodiscard]] bool AnalyzeCalleeIdentifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs,
	int32& OutNode, FOverloadedCallee& OutOverloaded);

// As AnalyzeExpressionAst of the callee the legacy analyzer sets on Operator, the node of an operator or the node one it
// makes is mapped as: an identifier of Name, the operator's name, with no mapping (IdentifierAnalysis.cpp). OutNode and
// OutOverloaded as AnalyzeCallee gives them.
[[nodiscard]] bool AnalyzeOperatorCallee(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Operator, const uLang::CUTF8String& Name, const FExprCtx& ExprCtx, int32& OutNode,
	FOverloadedCallee& OutOverloaded);

// As AnalyzeIdentifier of an identifier the legacy analyzer makes of Name, a name of the source, with no qualifier, no
// context and no attribute. MappedNode: the nearest node around it that has a mapping, which is the identifier's own if
// bMapped. Position: where it is analyzed, as GetPosition. False if not handled.
[[nodiscard]] bool AnalyzeMadeIdentifier(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& MappedNode, bool bMapped, const uLang::CUTF8String& Name, int32 Position,
	const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeMadeIdentifier, of the identifier of a name the legacy analyzer generated: Local, the one definition that has it
[[nodiscard]] bool AnalyzeGeneratedLocalUse(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& MappedNode, bool bMapped, const TQueryHandle<FDefinition>& Local, int32 Position,
	const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeUnionVariantType (LSA:15636-15737) of Invocation, whose analyzed callee CalleeNode is a variant of a union: the
// value of the union with the argument as the payload (UnionAnalysis.cpp). False if not handled.
[[nodiscard]] bool AnalyzeUnionVariantType(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, int32 CalleeNode, const FExprCtx& ExprCtx, int32& OutNode);

// As CFunction::IsConstructor of Function, which an identifier means: `constructor` among its attributes. A built-in
// function is none. False if not handled.
[[nodiscard]] bool IsConstructorFunction(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Function, bool& bOutConstructor);

// As Instantiate (LSA:23807-23900) of Function, a function that is called: OutFunctionType is the type it is called through,
// of a function with type variables its type with a flow type of the analysis for each, which OutInstantiatedTypeVariables
// has. ContextNode: what is on the left of the dot, -1 if nothing is: a method of a parametric class has the arguments of
// the instance the context is. False if not handled: an extension method.
[[nodiscard]] bool InstantiateFunction(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Function, int32 ContextNode, TQueryHandle<FFunctionType>& OutFunctionType,
	TArray<FInstantiatedTypeVariable>& OutInstantiatedTypeVariables);

// As SemanticTypeUtils::StripTypeVariables (LST:5854-5875) of NormalType: what a type variable is bounded by
TQueryHandle<FType> StripTypeVariables(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& NormalType);

// As SemanticTypeUtils::TypeLiteralConstraints with the scope of the use (LST:5930-5970): what the type of types of
// Class, a class of the source, requires where the root is. False if not handled.
[[nodiscard]] bool GetTypeLiteralConstraints(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Class, Verse::ETypeConstraintFlags& OutConstraints);

// As the Deferred_ValidateType task of the identifier of a function (LSA:13863-13876), of those the tree has with
// instantiated type variables, whose return type is known when the root is analyzed. False if not handled.
[[nodiscard]] bool ValidateInstantiatedFunctionTypes(FExpressionAnalysis& Analysis);

// As AsSubscriptCall (LegacyExpression.cpp:1675-1695): whether Node, a node of the tree, is a call of an `operator'()'`
// of an array or a map. OutContainer: the node of what is indexed, the first element of its argument.
bool IsSubscriptCall(FExpressionAnalysis& Analysis, int32 Node, int32& OutContainer);

// As GetErrorDesc of the class of Node, a node of Tree (CallAnalysis.cpp). False if not handled: a class it does not have.
[[nodiscard]] bool GetErrorDesc(const FAnalyzedExpression& Tree, int32 Node, uLang::CUTF8String& OutDesc);

// As DecayReference (LSA:11494-11519): the read of Node, a node of the tree whose type is a reference, or else Node
int32 DecayReference(FExpressionAnalysis& Analysis, int32 Node);

// As the CExprIdentifierFunction ResolveOverloadedCallee puts in the place of an overloaded callee (LSA:16182-16226):
// OutNode is the identifier of Function, the one of Overloaded's functions the call chose, of the type FunctionType, with
// InstantiatedTypeVariables. Invocation: the call, which what is reported of the function is on. False if not handled.
[[nodiscard]] bool ResolveOverloadedIdentifier(FExpressionAnalysis& Analysis, const FOverloadedCallee& Overloaded, const VerseInc::CExpressionBase& Invocation,
	const TQueryHandle<FDefinition>& Function, const TQueryHandle<FFunctionType>& FunctionType, TConstArrayView<FInstantiatedTypeVariable> InstantiatedTypeVariables, int32& OutNode);

// The data of AnalyzeIdentifier, FOperatorNames (DeclarationQueries.h) with them. AddExpressionAnalysis adds them, and the lookup of an identifier with the type expression analysis.
void AddIdentifierAnalysis(FQueryRegistration& Registration);

// As AnalyzeInvocation (CallAnalysis.cpp). False if not handled.
[[nodiscard]] bool AnalyzeInvocation(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, const FExprCtx& ExprCtx, const FExprArgs& ExprArgs, int32& OutNode);

// As AnalyzeInvocation from where the callee is one function and the argument is analyzed (LSA:16815-17010). Invocation:
// the node the call is of, which has a mapping; NodeType: of the node of the tree. Analyzed: the bracket style, the
// operator, and the callee and the argument, nodes of the tree. CalledValueNode and OriginalCalleeType: of a value that is
// called through `operator'()'`, -1 and the type of the callee of any other call. False if not handled.
[[nodiscard]] bool AnalyzeFunctionCall(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Invocation, VerseInc::EAstNodeType NodeType, FAnalyzedInvocation Analyzed, int32 CalledValueNode,
	const TQueryHandle<FType>& OriginalCalleeType, const FExprCtx& ExprCtx, int32& OutNode);

// As ResolveOverloadedCallee (LSA:16165-16333): the choice among the functions of OverloadedCallee by the type of
// InOutArgument, a node of the tree. OutCallee: the identifier of the function that is chosen. Where that is an extension
// method it has no context, and InOutArgument is the tuple of the context, or of `Self`, and the argument. -1 where none
// is chosen: what the legacy analyzer reports of that is reported, and the call is an error. False if not handled.
[[nodiscard]] bool ResolveOverloadedCallee(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Invocation, const FOverloadedCallee& OverloadedCallee, int32& InOutArgument,
	int32& OutCallee);

// As AnalyzeBinaryArithmetic and AnalyzeComparison, and as AnalyzeUnaryArithmetic of a negation that folds into nothing: a
// call of the built-in functions of the operator's name (CallAnalysis.cpp). False if not handled.
[[nodiscard]] bool AnalyzeBinaryArithmetic(FExpressionAnalysis& Analysis, const VerseInc::CExprBinaryArithmetic& Arithmetic, const FExprCtx& ExprCtx, int32& OutNode);
[[nodiscard]] bool AnalyzeComparison(FExpressionAnalysis& Analysis, const VerseInc::CExprComparison& Comparison, const FExprCtx& ExprCtx, int32& OutNode);
[[nodiscard]] bool AnalyzeNegation(FExpressionAnalysis& Analysis, const VerseInc::CExprUnaryArithmetic& Arithmetic, const FExprCtx& ExprCtx, int32& OutNode);

// As AnalyzeQueryValue: `X?`, a call of the built-in functions of `operator'?'` (CallAnalysis.cpp). False if not handled.
[[nodiscard]] bool AnalyzeQueryValue(FExpressionAnalysis& Analysis, const VerseInc::CExprQueryValue& QueryValue, const FExprCtx& ExprCtx, int32& OutNode);

// As SynthesizeAssignOpCall (LSA:23404-23434): the call a compound assignment is, of the functions of OperatorName, the
// name of its operator, and the tuple of Lhs, the left side, a node of the tree, and the right side (CallAnalysis.cpp).
// False if not handled.
[[nodiscard]] bool AnalyzeAssignOpCall(FExpressionAnalysis& Analysis, const VerseInc::CExprAssignment& Assignment, const uLang::CUTF8String& OperatorName, int32 Lhs, const FExprCtx& ExprCtx,
	int32& OutNode);

// As AnalyzeTupleValue of a tuple the analyzer makes of Elements whose first element is analyzed already
// (FirstTupleElementAlreadyAnalyzed, LSA:17371): FirstElementNode, a node of the tree. Source and bMapped: of the node of
// the tree. False if not handled.
[[nodiscard]] bool AnalyzeTupleValueAfterFirst(FExpressionAnalysis& Analysis, const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Elements, const VerseInc::SAstNodeId& Source,
	bool bMapped, const FExprCtx& ExprCtx, int32 FirstElementNode, int32& OutNode);

// As AnalyzeTupleValue (LSA:17335-17387), of a tuple the legacy analyzer makes of NumElements elements none of which is
// named: AnalyzeElement analyzes the element of an index with the context it is given. Source and bMapped: of the node of
// the tree. False if not handled.
[[nodiscard]] bool AnalyzeMadeTuple(FExpressionAnalysis& Analysis, int32 NumElements, const VerseInc::SAstNodeId& Source, bool bMapped, const FExprCtx& ExprCtx,
	TFunctionRef<bool(int32, const FExprCtx&, int32&)> AnalyzeElement, int32& OutNode);

// As AnalyzeExpressionAst of a CExprQueryValue the legacy analyzer makes of Operand, a node of the tree, and maps as
// MappedNode with SetNonReciprocalMappedVstNode: `Operand?` that no node of the root is. False if not handled.
[[nodiscard]] bool AnalyzeMadeQueryValue(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& MappedNode, int32 Operand, const FExprCtx& ExprCtx, int32& OutNode);

// The data of AnalyzeInvocation. AddExpressionAnalysis adds it.
void AddCallAnalysis(FQueryRegistration& Registration);

// As AnalyzeSet and AnalyzeAssignment (AssignmentAnalysis.cpp): `set X`, `set X = Value` and `set X += Value`. False if not handled.
[[nodiscard]] bool AnalyzeSet(FExpressionAnalysis& Analysis, const VerseInc::CExprSet& Set, const FExprCtx& ExprCtx, int32& OutNode);
[[nodiscard]] bool AnalyzeAssignment(FExpressionAnalysis& Analysis, const VerseInc::CExprAssignment& Assignment, const FExprCtx& ExprCtx, int32& OutNode);

// Whether Definition is `set M[K] : false`, which removes a key of a map (LSA:20871-20883)
bool IsMapRemoval(IQueryContext& Context, const VerseInc::CExprDefinition& Definition);

// As AnalyzeDefinition of one (LSA:20884-20908): OutNode is the call its `set` is of, or the error it is. False if not handled.
[[nodiscard]] bool AnalyzeMapRemoval(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& Definition, const FExprCtx& ExprCtx, int32& OutNode);

// The callee AnalyzeInvocation gives the call a map removal is of (LSA:16632-16738): the identifier of the built-in
// function that removes a key, of Invocation, where RemovalMap, a node of the tree, of the type DecayedCalleeType, is
// called. OutCallee: -1 where the value is none a key can be removed from, which is reported. False if not handled.
[[nodiscard]] bool AnalyzeMapRemovalCallee(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, int32 RemovalMap, const TQueryHandle<FType>& DecayedCalleeType,
	int32& OutCallee);

// The data of AnalyzeAssignment. AddExpressionAnalysis adds it.
void AddAssignmentAnalysis(FQueryRegistration& Registration);

// As FindMappedVstNode (LSA:24109-24119), of a node of the tree: the node a glitch of it is on. Null where it is mapped to a Vst node no desugared node has, or nothing has a mapping.
[[nodiscard]] const VerseInc::CExpressionBase* FindMappedNode(const FExpressionAnalysis& Analysis, int32 Node);

// As ConstrainExpressionToType: requires the type of Expression, a node of the tree, to be below NegativeType, and reports
// TypeError where it is not. False if not handled.
[[nodiscard]] bool ConstrainExpressionToType(FExpressionAnalysis& Analysis, int32 Expression, const TQueryHandle<FType>& NegativeType, VerseLegacy::EDiagnostic TypeError,
	const char* TypeDescription, const char* ExpressionDescription);

// As ApplyTypeToExpression: requires the type of Expression, a node of the tree, to be below NegativeType, and OutNode is
// the CExprInvokeType around it, whose type is PositiveType. False if not handled.
[[nodiscard]] bool ApplyTypeToExpression(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType, int32 Expression,
	VerseLegacy::EDiagnostic TypeError, const char* TypeDescription, const char* ExpressionDescription, int32& OutNode);

// As TSRef<CExprNewPointer>::New: the pointer of PointerType that Value, a node of the tree, is the first value of
int32 AddNewPointer(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& PointerType, int32 Value);
