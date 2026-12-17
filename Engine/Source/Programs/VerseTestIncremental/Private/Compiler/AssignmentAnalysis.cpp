// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ExpressionAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuildQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ReactiveAnalysis.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"

// `set X`, `set X = Value` and `set X += Value`, as AnalyzeSet and AnalyzeAssignment of the legacy analyzer.
// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

struct FAssignmentWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// The module and the name of the interface whose classes are told of each write of a `var` (ImplementsPropertyChangedInterface)
	FOffsetString PropertyChangedInterfaceModulePath;
	FOffsetString PropertyChangedInterfaceName;

	// As Verse::Version::SetMutatesFallibility
	uint32 SetMutatesFallibilityVersion = 0;

	// By CExprAssignment::EOp, as GetAssignmentOpName: none of `=`, `operator'+='`, `'-='`, `'*='`, `'/='`
	TOffsetArray<FOffsetString> AssignmentOpNames;

	// As _LogicLitSym_False: the value domain of a map removal
	FOffsetString FalseLiteral;

	// The module and the names of the built-in functions a map removal calls: of a map (_MapRemoveKey) and of a weak
	// map (_WeakMapRemoveKey)
	FOffsetString MapRemoveKeyModulePath;
	FOffsetString MapRemoveKeyName;
	FOffsetString WeakMapRemoveKeyName;
};
NESS_REFLECT_STRUCT(, FAssignmentWords, void, PropertyChangedInterfaceModulePath, PropertyChangedInterfaceName, SetMutatesFallibilityVersion, AssignmentOpNames, FalseLiteral, MapRemoveKeyModulePath,
	MapRemoveKeyName, WeakMapRemoveKeyName);

static FAssignmentWords MakeAssignmentWords()
{
	FAssignmentWords Words;
	Words.PropertyChangedInterfaceModulePath = "/Verse.org/Native";
	Words.PropertyChangedInterfaceName = "property_changed_interface";
	Words.SetMutatesFallibilityVersion = VerseLegacy::Verse::Version::SetMutatesFallibility;
	Words.AssignmentOpNames = {"", "operator'+='", "operator'-='", "operator'*='", "operator'/='"};
	Words.FalseLiteral = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::False));
	Words.MapRemoveKeyModulePath = MakeBuiltInModule().Path;
	Words.MapRemoveKeyName = "RemoveKey";
	Words.WeakMapRemoveKeyName = "RemoveWeakMapKey";
	return Words;
}

void AddAssignmentAnalysis(FQueryRegistration& Registration)
{
	Registration.AddData(MakeAssignmentWords());
}

// As _MapRemoveKey, and as _WeakMapRemoveKey if bWeak: the built-in function a removal from a map, or from a weak map, calls
static TQueryHandle<FDefinition> GetMapRemoveKey(IQueryContext& Context, bool bWeak)
{
	// TODO: a named handle of the built-in table, whose reflection list is at its limit of members
	const FAssignmentWords& Words = *Context.GetQueryData<FAssignmentWords>();
	const uLang::CUTF8String& Name = bWeak ? Words.WeakMapRemoveKeyName : Words.MapRemoveKeyName;
	const FBuiltInEntry* Entry = Context.Execute(BuiltInTableQuery).Get()->Entries.FindByPredicate(
		[&Words, &Name](const FBuiltInEntry& Listed) { return Listed.ModulePath == Words.MapRemoveKeyModulePath && Listed.Name == Name; });
	checkf(Entry != nullptr && Entry->LookupDefinitions.Num() == 1, TEXT("The built-in table has no function that removes a key of a map"));
	return Entry->LookupDefinitions[0];
}

// As ValidateReferenceType (LSA:15741-15772): the reference type of Expression, a node of the tree, null if it has none,
// which is reported unless its type is the unknown type. False if not handled.
static bool ValidateReferenceType(FExpressionAnalysis& Analysis, int32 Expression, TQueryHandle<FType>& OutReferenceType)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	const FAnalyzedNode& Node = Tree.Nodes[Expression];

	OutReferenceType = TQueryHandle<FType>();
	if (IsUnknownType(Analysis, Node.ResultType))
	{
		return true;
	}
	const TQueryHandle<FType> NormalType = GetNormalType(Analysis, Node.ResultType);
	if (NormalType.Get()->Kind == ETypeKind::Reference)
	{
		OutReferenceType = NormalType;
		return true;
	}

	if (!Node.bMapped || Tree.FindVstNode(Expression) != nullptr)
	{
		// TODO: the glitch is on _Context._VstNode where the expression has no mapping, and on the Vst node of an
		// expression that is mapped to one no desugared node has
		return false;
	}
	const VerseInc::CExpressionBase& Source = *Tree.GetSource(Expression);
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Data && !Tree.GetIdentifier(Expression).Definition.Get()->bVar)
	{
		ReportGlitch(Analysis.Glitches, Source, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			uLang::CUTF8String("Cannot assign to this value because `%s` is not declared with `var`; add `var` to that declaration to make it assignable.",
				GetQualifiedName(*Tree.GetIdentifier(Expression).Definition.Get()).AsCString()));
		return true;
	}
	const TQueryHandle<FType> PrintedType = GetPrintedType(Analysis, NormalType);
	if (PrintedType.IsNullOrEmpty())
	{
		// TODO: the code of a type with the type of a class identifier in it: with what a class satisfies in AsCode
		return false;
	}
	ReportGlitch(Analysis.Glitches, Source, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
		uLang::CUTF8String("The assignment's left hand expression type `%s` cannot be assigned to", AsCode(Analysis.Context, *PrintedType.Get()).AsCString()));
	return true;
}

bool AnalyzeSet(FExpressionAnalysis& Analysis, const VerseInc::CExprSet& Set, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeSet (LSA:15774-15834)
	FAnalyzedExpression& Tree = Analysis.Tree;

	if (Set._bIsLive && !IsReactiveProgrammingEnabled(Analysis.Context))
	{
		ReportGlitch(Analysis.Glitches, Set, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier, "Unknown identifier `live`.");
		OutNode = AddError(Analysis, Set);
		return true;
	}

	FExprCtx OperandCtx = ExprCtx;
	if (VerseLegacy::VerseFN::UploadedAtFNVersion::DisallowSetExprOutsideAssignment(Analysis.UploadedAtFNVersion))
	{
		// Disallow `set` outside of assignment: `set X = 5` is ok, `set X` is not
		if (!ExprCtx.bOuterIsAssignmentLhs)
		{
			// As ReplaceNodeWithError: the error has the `set`, whose operand is not analyzed and is no node of the tree
			ReportGlitch(Analysis.Glitches, Set, VerseLegacy::EDiagnostic::ErrSemantic_SetExprUsedOutsideAssignment,
				"`set ...` cannot appear on its own; it can only be used in the left-hand side of an assignment, e.g. `set X = 2`");
			OutNode = AddError(Analysis, Set);
			return true;
		}
		OperandCtx = OperandCtx.WithOuterIsAssignmentLhs(false);
	}

	int32 OperandNode = -1;
	if (!AnalyzeExpression(Analysis, *Set.Operand(), OperandCtx.WithInReferenceableContext().WithInSetContext(), OperandNode))
	{
		return false;
	}

	if (ExprCtx.bIsMapRemoval)
	{
		// `set M[K] : false` lowers its operand to a void-returning RemoveKey call. If it didn't (e.g. `set F[1] : false`
		// calling a <decides> function), the target isn't assignable, so report it the same way `set F[1] = V` does. The
		// definition takes the operand in place of the `set` (LSA:20903-20907), of which no node is made.
		bool bRemoval = false;
		if (Tree.Nodes[OperandNode].GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			const int32 Callee = Tree.GetInvocation(OperandNode).Callee;
			bRemoval = Callee != -1 && Tree.Nodes[Callee].GetNodeType() == VerseInc::EAstNodeType::Identifier_Function
				&& (Tree.GetIdentifier(Callee).Definition == GetMapRemoveKey(Analysis.Context, false) || Tree.GetIdentifier(Callee).Definition == GetMapRemoveKey(Analysis.Context, true));
		}
		TQueryHandle<FType> OperandReferenceType;
		if (!bRemoval && !ValidateReferenceType(Analysis, OperandNode, OperandReferenceType))
		{
			return false;
		}
		OutNode = OperandNode;
		return true;
	}

	// The type is the reference type of the operand, the unknown type of an operand with none. The `set` stays where it is.
	TQueryHandle<FType> OperandType;
	if (!ValidateReferenceType(Analysis, OperandNode, OperandType))
	{
		return false;
	}
	if (OperandType.IsNullOrEmpty())
	{
		OperandType = Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	}
	OutNode = Tree.AddAnalyzedNode(VerseInc::EAstNodeType::Invoke_Set, GetSourceId(Analysis, Set), IsMapped(Set), OperandType, MakeArrayView(&OperandNode, 1));
	return true;
}

// As ImplementsPropertyChangedInterface (LSA:5951-5968): whether Class or a class it inherits from has the interface of
// that path among the super interfaces written for it. False if not handled.
static bool ImplementsPropertyChangedInterface(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Class, bool& bOutImplements)
{
	IQueryContext& Context = Analysis.Context;
	const FAssignmentWords& Words = *Context.GetQueryData<FAssignmentWords>();

	// What the program has at that path: no class implements an interface that is not there
	bOutImplements = false;
	const TQueryHandle<FModuleParts> Module = Context.Execute(ModulePartsQuery, Analysis.Project, VerseLegacy::EPackageRole::Source, Words.PropertyChangedInterfaceModulePath);
	const TArray<TQueryHandle<FDefinition>> Interfaces = FindModuleDefinitions(Context, Module, Words.PropertyChangedInterfaceName);
	if (Interfaces.IsEmpty())
	{
		return true;
	}

	TArray<TQueryHandle<FDefinition>> Visited;
	for (TQueryHandle<FDefinition> Super = Class; !Super.Identity.IsZero();)
	{
		if (Visited.Contains(Super))
		{
			// A ring of classes
			return false;
		}
		Visited.Add(Super);

		const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Analysis.Project, Super).Get();
		if (SuperTypes.Kind != ESuperTypesKind::Analyzed)
		{
			// TODO: a class whose super types are not handled, as one with a built-in super class (SuperTypesQuery)
			return false;
		}
		for (const FSuperType& SuperInterface : SuperTypes.SuperInterfaces)
		{
			if (Interfaces.Contains(SuperInterface.Definition))
			{
				bOutImplements = true;
				return true;
			}
		}
		Super = SuperTypes.SuperClass.Definition;
	}
	return true;
}

// As FindPropertyInterfaceChangedVar (LSA:23166-23214), of WriteTarget, the analyzed target of a write: OutVar is the
// identifier of the root `var` it writes if that is of a class that is told of the write, -1 if not. False if not handled.
static bool FindPropertyInterfaceChangedVar(FExpressionAnalysis& Analysis, int32 WriteTarget, int32& OutVar)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	OutVar = -1;

	// Walk down partial writes (Arr[I], Map[K], S.F) to the root var being written
	int32 It = WriteTarget;
	for (;;)
	{
		// As RemoveSubscripts (LegacyExpression.cpp:1697-1713)
		for (int32 Container = -1; IsSubscriptCall(Analysis, It, Container);)
		{
			It = Container;
		}
		if (Tree.Nodes[It].GetNodeType() == VerseInc::EAstNodeType::Invoke_PointerToReference)
		{
			It = Tree.GetChildren(It)[0];
		}
		if (Tree.Nodes[It].GetNodeType() != VerseInc::EAstNodeType::Identifier_Data)
		{
			return true;
		}

		const FAnalyzedIdentifier& StructMember = Tree.GetIdentifier(It);
		const FDefinition& StructData = *StructMember.Definition.Get();
		EClassDefinitionKind StructKind = EClassDefinitionKind::Class;
		if (IsLocal(StructData) || !IsSourceMember(StructData) || StructData.Scope.Get()->Kind != EScopeKind::Class
			|| GetClassMacroCall(Analysis.Context, *StructData.Scope.Get()->Type.Get(), StructKind) == nullptr || StructKind != EClassDefinitionKind::Struct)
		{
			break;
		}
		if (StructMember.Context == -1)
		{
			// A member read from nothing is no such var
			return true;
		}
		It = StructMember.Context;
	}

	const FAnalyzedIdentifier& IdentifierData = Tree.GetIdentifier(It);
	const FDefinition& Data = *IdentifierData.Definition.Get();
	if (IsLocal(Data) || !IsSourceMember(Data) || Data.Scope.Get()->Kind != EScopeKind::Class)
	{
		return true;
	}

	const TQueryHandle<FDefinition>& Class = Data.Scope.Get()->Type;
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (GetClassMacroCall(Analysis.Context, *Class.Get(), ClassKind) == nullptr)
	{
		// TODO: a scope of a class whose definition has no class macro: no form that is handled has one (GetClassMacroCall)
		return false;
	}
	if (ClassKind == EClassDefinitionKind::Interface)
	{
		// The scope of an interface is no class's
		return true;
	}

	// As IsPropertyChangedInterfaceClassVar: a `var` that is not native
	if (!Data.bVar)
	{
		return true;
	}
	bool bImplements = false;
	if (!ImplementsPropertyChangedInterface(Analysis, Class, bImplements))
	{
		return false;
	}
	if (!bImplements)
	{
		return true;
	}
	const FDefinitionAttributes& Attributes = *Analysis.Context.Execute(DefinitionAttributesQuery, Analysis.Project, IdentifierData.Definition).Get();
	const ESpecifier Native = Attributes.bNotHandled ? ESpecifier::NotHandled : IsNative(*Analysis.Context.Execute(BuiltInTableQuery).Get(), Attributes);
	OutVar = Native == ESpecifier::No ? It : -1;
	return Native != ESpecifier::NotHandled;
}

// As FindPropertyInterfaceChangedVarLhs (LSA:23156-23164), of Lhs, the analyzed left side of an assignment: whether the
// `var` it writes is of a class that is told of the write. False if not handled.
static bool FindPropertyInterfaceChangedVarLhs(FExpressionAnalysis& Analysis, int32 Lhs, bool& bOutFound)
{
	bOutFound = false;
	if (Analysis.Tree.Nodes[Lhs].GetNodeType() != VerseInc::EAstNodeType::Invoke_Set)
	{
		return true;
	}
	int32 Var = -1;
	if (!FindPropertyInterfaceChangedVar(Analysis, Analysis.Tree.GetChildren(Lhs)[0], Var))
	{
		return false;
	}
	bOutFound = Var != -1;
	return true;
}

bool IsMapRemoval(IQueryContext& Context, const VerseInc::CExprDefinition& Definition)
{
	// Pattern match for 'set <invocation> : false'
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	if (Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Invoke_Set)
	{
		return false;
	}
	const VerseInc::CExpressionBase* Operand = static_cast<const VerseInc::CExprSet&>(*Element).Operand().Get();
	const VerseInc::CExpressionBase* Domain = Definition.ValueDomain().Get();
	if (Operand == nullptr || Operand->GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation || Domain == nullptr
		|| Domain->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return false;
	}

	// Do not want to match syntax ': false = <some_value>'. Deliberately matches the literal token `false` rather than
	// anything denoting the empty type, e.g. an alias.
	return static_cast<const VerseInc::CExprInvocation&>(*Operand)._CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets && !Definition.Value()
		&& static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Domain)._Symbol.GetText() == Context.GetQueryData<FAssignmentWords>()->FalseLiteral.ToStringView();
}

// As IsMapRemovalEnabled (LSA:88-92)
static bool IsMapRemovalEnabled(IQueryContext& Context)
{
	return Context.Execute(BuildSettingsQuery).Get()->bEnableMapRemoval;
}

bool AnalyzeMapRemoval(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& Definition, const FExprCtx& ExprCtx, int32& OutNode)
{
	// Removal is still missing some cases, so it's off unless the verse.EnableMapRemoval CVar turns it on
	if (!IsMapRemovalEnabled(Analysis.Context))
	{
		ReportGlitch(Analysis.Glitches, Definition, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Removing a key from a map with `set M[K] : false` is not available yet.");
		OutNode = AddError(Analysis, Definition);
		return true;
	}

	// Analyze `set M[K]` so the map arrives as a reference and the argument tuple (map, key) gets built. AnalyzeSet gives
	// the invocation instead of the set expr.
	return AnalyzeExpression(Analysis, *Definition.Element(), ExprCtx.WithOuterIsAssignmentLhs(true).WithIsMapRemoval(true).WithInReferenceableContext(), OutNode);
}

bool AnalyzeMapRemovalCallee(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, int32 RemovalMap, const TQueryHandle<FType>& DecayedCalleeType, int32& OutCallee)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;
	OutCallee = -1;

	// Removal only applies to maps. `set SomeArray[0] : false` and removal from a property_changed_interface class's var
	// both reach here and have to be rejected
	const FMapType* RemovalMapType = GetNormalType(Analysis, DecayedCalleeType).Get()->As<FMapType>();
	if (RemovalMapType == nullptr)
	{
		const TQueryHandle<FType> PrintedType = GetPrintedType(Analysis, DecayedCalleeType);
		if (PrintedType.IsNullOrEmpty())
		{
			// TODO: the code of a type with the type of a class identifier in it: with what a class satisfies in AsCode
			return false;
		}
		ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			uLang::CUTF8String("`set X[K] : false` removes a key from a map, but this is a value of type `%s`.", AsCode(Context, *PrintedType.Get()).AsCString()));
		return true;
	}

	// Walk from the map down to the var it's stored in, through lookups (`M[K]`) and struct fields (`S.F`), since writing
	// the changed map back writes every container on that path
	int32 RemovalRoot = RemovalMap;
	for (;;)
	{
		int32 Container = -1;
		if (IsSubscriptCall(Analysis, RemovalRoot, Container))
		{
			RemovalRoot = Container;
			continue;
		}

		// A struct is a value, so writing one of its fields writes the struct too. A class field is a separate object, so
		// the walk stops there
		int32 FieldExpr = RemovalRoot;
		if (Tree.Nodes[FieldExpr].GetNodeType() == VerseInc::EAstNodeType::Invoke_PointerToReference)
		{
			FieldExpr = Tree.GetChildren(FieldExpr)[0];
		}
		if (Tree.Nodes[FieldExpr].GetNodeType() != VerseInc::EAstNodeType::Identifier_Data || Tree.GetIdentifier(FieldExpr).Context == -1)
		{
			break;
		}
		const FDefinition& Field = *Tree.GetIdentifier(FieldExpr).Definition.Get();
		if (IsLocal(Field))
		{
			break;
		}
		if (!IsSourceMember(Field))
		{
			// TODO: IsStruct of the scope of a built-in member (LSA:16690-16695)
			return false;
		}
		if (Field.Scope.Get()->Kind != EScopeKind::Class)
		{
			break;
		}
		EClassDefinitionKind FieldScopeKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Context, *Field.Scope.Get()->Type.Get(), FieldScopeKind) == nullptr)
		{
			// TODO: IsStruct of a class that is made of no macro (LSA:16690-16695)
			return false;
		}
		if (FieldScopeKind != EClassDefinitionKind::Struct)
		{
			break;
		}
		RemovalRoot = Tree.GetIdentifier(FieldExpr).Context;
	}

	// A module-scoped `var` is always a persistent or session `weak_map`, and neither supports removal yet. Checking the
	// root also rejects maps nested inside one
	{
		int32 RootVarExpr = RemovalRoot;
		if (Tree.Nodes[RootVarExpr].GetNodeType() == VerseInc::EAstNodeType::Invoke_PointerToReference)
		{
			RootVarExpr = Tree.GetChildren(RootVarExpr)[0];
		}
		if (Tree.Nodes[RootVarExpr].GetNodeType() == VerseInc::EAstNodeType::Identifier_Data)
		{
			// As IsModuleScopedVar
			const FDefinition& RootVar = *Tree.GetIdentifier(RootVarExpr).Definition.Get();
			if (RootVar.bVar && GetLogicalScope(RootVar.Scope).Get()->Kind == EScopeKind::ModulePart)
			{
				ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
					uLang::CUTF8String("Removing a key from module-scoped `var` `%s` (a persistent or session `weak_map`) is not supported.", RootVar.Name.AsCString()));
				return true;
			}
		}
	}

	// Assignments to these vars call OnPropertyChangedFromVerse, but removal doesn't yet, so reject it rather than
	// silently skip the notification
	int32 ChangedVar = -1;
	if (!FindPropertyInterfaceChangedVar(Analysis, RemovalMap, ChangedVar))
	{
		return false;
	}
	if (ChangedVar != -1)
	{
		ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
			uLang::CUTF8String("Removing a key from `%s` is not supported yet, because its class implements `property_changed_interface`.",
				Tree.GetIdentifier(ChangedVar).Definition.Get()->Name.AsCString()));
		return true;
	}

	// As Instantiate of _MapRemoveKey, of _WeakMapRemoveKey for a weak map: the identifier has no context, no qualifier
	// and no mapping
	const TQueryHandle<FDefinition> RemoveKey = GetMapRemoveKey(Context, RemovalMapType->bWeak);
	TQueryHandle<FFunctionType> FunctionType;
	TArray<FInstantiatedTypeVariable> InstantiatedTypeVariables;
	if (!InstantiateFunction(Analysis, RemoveKey, -1, FunctionType, InstantiatedTypeVariables))
	{
		return false;
	}
	FAnalyzedIdentifier Identifier;
	Identifier.Definition = RemoveKey;
	OutCallee = Tree.AddIdentifier(VerseInc::EAstNodeType::Identifier_Function, GetSourceId(Analysis, Invocation), false, FunctionType, Identifier, InstantiatedTypeVariables);
	return true;
}

bool AnalyzeAssignment(FExpressionAnalysis& Analysis, const VerseInc::CExprAssignment& Assignment, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeAssignment and AnalyzeAssignment_Internal (LSA:23293-23390)
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	FAnalyzedAssignment Analyzed;
	Analyzed.Op = static_cast<uint8>(Assignment.Op());
	if (!AnalyzeExpression(Analysis, *Assignment.Lhs(), ExprCtx.WithOuterIsAssignmentLhs(true).WithInReferenceableContext(), Analyzed.Lhs))
	{
		return false;
	}

	bool bPropertyInterfaceChangedVar = false;
	if (!FindPropertyInterfaceChangedVarLhs(Analysis, Analyzed.Lhs, bPropertyInterfaceChangedVar) || bPropertyInterfaceChangedVar)
	{
		// TODO: a write of a `var` of a class that implements `property_changed_interface` is a block that keeps the
		// context, assigns and calls `OnPropertyChangedFromVerse` of it (TryAnalyzePropertyInterfaceVarAssignment,
		// LSA:23217-23291): with the members of a value
		return false;
	}

	// Is the Lhs type a reference to mutable? If not, it can't be assigned to: the type is the unknown type, and the right
	// side is not analyzed
	TQueryHandle<FType> LhsType;
	if (!ValidateReferenceType(Analysis, Analyzed.Lhs, LhsType))
	{
		return false;
	}
	if (LhsType.IsNullOrEmpty())
	{
		OutNode = Tree.AddAssignment(GetSourceId(Analysis, Assignment), IsMapped(Assignment), Analysis.Context.Execute(GlobalTypeQuery, ETypeKind::Unknown), Analyzed);
		return true;
	}
	const FReferenceType& LhsReferenceType = *LhsType.Get()->As<FReferenceType>();

	// Ensure that these effectful assignment operators aren't used in a non-control-scope data member initializer
	if (IsInDataOfNoControlScope(Analysis))
	{
		ReportGlitch(Analysis.Glitches, Assignment, VerseLegacy::EDiagnostic::ErrSemantic_CannotInitDataMemberWithSideEffect,
			"Expressions with side effects cannot be used when defining data-members.");
	}

	if (Tree.Nodes[Analyzed.Lhs].GetNodeType() != VerseInc::EAstNodeType::Invoke_Set || Assignment.Lhs()->GetNodeType() != VerseInc::EAstNodeType::Invoke_Set)
	{
		// TODO: a left side with a reference type that is no `set`, which the legacy analyzer expects not to be
		// (ULANG_ENSURE, LSA:23333): with the first form that has one
		return false;
	}

	// The right side of `set live` is in a capture scope, with the effects of a live value, and a `return` or a `break`
	// may not leave that of `=` (LSA:23333-23357). The `set` stays where it is, so the node it is made of says whether it
	// is live. _LiveScope is a scope of the tree that no node names.
	const bool bLive = static_cast<const VerseInc::CExprSet&>(*Assignment.Lhs())._bIsLive;
	const VerseInc::SAstNodeId Source = GetSourceId(Analysis, Assignment);
	TOptional<TGuardValue<int32>> MaybeScopeGuard;
	FExprCtx RightExprCtx = ExprCtx;
	if (bLive)
	{
		int32 LiveScope = -1;
		if (!EnterControlScope(Analysis, Source, LiveScope))
		{
			return false;
		}
		MaybeScopeGuard.Emplace(Analysis.CurrentScope, LiveScope);
		RightExprCtx = WithLiveAssignmentValueEffects(Context, RightExprCtx);
	}

	if (Assignment.Op() != VerseInc::CExprAssignment::EOp::assign)
	{
		if (bLive)
		{
			ReportGlitch(Analysis.Glitches, Assignment, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "`set live` may only be used with `=`.");
		}

		// `+=` and the other compound assignments are each a call of its operator, with the context of the assignment
		return AnalyzeAssignOpCall(Analysis, Assignment, Context.GetQueryData<FAssignmentWords>()->AssignmentOpNames[static_cast<int32>(Assignment.Op())], Analyzed.Lhs, ExprCtx, OutNode);
	}

	TOptional<TGuardValue<FSkipContext>> MaybeReturnableGuard;
	TOptional<TGuardValue<FSkipContext>> MaybeBreakableGuard;
	if (bLive)
	{
		const FSkipContext LiveAssignment{true, VerseInc::EAstNodeType::Assignment, Source};
		MaybeReturnableGuard.Emplace(Analysis.Returnable, LiveAssignment);
		MaybeBreakableGuard.Emplace(Analysis.Breakable, LiveAssignment);
	}

	// Analyze the RHS subexpression
	if (!AnalyzeExpression(Analysis, *Assignment.Rhs(), RightExprCtx.WithResultIsUsed(LhsReferenceType.NegativeValueType), Analyzed.Rhs))
	{
		return false;
	}
	MaybeBreakableGuard.Reset();
	MaybeReturnableGuard.Reset();
	MaybeScopeGuard.Reset();

	// If the RHS might fail, warn that the current behavior is deprecated and will eventually change
	if (Tree.CanFail(Analyzed.Rhs, Analysis.UploadedAtFNVersion))
	{
		if (!Tree.Nodes[Analyzed.Rhs].bMapped || Tree.FindVstNode(Analyzed.Rhs) != nullptr)
		{
			// TODO: the glitch is on _Context._VstNode where the expression has no mapping, and on the Vst node of an
			// expression that is mapped to one no desugared node has
			return false;
		}
		const VerseInc::CExpressionBase& RhsSource = *Tree.GetSource(Analyzed.Rhs);
		if (Analysis.Scope.Get()->Package.Get()->EffectiveVerseVersion < Context.GetQueryData<FAssignmentWords>()->SetMutatesFallibilityVersion)
		{
			ReportGlitch(Analysis.Glitches, RhsSource, VerseLegacy::EDiagnostic::WarnSemantic_DeprecatedFailureOnSetRhs);
		}
		else
		{
			ReportGlitch(Analysis.Glitches, RhsSource, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Failure in the right operand of 'set ... = ...' is not yet implemented.");
		}
	}

	// Apply the LHS pointer's value type to the RHS value
	if (!ApplyTypeToExpression(Analysis, LhsReferenceType.NegativeValueType, LhsReferenceType.PositiveValueType, Analyzed.Rhs, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			"This assignment expects", "the assigned value", Analyzed.Rhs))
	{
		return false;
	}

	// The assignment stays where it is. The assigned data definition's `dictates` requirement is checked when its identifier
	// is resolved.
	OutNode = Tree.AddAssignment(GetSourceId(Analysis, Assignment), IsMapped(Assignment), LhsReferenceType.PositiveValueType, Analyzed);
	const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	return RequireEffects(Analysis, OutNode, EffectSets.Transacts & ~EffectSets.Dictates, ExprCtx.AllowedEffects, "assignment");
}
