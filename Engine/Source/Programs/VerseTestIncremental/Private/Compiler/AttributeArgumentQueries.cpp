// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/AttributeArgumentQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/TypeFormerAnalysis.h"
#include "Compiler/TypeQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - the attribute is analyzed as any expression, its name as that of any macro call; the walk of the values declines an
//     archetype in the value of a data definition
// 3 - tracks no deprecated use
// 4 - the archetype of a built-in class, `available{..}` too
// 5 - a call, `@f(..)`, and a built-in macro but `scoped{..}`; the output has the type of the attribute
// 6 - `getter(..)` and `setter(..)`, from the scope of the class the definition is in
// 7 - `getter(..)` and `setter(..)` of a name that means several functions
// 8 - an attribute in the body of a function that is in no class is analyzed in the scope of that function, unless it
//     names a parameter or a type variable
// 9 - a name with a context whose analysis is an error
// 10 - the attribute of a member of a class in a package before the version that hides the instance, in the class with
//      Self; that of a member of the class of a parametric type, in the scope of its function
// 11 - `tuple(..)`, which is the type it denotes
// 12 - a value that names a data definition with no value is an unsupported value
// 13 - `remover(..)` sees the scope the definition is in, as `getter(..)` and `setter(..)`
static constexpr uint32 GAttributeArgumentsQueryVersion = 13;

struct FAttributeArgumentWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// The built-in functions of the accessor attributes, `getter(..)`, `setter(..)` and `remover(..)`
	FOffsetString Getter;
	FOffsetString Setter;
	FOffsetString Remover;

	// `scoped{..}`
	FOffsetString ScopedMacro;
};
NESS_REFLECT_STRUCT(, FAttributeArgumentWords, void, Getter, Setter, Remover, ScopedMacro);

static FAttributeArgumentWords MakeAttributeArgumentWords()
{
	FAttributeArgumentWords Words;
	Words.Getter = "getter";
	Words.Setter = "setter";
	Words.Remover = "remover";
	Words.ScopedMacro = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Scoped));
	return Words;
}

static void RegisterAttributeArgumentQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&AttributeArgumentsQuery, "AttributeArgumentsQuery")
		.AddVersion(GAttributeArgumentsQueryVersion);

	AddExpressionAnalysis(Registration);

	Registration.AddData(MakeAttributeArgumentWords());
}
static const FQueryRegistrar GAttributeArgumentQueriesRegistrar(&RegisterAttributeArgumentQueries);

// As AppendUnsupportedAttributeValueError of MaybeAppendUnsupportedAttributeValueErrors (LSA:19806-19812) of Value, a node of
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

// As MaybeAppendUnsupportedAttributeValueErrors (LSA:19804-19893) of Value, a node of Tree, which is the tree of the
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
		const VerseInc::CExpressionBase* DataNode = DataDeclaration.Node.Get();
		check(DataNode != nullptr && DataNode->GetNodeType() == VerseInc::EAstNodeType::Definition);
		if (!static_cast<const VerseInc::CExprDefinition&>(*DataNode).Value())
		{
			// The definition has no value
			return AppendUnsupportedAttributeValueError(Tree, Value, Glitches);
		}
		const FDataDefinitionValue& DataValue = *Context.Execute(DataDefinitionValueQuery, Project, Data).Get();
		if (DataValue.Kind != EDataDefinitionValueKind::Analyzed)
		{
			// TODO: a value that is not handled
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

TQueryHandle<FDefinition> GetAttributeTypeClass(const FBuiltInTable& Table, const TQueryHandle<FType>& Type)
{
	if (Type.IsNullOrEmpty())
	{
		return TQueryHandle<FDefinition>();
	}
	TQueryHandle<FType> NormalType = GetNormalType(Type);
	if (const FTypeType* TypeType = NormalType.Get()->As<FTypeType>())
	{
		if (TypeType->PositiveType.IsNullOrEmpty())
		{
			return TQueryHandle<FDefinition>();
		}
		NormalType = GetNormalType(TypeType->PositiveType);
	}
	const FClassType* ClassType = NormalType.Get()->As<FClassType>();
	if (ClassType == nullptr || !ClassType->Definition.ClassName.IsEmpty())
	{
		// TODO: the instance of a parametric class, which is a class of its own to the legacy compiler
		return TQueryHandle<FDefinition>();
	}
	return ClassType->Definition.Declaration.IsNullOrEmpty() ? FindLookupDefinition(Table, ClassType->Definition.BuiltIn) : ClassType->Definition.Declaration;
}

TQueryHandle<FDefinition> GetAnalyzedAttributeClass(const FBuiltInTable& Table, const FAttributeArguments& Arguments)
{
	if (Arguments.Kind != EAttributeArgumentsKind::Analyzed || Arguments.Expression.Root == -1)
	{
		return TQueryHandle<FDefinition>();
	}
	return GetAttributeTypeClass(Table, Arguments.Expression.Nodes[Arguments.Expression.Root].ResultType);
}

// As GetAttributeType (LSA:10975-11014) of the root of the tree, which is analyzed and has no flow type: OutType is null
// of the unknown type. bNoType: of a root that is no call and no archetype, it was found to be no type. False if not
// handled.
static bool GetAttributeType(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& AttributeExpr, bool bNoType, TQueryHandle<FType>& OutType)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	OutType = TQueryHandle<FType>();
	const VerseInc::EAstNodeType RootType = Tree.Nodes[Tree.Root].GetNodeType();
	if (RootType == VerseInc::EAstNodeType::Invoke_Invocation)
	{
		// Attribute with a single string argument, example: @doc("Do the thing!")
		const int32 Callee = Tree.GetInvocation(Tree.Root).Callee;
		if (Callee != -1 && Tree.Nodes[Callee].GetNodeType() == VerseInc::EAstNodeType::Identifier_Function)
		{
			if (!Tree.GetInstantiatedTypeVariables(Callee).IsEmpty())
			{
				// TODO: the return type of a function with type variables, which is that of its signature and not of the
				// instance the call is of
				return false;
			}
			OutType = GetNormalType(Tree.Nodes[Callee].ResultType).Get()->As<FFunctionType>()->ReturnType;
			return true;
		}
		ReportGlitch(Analysis.Glitches, AttributeExpr, VerseLegacy::EDiagnostic::ErrSemantic_InvalidAttribute);
		return true;
	}
	if (RootType == VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation)
	{
		// Attribute with a class type and named fields, example: @editable{ToolTip:="Some Text", MinValue:=123}
		OutType = Tree.Nodes[Tree.Root].ResultType;
		return true;
	}

	// As GetTypePositiveType: the unknown type of an error and of what is no type, which was reported
	if (RootType == VerseInc::EAstNodeType::Error_ || bNoType)
	{
		return true;
	}
	if (RootType == VerseInc::EAstNodeType::Invoke_TupleType)
	{
		// `tuple(..)`: the type it denotes, which its node has as a type of types
		const FTypeType* TypeType = GetNormalType(Tree.Nodes[Tree.Root].ResultType).Get()->As<FTypeType>();
		if (TypeType != nullptr)
		{
			OutType = TypeType->PositiveType;
			return true;
		}
	}

	// TODO: any other expression that is a type, as `type{..}`, whose types are of the tree before its flow types are replaced
	return false;
}

// Node is a call of the name `getter`, `setter` or `remover` (LSA:11556-11570)
static bool IsAccessorAttribute(IQueryContext& Context, const VerseInc::CExpressionBase& Node)
{
	if (Node.GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
	{
		return false;
	}
	const VerseInc::CExpressionBase* Callee = static_cast<const VerseInc::CExprInvocation&>(Node).GetCallee().Get();
	if (Callee == nullptr || Callee->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		return false;
	}
	const FAttributeArgumentWords& Words = *Context.GetQueryData<FAttributeArgumentWords>();
	const uLang::CUTF8StringView Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee)._Symbol.GetText();
	return Name == Words.Getter.ToStringView() || Name == Words.Setter.ToStringView() || Name == Words.Remover.ToStringView();
}

// Node, or a node under it, is a name a parameter or a type variable of Function has
static bool NamesFunctionMember(IQueryContext& Context, const TQueryHandle<FDefinition>& Function, const VerseInc::CAstNode& Node)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
		&& !Context.Execute(FunctionMemberQuery, Function, uLang::CUTF8String(static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText())).Get()->Members.IsEmpty())
	{
		return true;
	}
	bool bNames = false;
	Node.VisitChildrenLambda([&Context, &Function, &bNames](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bNames = bNames || NamesFunctionMember(Context, Function, Child);
	});
	return bNames;
}

// As AnalyzeAttributes of one attribute (LSA:11016-11067), and GetAttributeType of it: Node, the expression of Attribute,
// into Tree, and its type. False if not handled: Tree and Glitches are then no answer.
static bool AnalyzeAttributeExpression(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& AttributeScope, const SAstNodeRef& Attribute,
	const TQueryHandle<FDefinition>& EnclosingDefinition, const VerseInc::CExpressionBase& Node, FAnalyzedExpression& Tree, TQueryHandle<FType>& OutType, FGlitchList& Glitches)
{
	const EScopeKind ScopeKind = AttributeScope.Get()->Kind;
	const bool bBodyOfFunction = ScopeKind == EScopeKind::Function && !EnclosingDefinition.Identity.IsZero() && AttributeScope.Get()->Function == EnclosingDefinition;

	// Before the version of DisallowInstanceInAttributeExpression the attribute of a member is analyzed in its class, with
	// the instance (LSA:11025-11029)
	const bool bInClass = ScopeKind == EScopeKind::Class && !VerseLegacy::VerseFN::UploadedAtFNVersion::DisallowInstanceInAttributeExpression(GetUploadedAtFNVersion(*AttributeScope.Get()));

	// From that version it is analyzed in the scope the class is in, which of the class of a parametric type is its function
	// (LSA:11034-11037)
	const bool bInParametricTypeFunction = ScopeKind == EScopeKind::Function && !bBodyOfFunction && !EnclosingDefinition.Identity.IsZero() && !IsBuiltIn(*EnclosingDefinition.Get())
		&& EnclosingDefinition.Get()->Scope.Get()->Kind == EScopeKind::Class && EnclosingDefinition.Get()->Scope.Get()->Parent == AttributeScope;
	if (ScopeKind != EScopeKind::Snippet && ScopeKind != EScopeKind::ModulePart && !bBodyOfFunction && !bInClass && !bInParametricTypeFunction)
	{
		// TODO: an attribute in the scope of a class from that version on, as `getter(..)` on a method, and one in the scope
		// of a function that is neither in the body of that function nor on a member of the class of its parametric type
		return false;
	}
	const bool bInClassOfParametricType = bInClass && AttributeScope.Get()->Parent.Get()->Kind == EScopeKind::Function;
	if ((bBodyOfFunction && NamesFunctionMember(Context, EnclosingDefinition, Node))
		|| (bInParametricTypeFunction && NamesFunctionMember(Context, AttributeScope.Get()->Function, Node))
		|| (bInClassOfParametricType && NamesFunctionMember(Context, AttributeScope.Get()->Parent.Get()->Function, Node)))
	{
		// TODO: an attribute in a body that names a parameter or a type variable of the function: the legacy compiler
		// ends with no answer on `@attr{V := P}` of a parameter P. One on a member of the class of a parametric type that
		// names a parameter of the type.
		return false;
	}

	// `getter(..)`, `setter(..)` and `remover(..)` see the scope the definition is in, with no Self (LSA:11556-11573)
	TQueryHandle<FScope> Scope = AttributeScope;
	if (IsAccessorAttribute(Context, Node) && !EnclosingDefinition.Identity.IsZero() && !IsBuiltIn(*EnclosingDefinition.Get())
		&& VerseLegacy::VerseFN::UploadedAtFNVersion::DisallowInstanceInAttributeExpression(GetUploadedAtFNVersion(*AttributeScope.Get())))
	{
		const TQueryHandle<FScope>& DefinitionScope = EnclosingDefinition.Get()->Scope;
		if (DefinitionScope.Get()->Kind == EScopeKind::Class)
		{
			if (EnclosingDefinition.Get()->Kind != EDeclarationKind::Data)
			{
				// TODO: on a method, whose attributes are analyzed where the scope is another
				return false;
			}
			Scope = DefinitionScope;
		}
	}
	const FScope& ScopeData = *Scope.Get();
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
	{
		if (!static_cast<const VerseInc::CExprInvocation&>(Node).GetCallee())
		{
			return false;
		}
	}
	else if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		if (!static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node).Context())
		{
			// TODO: a name with no context, which the checks of the attributes analyze as where a type is written
			// (AttributeValidationQueries.cpp)
			return false;
		}
	}
	else if (Node.GetNodeType() != VerseInc::EAstNodeType::MacroCall)
	{
		// TODO: a type former and a literal, which the checks of the attributes analyze as where a type is written
		// (AttributeValidationQueries.cpp), and any other expression
		return false;
	}
	const VerseInc::CExpressionBase* Name = Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall ? static_cast<const VerseInc::CExprMacroCall&>(Node).Name().Get() : nullptr;
	if (Name != nullptr && Name->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		const VerseInc::CExprIdentifierUnresolved& NameIdentifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Name);
		if (!NameIdentifier.Context() && !NameIdentifier.Qualifier() && NameIdentifier._Symbol.GetText() == Context.GetQueryData<FAttributeArgumentWords>()->ScopedMacro.ToStringView())
		{
			// `scoped{..}` is of the access levels (AccessLevelQueries.h)
			return false;
		}
	}

	Tree.Member = Attribute.Member;
	FExpressionAnalysis Analysis{Context, Project, Attribute, Scope, GetUploadedAtFNVersion(ScopeData), {}, Tree, Glitches};
	Analysis.EnclosingDefinition = EnclosingDefinition;
	Analysis.AttributeScope = Scope;
	if (bInClass)
	{
		// As _Context._Self of the members of a class. The context of the member is not the attribute's.
		FExprCtx MemberExprCtx;
		if (!GetMemberContext(Context, Project, Scope, MemberExprCtx, Analysis.Self))
		{
			return false;
		}
	}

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

	// As GetTypePositiveType of a root GetAttributeType takes as a type (LSA:11003-11010), which reports one that is none
	const VerseInc::EAstNodeType RootType = Tree.Nodes[RootNode].GetNodeType();
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && RootType != VerseInc::EAstNodeType::Error_)
	{
		// TODO: a name with a context that is no error: what it means, the checks of the attributes say
		return false;
	}
	bool bNoType = false;
	if (RootType != VerseInc::EAstNodeType::Invoke_Invocation && RootType != VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation && RootType != VerseInc::EAstNodeType::Error_)
	{
		FTypeTypes Types;
		if (!GetTypeTypes(Analysis, RootNode, Types))
		{
			return false;
		}
		bNoType = Types.Tag != ETypeTypesTag::Type;
	}

	Tree.Root = RootNode;
	return ReplaceFlowTypes(Analysis) && GetAttributeType(Analysis, Node, bNoType, OutType);
}

void AttributeArgumentsQuery(IQueryContext& Context, TOutputHandle<FAttributeArguments> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FScope> Scope, SAstNodeRef Attribute,
	TQueryHandle<FDefinition> EnclosingDefinition)
{
	const VerseInc::CExpressionBase* Node = Attribute.Get();
	check(Node != nullptr);

	FAttributeArguments Result;
	FGlitchList Glitches;
	if (AnalyzeAttributeExpression(Context, Project, Scope, Attribute, EnclosingDefinition, *Node, Result.Expression, Result.Type, Glitches))
	{
		Result.Kind = EAttributeArgumentsKind::Analyzed;
	}
	else
	{
		DiscardRoot(Result.Expression, Glitches);
		Result.Type = TQueryHandle<FType>();
	}

	// The legacy compiler's walk of the references of a program visits no attribute
	RemoveDeprecatedUses(Glitches);
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
