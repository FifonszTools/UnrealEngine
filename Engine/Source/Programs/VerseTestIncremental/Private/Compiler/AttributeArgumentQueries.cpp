// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/AttributeArgumentQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/BuildQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/IdentifierQueries.h"
#include "Compiler/TypeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - the attribute is analyzed as any expression, its name as that of any macro call; the walk of the values declines an
//     archetype in the value of a data definition
static constexpr uint32 GAttributeArgumentsQueryVersion = 2;

static void RegisterAttributeArgumentQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&AttributeArgumentsQuery, "AttributeArgumentsQuery")
		.AddVersion(GAttributeArgumentsQueryVersion);

	AddExpressionAnalysis(Registration);

	// The words of the built-in macros, which are no archetype
	Registration.AddData(MakeMacroWords());
}
static const FQueryRegistrar GAttributeArgumentQueriesRegistrar(&RegisterAttributeArgumentQueries);

// As AppendUnsupportedAttributeValueError of MaybeAppendUnsupportedAttributeValueErrors (LSA:19293-19299) of Value, a node of
// Tree. False if not handled.
static bool AppendUnsupportedAttributeValueError(const FAnalyzedExpression& Tree, int32 Value, FGlitchList& Glitches)
{
	uLang::CUTF8String Desc;
	if (!Tree.Nodes[Value].bMapped || !GetErrorDesc(Tree, Value, Desc))
	{
		// TODO: a value with no mapping, which is reported at no place (AppendGlitch of a null Vst node)
		return false;
	}
	ReportGlitch(Glitches, *Tree.GetSource(Value), VerseLegacy::EDiagnostic::ErrAssembler_AttributeError,
		uLang::CUTF8String("Unsupported attribute value expression: %s", Desc.AsCString()));
	return true;
}

// As MaybeAppendUnsupportedAttributeValueErrors (LSA:19291-19380) of Value, a node of Tree, which is the tree of the
// attribute or of the value of a data definition a value names. Visited: those data definitions. False if not handled.
static bool AppendUnsupportedAttributeValueErrors(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FAnalyzedExpression& Tree, int32 Value,
	TArray<TQueryHandle<FDefinition>>& Visited, FGlitchList& Glitches)
{
	PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
	switch (Tree.Nodes[Value].GetNodeType())
	{
	case VerseInc::EAstNodeType::Literal_String:
	case VerseInc::EAstNodeType::Literal_Number:
	case VerseInc::EAstNodeType::Literal_Char:
	case VerseInc::EAstNodeType::Literal_Logic:
	case VerseInc::EAstNodeType::External:
		return true;
	case VerseInc::EAstNodeType::Invoke_MakeArray:
		for (const int32 Element : Tree.GetChildren(Value))
		{
			if (!AppendUnsupportedAttributeValueErrors(Context, Project, Tree, Element, Visited, Glitches))
			{
				return false;
			}
		}
		return true;
	case VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation:
		if (Visited.Num() > 0)
		{
			// TODO: an archetype in the value of a data definition. The legacy analyzer appends the arguments of an archetype
			// in the archetype's own task (LSA:19562), which is queued where the archetype is analyzed (LSA:19631-19634): that
			// of an attribute before that of a value (LSA:22016), so the walk of the attribute finds no argument there, and
			// what it reports depends on the order of the two tasks.
			return false;
		}
		for (const int32 Argument : Tree.GetArchetypeArguments(Value))
		{
			const int32 ArgumentValue = Tree.Nodes[Argument].GetNodeType() == VerseInc::EAstNodeType::Definition ? Tree.GetDefinition(Argument).Value : -1;
			if (ArgumentValue != -1 && Tree.Nodes[ArgumentValue].GetNodeType() == VerseInc::EAstNodeType::Invoke_Type)
			{
				if (!AppendUnsupportedAttributeValueErrors(Context, Project, Tree, Tree.GetInvokeType(ArgumentValue).Argument, Visited, Glitches))
				{
					return false;
				}
			}
			else if (!AppendUnsupportedAttributeValueError(Tree, Value, Glitches))
			{
				return false;
			}
		}
		return true;
	case VerseInc::EAstNodeType::Invoke_MakeOption:
		for (const int32 Operand : Tree.GetChildren(Value))
		{
			if (!AppendUnsupportedAttributeValueErrors(Context, Project, Tree, Operand, Visited, Glitches))
			{
				return false;
			}
		}
		return true;
	case VerseInc::EAstNodeType::Identifier_Data:
	{
		// The value of the data definition the identifier means, as it is analyzed, but for an archetype in it: the task of
		// the attribute's archetype runs when every value outside a function is analyzed
		// (Deferred_OpenFunctionBodyExpressions, LSA:19631)
		const TQueryHandle<FDefinition>& Data = Tree.GetIdentifier(Value).Definition;
		const FDefinition& DataDeclaration = *Data.Get();
		if (!IsSourceMember(DataDeclaration) || DataDeclaration.Kind != EDeclarationKind::Data || Visited.Contains(Data))
		{
			// TODO: a local, a parameter and built-in data, whose node is another or none; and data whose values name
			// each other
			return false;
		}
		const FDataDefinitionValue& DataValue = *Context.Execute(DataDefinitionValueQuery, Project, Data).Get();
		if (DataValue.Kind != EDataDefinitionValueKind::Analyzed)
		{
			// TODO: a value that is not handled, and data with no value
			return false;
		}
		const VerseInc::EAstNodeType DataValueType = DataValue.Value.Nodes[DataValue.Value.Root].GetNodeType();
		if (DataValueType == VerseInc::EAstNodeType::Invoke_Type || DataValueType == VerseInc::EAstNodeType::External)
		{
			Visited.Add(Data);
			const bool bHandled = AppendUnsupportedAttributeValueErrors(Context, Project, DataValue.Value, DataValue.Value.Root, Visited, Glitches);
			Visited.Pop();
			return bHandled;
		}
		return AppendUnsupportedAttributeValueError(Tree, Value, Glitches);
	}
	case VerseInc::EAstNodeType::Invoke_Type:
		return AppendUnsupportedAttributeValueErrors(Context, Project, Tree, Tree.GetInvokeType(Value).Argument, Visited, Glitches);
	case VerseInc::EAstNodeType::Invoke_Invocation:
		if (Tree.GetInvocation(Value).Callee != -1 && Tree.Nodes[Tree.GetInvocation(Value).Callee].GetNodeType() == VerseInc::EAstNodeType::Identifier_Function)
		{
			// TODO: the call of a function, which is no error of the two that make a message (_MakeMessageInternalFunction,
			// _MakeMessageLiteralFunction, LSA:19360-19369): with `localizes`
			return false;
		}
		return AppendUnsupportedAttributeValueError(Tree, Value, Glitches);
	default:
		return AppendUnsupportedAttributeValueError(Tree, Value, Glitches);
	}
	PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
}

bool MaybeAppendUnsupportedAttributeValueErrors(FExpressionAnalysis& Analysis, int32 Value)
{
	TArray<TQueryHandle<FDefinition>> Visited;
	return AppendUnsupportedAttributeValueErrors(Analysis.Context, Analysis.Project, Analysis.Tree, Value, Visited, Analysis.Glitches);
}

// As AnalyzeAttributes of one attribute (LSA:11016-11067): Node, the expression of Attribute, into Tree. False if not
// handled: Tree and Glitches are then no answer.
static bool AnalyzeAttributeExpression(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const SAstNodeRef& Attribute,
	const TQueryHandle<FDefinition>& EnclosingDefinition, const VerseInc::CExpressionBase& Node, FAnalyzedExpression& Tree, FGlitchList& Glitches)
{
	const FScope& ScopeData = *Scope.Get();
	if (ScopeData.Kind != EScopeKind::Snippet && ScopeData.Kind != EScopeKind::ModulePart)
	{
		// TODO: an attribute that is analyzed in the scope of a class, which sees the instance before the version of
		// DisallowInstanceInAttributeExpression (LSA:11026-11052), and one in the scope of a function, as on a member of
		// the class of a parametric type
		return false;
	}
	if (Node.GetNodeType() != VerseInc::EAstNodeType::MacroCall)
	{
		// TODO: a call, `@f(..)`, whose callee is not called and whose argument may name an overloaded function, with the
		// scope of `getter(..)` and `setter(..)` (LSA:11040-11052, 16537, 16775-16778); and a name, a type former and a
		// literal, which the checks of the attributes analyze as where a type is written (AttributeValidationQueries.cpp)
		return false;
	}
	const VerseInc::CExpressionBase& Name = *static_cast<const VerseInc::CExprMacroCall&>(Node).Name();
	if (Name.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		const VerseInc::CExprIdentifierUnresolved& NameIdentifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Name);
		const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
		if (!NameIdentifier.Context() && !NameIdentifier.Qualifier()
			&& (IsMacroWord(*Context.GetQueryData<FMacroWords>(), NameIdentifier._Symbol.GetText(), GetUploadedAtFNVersion(ScopeData), Context.Execute(BuildSettingsQuery).Get()->bEnableUnions)
				|| VerseInc::IsPlainIdentifier(Name, Table.AvailableClass.Get()->Name)))
		{
			// TODO: a built-in macro, as `<block{..}>`, which is no archetype and of which GetAttributeType reports that it is
			// no type (LSA:11003-11010); `scoped{..}` is of the access levels (AccessLevelQueries.h). And `available{..}`,
			// which DefinitionAttributesQuery takes by its name: its archetype is analyzed before any other (LSA:19625-19632)
			// and reports ErrSemantic_UnsupportedAvailableAttributeArg (3696)
			return false;
		}
	}

	Tree.Member = Attribute.Member;
	FExpressionAnalysis Analysis{Context, Project, Attribute, Scope, GetUploadedAtFNVersion(ScopeData), {}, Tree, Glitches};
	Analysis.EnclosingDefinition = EnclosingDefinition;

	// As SExprCtx::Default().WithResultIsUsedAsAttribute(_Program->_attributeClass) (LSA:11018)
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	FTypeDefinition AttributeClass;
	AttributeClass.BuiltIn = Table.AttributeClasses.AttributeClass;
	const FExprCtx ExprCtx = MakeDefaultExprCtx(Context).WithResultIsUsedAsAttribute(Table.EffectSets, Context.Execute(ClassTypeQuery, MoveTemp(AttributeClass), false, FTypeVariableSubstitutionList()));

	// As AnalyzeExpressionAst of the attribute (LSA:11062)
	CollectRootLocals(Analysis, Node);
	int32 RootNode = -1;
	if (!AnalyzeExpression(Analysis, Node, ExprCtx, RootNode) || !CheckLocals(Analysis))
	{
		return false;
	}

	Tree.Root = RootNode;
	return ReplaceFlowTypes(Analysis);
}

void AttributeArgumentsQuery(IQueryContext& Context, TOutputHandle<FAttributeArguments> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FScope> Scope, SAstNodeRef Attribute,
	TQueryHandle<FDefinition> EnclosingDefinition)
{
	const VerseInc::CExpressionBase* Node = Attribute.Get();
	check(Node != nullptr);

	FAttributeArguments Result;
	FGlitchList Glitches;
	if (AnalyzeAttributeExpression(Context, Project, Scope, Attribute, EnclosingDefinition, *Node, Result.Expression, Glitches))
	{
		Result.Kind = EAttributeArgumentsKind::Analyzed;
	}
	else
	{
		DiscardRoot(Result.Expression, Glitches);
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
