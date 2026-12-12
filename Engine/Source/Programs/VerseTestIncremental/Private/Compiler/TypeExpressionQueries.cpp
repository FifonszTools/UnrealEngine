// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/TypeExpressionQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

#include <cmath>
#include <limits>

// 1 - initial version
// 2 - an array type former
// 3 - a map type former
// 4 - every built-in type alias has a type
// 5 - an option type former and a call of `tuple`
// 6 - the type of a built-in type alias is its alias type
// 7 - an identifier that means a class, struct, interface, enum or type alias of the source
// 8 - function types `t->u` and `type{_(:t):u}`, `subtype(t)` and those with constraints, `generator(t)`, and the ranges `type{X:int where 0 <= X}`
// 9 - the effects of a function type are of the effect classes of the built-in table
// 10 - the function of `type{_(:t):u}` has the signature a function declaration has
// 11 - an instance of a parametric type, `c(int)`
// 12 - a use of a type variable of a `where` before its type constrains its bound. Not handled: a name of more than one definition,
//      an instance of a type parameter with constraints, and an argument that has `void` in it.
// 13 - a use of a definition whose type depends on the one being analyzed is of the unknown type; no walk of the source before a use
// 14 - the class of an instance of a parametric type has its name, as GetFunctionBodyMacroName
// 15 - names are looked up from the scope the expression is written in, and the version is of that scope's package
// 16 - a name used in a package with a compat constraint root is not handled
// 17 - a name in a function's signature is looked up from the function's scope, which has its parameters and type variables
// 18 - a name used in a scope that a `using` that is not handled adds to is not handled, and so is a call of a word of the
//      castable family where the name is not looked up
// 19 - an identifier with a qualifier or a context is what LookupIdentifier says; outputs the definition an identifier means
// 20 - an enumerator is no type; in a super type of a class no name closes a ring of types, also in a signature written there
// 21 - of a member of a class: from the class's scope, in the class of a parametric type with the function's type variables;
//      a name in it closes no ring of types
// 22 - TypeExpressionQuery does not handle an expression of a member of a class; a method as the callee of a call is not
//      handled, and its signature is not asked for
static constexpr uint32 GTypeExpressionQueryVersion = 22;

struct FTypeExpressionWords
{
	// The callee of a tuple type
	uLang::CUTF8String TupleCall;
};
NESS_REFLECT_STRUCT(, FTypeExpressionWords, void, TupleCall);

// From the reserved symbols of the legacy compiler
static FTypeExpressionWords MakeTypeExpressionWords()
{
	FTypeExpressionWords Words;
	Words.TupleCall = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Tuple));

	return Words;
}

struct FTypeFormerWords
{
	// The callees of the types of types
	uLang::CUTF8String SubtypeCall;
	uLang::CUTF8String CastableSubtypeCall;
	uLang::CUTF8String ConcreteSubtypeCall;
	uLang::CUTF8String CastableConcreteSubtypeCall;

	// The callee of a generator type
	uLang::CUTF8String GeneratorCall;

	// The name of the type macro
	uLang::CUTF8String TypeMacro;

	// The name of the function of `type{_(:int):int}`
	uLang::CUTF8String Underscore;
};
NESS_REFLECT_STRUCT(, FTypeFormerWords, void, SubtypeCall, CastableSubtypeCall, ConcreteSubtypeCall, CastableConcreteSubtypeCall, GeneratorCall, TypeMacro, Underscore);

// From the reserved symbols of the legacy compiler
static FTypeFormerWords MakeTypeFormerWords()
{
	using VerseLegacy::EReservedSymbol;
	using VerseLegacy::GetReservedSymbol;

	FTypeFormerWords Words;
	Words.SubtypeCall = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Subtype));
	Words.CastableSubtypeCall = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::CastableSubtype));
	Words.ConcreteSubtypeCall = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::ConcreteSubtype));
	Words.CastableConcreteSubtypeCall = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::CastableConcreteSubtype));
	Words.GeneratorCall = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Generator));
	Words.TypeMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Type));
	Words.Underscore = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Underscore));

	return Words;
}

void AddTypeExpressionAnalysis(FQueryRegistration& Registration)
{
	Registration.AddVersion(GTypeExpressionQueryVersion)
		.AddData(MakeTypeExpressionWords())
		.AddData(MakeTypeFormerWords());
	AddFunctionSignatureAnalysis(Registration);
	AddIdentifierLookup(Registration);
}

static void RegisterTypeExpressionQueries(IQuerySession& Session)
{
	AddTypeExpressionAnalysis(Session.RegisterQuery(&TypeExpressionQuery, "TypeExpressionQuery"));
}
static const FQueryRegistrar GTypeExpressionQueriesRegistrar(&RegisterTypeExpressionQueries);

FFunctionMemberState GetFunctionMemberState(FFunctionState* Function, const TQueryHandle<FDefinition>& Definition)
{
	FFunctionMemberState Result;
	for (; Function != nullptr; Function = Function->Enclosing)
	{
		for (FFunctionTypeVariable& TypeVariable : Function->TypeVariables)
		{
			if (TypeVariable.Definition == Definition)
			{
				// As CreateImplicitParamTypeVariable (LSA:8877), and AnalyzeParam for an explicit type parameter (LSA:9389-9410)
				Result.bAnalyzed = true;
				Result.Kind = EDefinitionKind::TypeVariable;
				Result.TypeVariable = &TypeVariable;
				return Result;
			}
		}
		if (Function->DataParams.Contains(Definition))
		{
			// The data definition CreateExplicitParamDataDefinition made (LSA:9092), with the type AnalyzeParam gave it
			Result.bAnalyzed = true;
			return Result;
		}
	}

	return Result;
}

FFunctionState* FindInnerState(FFunctionState* Enclosing, const TQueryHandle<FDefinition>& Definition)
{
	if (Enclosing != nullptr)
	{
		for (const TUniquePtr<FFunctionState>& Inner : Enclosing->Inner)
		{
			if (Inner->Function == Definition)
			{
				return Inner.Get();
			}
		}
	}

	return nullptr;
}

FFunctionTypeVariable* FindUnknownBound(FFunctionState* Function, const TQueryHandle<FType>& Type)
{
	for (; Function != nullptr; Function = Function->Enclosing)
	{
		for (FFunctionTypeVariable& TypeVariable : Function->TypeVariables)
		{
			if (!TypeVariable.NegativeType.Identity.IsZero() && TQueryHandle<FType>(TypeVariable.Variable) == Type)
			{
				return &TypeVariable;
			}
		}
	}

	return nullptr;
}

const FTypeType* AsTypeType(FFunctionState* Function, const TQueryHandle<FType>& Type)
{
	return FindUnknownBound(Function, Type) != nullptr ? nullptr : GetNormalType(Type).Get()->As<FTypeType>();
}

// Asking for the type of such a Target would wait for the running query's own output. The legacy compiler finds the type task of
// Target in progress (the TypeAlias case of AnalyzeIdentifier, Instantiate) at the one use that closes a ring; here every use of
// one member of a ring in another says so.
FTypeExpressionScope FTypeExpressionScope::MakeFunctionScope(FFunctionState& InFunction) const
{
	FTypeExpressionScope FunctionScope = *this;
	FunctionScope.Scope = InFunction.Scope;
	FunctionScope.Function = &InFunction;
	return FunctionScope;
}

bool DependsOnRunningDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const TQueryHandle<FDefinition>& Target)
{
	if (Scope.bSuperType)
	{
		// No query reads the super types of a class to know a type. The legacy compiler runs the super types task of a class
		// at a use of the class (LSA:13671), and makes an error of a type alias in a super type whose own task is then in
		// progress. Whether it is depends on which of the two it comes to first. With everything known the alias has its type.
		return false;
	}

	// The scope the member the expression is in is written in: around the functions whose signature the expression is in
	TQueryHandle<FScope> MemberScope = Scope.Scope;
	while (MemberScope.Get()->Kind == EScopeKind::Function)
	{
		MemberScope = MemberScope.Get()->Parent;
	}
	if (MemberScope.Get()->Kind == EScopeKind::Class)
	{
		// A member of a class: no query reads its type or signature to know another type, so it closes no ring
		return false;
	}

	// The definition the expression is in: a top-level member of a snippet, or a member of the body of a `module{..}`
	const TQueryHandle<FDefinition> Running = Context.Execute(DefinitionQuery, GetScopeMember(*MemberScope.Get(), Scope.Root), TLazyQueryHandle<FScope>(MemberScope), EDefinitionSite::Member);
	if (!HasTypeDependencies(Target.Get()->Kind) || !HasTypeDependencies(Running.Get()->Kind))
	{
		// Nothing more is read of Target, or nothing reads the type of the running definition
		return false;
	}

	const FTypeDependencies& Dependencies = *Context.Execute(TypeDependenciesQuery, Project, Running).Get();
	checkf(Dependencies.References.Contains(Target), TEXT("A type expression of %hs uses %hs, which ProjectTypeDependenciesQuery did not find."),
		Running.Get()->Name.AsCString(), Target.Get()->Name.AsCString());
	return Dependencies.Ring.Contains(Target);
}

// As a CExprError of the legacy compiler: its type is the unknown type, and so are the types it denotes (GetTypeTypes)
static void SetUnknownType(IQueryContext& Context, FTypeExpression& Result)
{
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	Result.PositiveType = Result.NegativeType;
	Result.Definition = TQueryHandle<FDefinition>();
}

// As the TypeAlias case of AnalyzeIdentifier and MaybeFunctionTypes of the legacy compiler
static void AnalyzeTypeIdentifier(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier, FTypeExpression& Result)
{
	const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope.Scope, Identifier);
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		// TODO: a qualifier or a context that is not handled, and a name used where the lookup from the scope is not handled
		// (LookupIdentifier)
		return;
	}

	// TODO: attributes on the identifier are an error (MaybeAppendAttributesNotAllowedError).

	const FResolvedIdentifier& Resolved = Lookup.Resolved;
	if (Resolved.Kind != EResolvedKind::Definition)
	{
		// TODO: nothing: ErrSemantic_ExpectedType (GetFunctionTypes, AppendExpectedTypeGlitch). More than one definition, as a
		// parameter or type variable whose name a scope around its function has too: ErrSemantic_AmbiguousIdentifier,
		// "could be one of many types", and the unknown type. None of them accessible: ErrSemantic_Inaccessible, and the
		// unknown type (LSA:14919-14929).
		return;
	}
	Result.Definition = Resolved.Definition;

	const FDefinition& Definition = *Resolved.Definition.Get();
	if (IsFunctionMember(Definition))
	{
		// A definition of a function whose signature the expression is in: what it is, the analysis of that signature knows
		FFunctionTypeVariable* TypeVariable = GetFunctionMemberState(Scope.Function, Resolved.Definition).TypeVariable;
		if (TypeVariable == nullptr)
		{
			// TODO: a parameter whose type is analyzed is data and no type (ErrSemantic_ExpectedType). One whose type is not
			// analyzed yet is data with no type, an explicit type parameter too: a use in its own type or in that of a parameter
			// before it is ErrSemantic_Unimplemented, "Can't access a data definition's value from a preceding expression"
			// (LSA:13954). Either is the unknown type.
			return;
		}

		if (!TypeVariable->NegativeType.Identity.IsZero())
		{
			// As MaybeFunctionTypes: the variable's type, `type(t, t)`, is constrained to `type`. While the bound of `t` is not known
			// that constrains the bound to `type(false, any)` (the Type case of MatchImpl), which flows into the negative bound
			// (MergeNegativeChild).
			const TQueryHandle<FType> FalseType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
			const TQueryHandle<FType> AnyType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
			const TQueryHandle<FType> TypeType = Context.Execute(TypeTypeQuery, FalseType, AnyType, Verse::ETypeConstraintFlags::None);
			const TQueryHandle<FType> NegativeType = MeetImpl(Context, Scope.Function, TypeVariable->NegativeType, TypeType);
			if (NegativeType.Identity.IsZero())
			{
				// TODO: the cases MeetImpl does not have
				return;
			}
			TypeVariable->NegativeType = NegativeType;
		}

		// As CExprIdentifierTypeVariable::GetResultType: the type type of the variable alone
		Result.Kind = ETypeExpressionKind::IsType;
		Result.NegativeType = TypeVariable->Variable;
		Result.PositiveType = TypeVariable->Variable;
		return;
	}

	if (IsSourceMember(Definition))
	{
		if (DependsOnRunningDefinition(Context, Project, Scope, Resolved.Definition))
		{
			// As !TypeAlias->IsInitialized() in the TypeAlias case of AnalyzeIdentifier: the identifier is an error
			// TODO: ErrSemantic_Unimplemented, "The type of type alias `a` depends on itself."
			SetUnknownType(Context, Result);
			return;
		}

		if (DefinesNoType(Definition.Kind))
		{
			// TODO: ErrSemantic_ExpectedType (GetFunctionTypes)
			return;
		}

		// As the Class, Enumeration and TypeAlias cases of AnalyzeIdentifier: the type type of the definition
		const FDeclaredType& Declared = *Context.Execute(DeclaredTypeQuery, Project, Resolved.Definition).Get();
		if (Declared.Kind != ETypeExpressionKind::IsType)
		{
			// TODO: a union or type variable, and a type definition that is not handled
			return;
		}

		// TODO: an attribute class where no attribute is expected (ErrSemantic_IncorrectUseOfAttributeType)
		Result.Kind = ETypeExpressionKind::IsType;
		Result.NegativeType = Declared.NegativeType;
		Result.PositiveType = Declared.PositiveType;
		return;
	}
	if (!IsBuiltIn(Definition))
	{
		// TODO: a module: ErrSemantic_ExpectedType (GetFunctionTypes, AppendExpectedTypeGlitch)
		return;
	}

	const FBuiltInDefinition& BuiltIn = *Definition.BuiltIn.Get();
	if (BuiltIn.Kind != EDefinitionKind::TypeAlias)
	{
		// TODO: a built-in class. Each is an attribute class: a type (CClass::GetTypeType), but not of data or of an element (ValidateNonAttributeType)
		return;
	}
	// A built-in alias has one type for both (CTypeAlias::InitType in CreateGlobalTypeAlias).
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = BuiltIn.AliasType;
	Result.PositiveType = BuiltIn.AliasType;
}

static void AnalyzeArrayTypeFormer(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprArrayTypeFormer& Former, FTypeExpression& Result)
{
	FTypeExpression Element;
	AnalyzeTypeExpression(Context, Project, Scope, *Former.GetInnerTypeAst(), Element);
	if (Element.Kind != ETypeExpressionKind::IsType)
	{
		// TODO: not handled, or not a type: ErrSemantic_ExpectedType (GetTypeTypes)
		return;
	}

	// TODO: an attribute class is not a type of element (ValidateNonAttributeType)
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(ArrayTypeQuery, Element.NegativeType);
	Result.PositiveType = Context.Execute(ArrayTypeQuery, Element.PositiveType);
}

const VerseInc::CExpressionBase* GetMapKeyType(const VerseInc::CExprMapTypeFormer& Former)
{
	if (Former.KeyTypeAsts().Num() != 1)
	{
		// TODO: ErrSemantic_IncompatibleArgument, "Map type constructor expects exactly one key type argument"
		return nullptr;
	}
	return &*Former.KeyTypeAsts()[0];
}

static void AnalyzeMapTypeFormer(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprMapTypeFormer& Former, FTypeExpression& Result)
{
	const VerseInc::CExpressionBase* KeyType = GetMapKeyType(Former);
	if (KeyType == nullptr)
	{
		return;
	}

	FTypeExpression Key;
	AnalyzeTypeExpression(Context, Project, Scope, *KeyType, Key);

	FTypeExpression Value;
	AnalyzeTypeExpression(Context, Project, Scope, *Former.ValueTypeAst(), Value);

	if (Key.Kind != ETypeExpressionKind::IsType || Value.Kind != ETypeExpressionKind::IsType)
	{
		// TODO: not handled, or not a type: ErrSemantic_ExpectedType (GetTypeTypes)
		return;
	}

	// TODO: an attribute class is not a type of key or value (ValidateNonAttributeType)
	// TODO: a key that is not comparable is an error (ValidateMapKeyType)
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(MapTypeQuery, Key.NegativeType, Value.NegativeType, false);
	Result.PositiveType = Context.Execute(MapTypeQuery, Key.PositiveType, Value.PositiveType, false);
}

static void AnalyzeOptionTypeFormer(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprOptionTypeFormer& Former, FTypeExpression& Result)
{
	FTypeExpression Value;
	AnalyzeTypeExpression(Context, Project, Scope, *Former.GetInnerTypeAst(), Value);
	if (Value.Kind != ETypeExpressionKind::IsType)
	{
		// TODO: not handled, or not a type: ErrSemantic_NamedOrOptNonType for a `?named` argument, else ErrSemantic_ExpectedType (MaybeFunctionTypes)
		return;
	}

	// TODO: an attribute class is not a type of value (ValidateNonAttributeType)
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(OptionTypeQuery, Value.NegativeType);
	Result.PositiveType = Context.Execute(OptionTypeQuery, Value.PositiveType);
}

static void AnalyzeTupleType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation, FTypeExpression& Result)
{
	// TODO: square brackets are an error, and the type is made anyway (ErrSemantic_IncompatibleFailure)

	// One element, or a tuple of them
	TArray<const VerseInc::CExpressionBase*> ElementNodes;
	const VerseInc::CExpressionBase& Argument = *Invocation.GetArgument();
	if (Argument.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Argument).GetSubExprs())
		{
			ElementNodes.Add(SubExpr.Get());
		}
	}
	else
	{
		ElementNodes.Add(&Argument);
	}

	FTypeList NegativeTypes;
	FTypeList PositiveTypes;
	for (const VerseInc::CExpressionBase* ElementNode : ElementNodes)
	{
		FTypeExpression Element;
		AnalyzeTypeExpression(Context, Project, Scope, *ElementNode, Element);
		if (Element.Kind != ETypeExpressionKind::IsType)
		{
			// TODO: not handled, or not a type: ErrSemantic_ExpectedType (GetTypeTypes)
			return;
		}

		NegativeTypes.Types.Add(Element.NegativeType);
		PositiveTypes.Types.Add(Element.PositiveType);
	}

	// TODO: an attribute class is not a type of element (ValidateNonAttributeType)
	Result.Kind = ETypeExpressionKind::IsType;
	const int32 NumElements = PositiveTypes.Types.Num();
	Result.NegativeType = Context.Execute(TupleTypeQuery, MoveTemp(NegativeTypes), NumElements);
	Result.PositiveType = Context.Execute(TupleTypeQuery, MoveTemp(PositiveTypes), NumElements);
}

bool IsAttributeHack(const VerseInc::SAttribute& Attribute, const uLang::CUTF8String& ClassName)
{
	const VerseInc::CExpressionBase* Expression = Attribute._Expression.Get();
	if (Expression->GetNodeType() == VerseInc::EAstNodeType::MacroCall)
	{
		Expression = static_cast<const VerseInc::CExprMacroCall&>(*Expression).Name().Get();
	}

	return VerseInc::IsPlainIdentifier(*Expression, ClassName);
}

bool GetEffectsFromAttributes(const FScope& Scope, const VerseInc::CExpressionBase& Attributed, const FBuiltInTable& Table, const FEffectSet& DefaultEffects, FEffectSet& OutEffects)
{
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::DecidesEffectNoLongerImpliesComputes(GetUploadedAtFNVersion(Scope)))
	{
		// TODO: a package uploaded before 31.00, where `decides` sets what `computes` does too (_EffectDescriptorTable_Pre3100)
		return false;
	}

	// As FindAllAttributeIdentifiersHack: the first effect class each attribute is the name of
	// TODO: ErrSemantic_InvalidEffectDeclaration, "Redundant effect attribute", for an effect that is there twice. The set is made anyway.
	TArray<TQueryHandle<FBuiltInDefinition>> EffectClasses;
	for (const VerseInc::SAttribute& Attribute : Attributed._Attributes)
	{
		for (const FEffectDescriptor& Descriptor : Table.EffectDescriptorTable)
		{
			if (IsAttributeHack(Attribute, Descriptor.Class.Get()->Name))
			{
				EffectClasses.Add(Descriptor.Class);
				break;
			}
		}
	}

	const TOptional<FEffectSet> Effects = ConvertEffectClassesToEffectSet(Table, EffectClasses, DefaultEffects);
	if (!Effects.IsSet())
	{
		// TODO: ErrSemantic_InvalidEffectDeclaration, "cannot be combined with", and the set that is made anyway (SConvertEffectClassesToEffectSetError::ResultSet)
		return false;
	}
	OutEffects = Effects.GetValue();

	return true;
}

// As AnalyzeArrow of the legacy compiler
static void AnalyzeArrow(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprArrow& Arrow, FTypeExpression& Result)
{
	FTypeExpression Domain;
	AnalyzeTypeExpression(Context, Project, Scope, *Arrow.Domain(), Domain);

	FTypeExpression Range;
	AnalyzeTypeExpression(Context, Project, Scope, *Arrow.Range(), Range);

	if (Domain.Kind != ETypeExpressionKind::IsType || Range.Kind != ETypeExpressionKind::IsType)
	{
		// TODO: not handled, or not a type: ErrSemantic_ExpectedType (GetTypeTypes)
		return;
	}

	// TODO: an attribute class is not a type of domain or range (ValidateNonAttributeType)
	const TQueryHandle<FBuiltInTable> Table = Context.Execute(BuiltInTableQuery);
	const FEffectSet Effects = Table.Get()->EffectSets.FunctionDefault;
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(FunctionTypeQuery, Domain.PositiveType, Range.NegativeType, Effects, FTypeVariableList(), false, false);
	Result.PositiveType = Context.Execute(FunctionTypeQuery, Domain.NegativeType, Range.PositiveType, Effects, FTypeVariableList(), false, false);
}

void AddParamNames(const VerseInc::CExpressionBase& Param, TArray<uLang::CUTF8String>& Names)
{
	if (Param.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Param).GetSubExprs())
		{
			AddParamNames(*SubExpr, Names);
		}
	}
	else if (Param.GetNodeType() == VerseInc::EAstNodeType::Definition)
	{
		const VerseInc::CExpressionBase* Element = static_cast<const VerseInc::CExprDefinition&>(Param).Element().Get();
		if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			Element = static_cast<const VerseInc::CExprInvocation&>(*Element).GetCallee().Get();
		}
		if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			Names.Add(uLang::CUTF8String(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element)._Symbol.GetText()));
		}
	}
}

bool DefinesInInnerType(const VerseInc::CAstNode& Node, const uLang::CUTF8String& TypeMacro, const TArray<uLang::CUTF8String>& Names)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall && VerseInc::IsPlainIdentifier(*static_cast<const VerseInc::CExprMacroCall&>(Node).Name(), TypeMacro))
	{
		for (const VerseInc::CExprMacroCall::CClause& Clause : static_cast<const VerseInc::CExprMacroCall&>(Node).Clauses())
		{
			for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : Clause.Exprs())
			{
				// The definition, or the one a `where` is of
				const VerseInc::CExpressionBase* Definition = Expr.Get();
				if (Definition->GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
				{
					Definition = static_cast<const VerseInc::CExprWhere&>(*Definition).Lhs().Get();
				}

				TArray<uLang::CUTF8String> DefinedNames;
				if (Definition != nullptr)
				{
					AddParamNames(*Definition, DefinedNames);
				}
				for (const uLang::CUTF8String& DefinedName : DefinedNames)
				{
					if (Names.Contains(DefinedName))
					{
						return true;
					}
				}
			}
		}
	}

	bool bDefines = false;
	Node.VisitChildrenLambda([&bDefines, &TypeMacro, &Names](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bDefines = bDefines || DefinesInInnerType(Child, TypeMacro, Names);
	});

	return bDefines;
}

bool IsFunctionTypeDefinition(IQueryContext& Context, const VerseInc::CExprDefinition& Definition)
{
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	if (Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
	{
		// TODO: a definition that is no function is ErrSemantic_Unsupported, "type does not yet support subexpressions other than
		// function declarations and 'where' clauses." (AnalyzeMacroCall_Type); `var F()` is ErrSemantic_Unimplemented
		return false;
	}

	const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(*Element);
	const VerseInc::CExpressionBase* Callee = Invocation.GetCallee().Get();
	const FTypeFormerWords* Words = Context.GetQueryData<FTypeFormerWords>();
	if (Callee == nullptr || !VerseInc::IsPlainIdentifier(*Callee, Words->Underscore) || Callee->HasAttributes() || Definition.HasAttributes()
		|| Invocation._CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets)
	{
		// TODO: a function with a name, which is a definition of the scope of the `type` (CreateFunction, RequireUnambiguousDefinition),
		// an extension method, attributes on the name or the definition, and ErrSemantic_SquareBracketFuncDefsDisallowed
		return false;
	}
	if (!Definition.ValueDomain() || Definition.Value())
	{
		// TODO: a body is ErrSemantic_Unsupported, "`type` does not yet support function definitions with a body".
		// With no return type it is a parametric type, which returns a flow type.
		return false;
	}
	return true;
}

// The function with no body of `type{_(:int)<transacts>:int}`
static void AnalyzeFunctionType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition, FTypeExpression& Result)
{
	if (!IsFunctionTypeDefinition(Context, Definition))
	{
		return;
	}

	FFunctionSignature Signature;
	AnalyzeFunctionSignature(Context, Project, Scope, Definition, TQueryHandle<FDefinition>(), Signature);
	if (Signature.Kind != EFunctionSignatureKind::HasSignature)
	{
		// Not handled: the TODOs are in AnalyzeFunctionSignature
		return;
	}

	// The function's _NegativeType and the type of its signature
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Signature.NegativeType;
	Result.PositiveType = Signature.PositiveType;
}

// One comparison of a `where` as `Name <op> <number>`, as AnalyzeWhereRhsExpressions and AnalyzeAndExtractWhereBound of the legacy compiler.
// The number is the literal and whether it is negated. False if not handled.
static bool GetWhereBound(const VerseInc::CExpressionBase& Clause, const uLang::CUTF8String& Name, VerseInc::CExprComparison::EOp& OutComparator, const VerseInc::CExprNumber*& OutNumber, bool& bOutNegative)
{
	if (Clause.GetNodeType() != VerseInc::EAstNodeType::Invoke_Comparison)
	{
		// TODO: ErrSemantic_Unimplemented, "A clause in the right hand side of the `where` is not a comparison"
		return false;
	}

	const VerseInc::CExprComparison& Comparison = static_cast<const VerseInc::CExprComparison&>(Clause);
	check(Comparison.GetArgument()->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple);
	const uLang::TArray<uLang::TSRef<VerseInc::CExpressionBase>>& Operands = static_cast<const VerseInc::CExprMakeTuple&>(*Comparison.GetArgument()).GetSubExprs();
	check(Operands.Num() == 2);

	// With the name on the left
	const VerseInc::CExpressionBase* Identifier = Operands[0].Get();
	const VerseInc::CExpressionBase* Immediate = Operands[1].Get();
	OutComparator = Comparison.Op();
	if (Identifier->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		OutComparator = VerseLegacy::Verse::Vst::BinaryCompareOpFlip(OutComparator);
		Swap(Identifier, Immediate);
	}
	if (!VerseInc::IsPlainIdentifier(*Identifier, Name))
	{
		// TODO: `Inf` as a bound of a float (_InfDefinition). Any other name is ErrSemantic_Unimplemented,
		// "Right hand side of 'where' refers to a definition that is not the one on the left side."
		return false;
	}

	// A `-` on a number literal folds into it (AnalyzeUnaryArithmetic)
	bOutNegative = false;
	while (Immediate->GetNodeType() == VerseInc::EAstNodeType::Invoke_UnaryArithmetic)
	{
		bOutNegative = !bOutNegative;
		Immediate = static_cast<const VerseInc::CExprUnaryArithmetic&>(*Immediate).Operand().Get();
	}
	if (Immediate->GetNodeType() != VerseInc::EAstNodeType::Literal_Number)
	{
		// TODO: `Inf`, and ErrSemantic_Unimplemented, "Clause had non-literal, non-`Inf` number as part of a sub-expression"
		return false;
	}
	OutNumber = static_cast<const VerseInc::CExprNumber*>(Immediate);

	return true;
}

PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
// The range of ints the comparisons of a `where` leave, as the int case of AnalyzeWhere of the legacy compiler. False if not handled.
static bool AnalyzeIntRange(IQueryContext& Context, const VerseInc::CExprWhere& Where, const uLang::CUTF8String& Name, TQueryHandle<FType>& OutType)
{
	using EComparator = VerseInc::CExprComparison::EOp;

	FIntBound Min;
	FIntBound Max;
	for (const uLang::TSPtr<VerseInc::CExpressionBase>& Clause : Where.Rhs())
	{
		EComparator Comparator;
		const VerseInc::CExprNumber* Number = nullptr;
		bool bNegative = false;
		if (!GetWhereBound(*Clause, Name, Comparator, Number, bNegative))
		{
			return false;
		}

		// As AnalyzeNumberLiteral: the negative side has one more
		// TODO: WarnSemantic_DeprecatedOctalLiteral
		const uint64 MaxMagnitude = static_cast<uint64>(MAX_int64) + (bNegative ? 1 : 0);
		if (Number->_bIsFloat || Number->_bOverflowed || Number->_Magnitude > MaxMagnitude)
		{
			// TODO: ErrSemantic_Unimplemented, "Right side of 'where' is comparing an int to a floating point literal",
			// and ErrSemantic_IntegerLiteralOutOfRange
			return false;
		}

		int64 Bound = static_cast<int64>(bNegative ? ~Number->_Magnitude + 1 : Number->_Magnitude);
		switch (Comparator)
		{
		case EComparator::lt:
			if (Bound == MIN_int64)
			{
				// TODO: ErrSemantic_Unimplemented, "it's not possible for an int to be strictly less than the minimum int64"
				return false;
			}
			--Bound;
			[[fallthrough]];
		case EComparator::lteq:
			if (!Max.bFinite || Bound < Max.Value)
			{
				Max = FIntBound{true, Bound};
			}
			break;
		case EComparator::gt:
			if (Bound == MAX_int64)
			{
				// TODO: ErrSemantic_Unimplemented, "it's not possible for an int to be strictly greater than the maximum int64"
				return false;
			}
			++Bound;
			[[fallthrough]];
		case EComparator::gteq:
			if (!Min.bFinite || Bound > Min.Value)
			{
				Min = FIntBound{true, Bound};
			}
			break;
		default:
			// TODO: ErrSemantic_Unimplemented, "A comparison in the rhs is not one of <, <=, >, >=."
			return false;
		}
	}

	OutType = Context.Execute(IntTypeQuery, Min, Max);
	return true;
}

// As AnalyzeIntRange, for the float case
static bool AnalyzeFloatRange(IQueryContext& Context, const VerseInc::CExprWhere& Where, const uLang::CUTF8String& Name, TQueryHandle<FType>& OutType)
{
	using EComparator = VerseInc::CExprComparison::EOp;

	double Min = -std::numeric_limits<double>::infinity();
	double Max = std::numeric_limits<double>::infinity();
	for (const uLang::TSPtr<VerseInc::CExpressionBase>& Clause : Where.Rhs())
	{
		EComparator Comparator;
		const VerseInc::CExprNumber* Number = nullptr;
		bool bNegative = false;
		if (!GetWhereBound(*Clause, Name, Comparator, Number, bNegative))
		{
			return false;
		}
		if (!Number->_bIsFloat || Number->_FloatFormat != VerseInc::CExprNumber::EFloatFormat::F64 || Number->_bFloatOutOfRange)
		{
			// TODO: ErrSemantic_Unimplemented, "Right side of 'where' is comparing an float to an integer literal",
			// and the errors of a float literal (AnalyzeNumberLiteral)
			return false;
		}

		// A literal is finite: the bounds that are an infinity come with `Inf`.
		// The zero is the one away from the side the bound moves to, as zeros are not told apart.
		double Bound = bNegative ? -Number->_FloatValue : Number->_FloatValue;
		switch (Comparator)
		{
		case EComparator::lt:
			Bound = std::nexttoward(Bound != 0.0 ? Bound : -0.0, -std::numeric_limits<double>::infinity());
			[[fallthrough]];
		case EComparator::lteq:
			Max = Max <= Bound ? Max : Bound;
			break;
		case EComparator::gt:
			Bound = std::nexttoward(Bound != 0.0 ? Bound : 0.0, std::numeric_limits<double>::infinity());
			[[fallthrough]];
		case EComparator::gteq:
			Min = Min >= Bound ? Min : Bound;
			break;
		default:
			// TODO: ErrSemantic_Unimplemented, "A comparison in the rhs is not one of <, <=, >, >=."
			return false;
		}
	}

	OutType = Context.Execute(FloatTypeQuery, GetFloatTypeBound(Min), GetFloatTypeBound(Max));
	return true;
}

PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

const VerseInc::CExprDefinition* GetWhereDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprWhere& Where)
{
	const VerseInc::CExpressionBase* Lhs = Where.Lhs().Get();
	if (Lhs == nullptr || Lhs->GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		// TODO: ErrSemantic_Unimplemented, "The left hand side of the `where` should be a data definition"
		return nullptr;
	}

	const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*Lhs);
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	if (Element == nullptr || Element->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Element->HasAttributes()
		|| Definition.HasAttributes() || !Definition.ValueDomain() || Definition.Value())
	{
		// TODO: a definition that is not `Name:t`: what AnalyzeDefinition makes of it, a data definition of the scope of the `type`, or the error above
		return nullptr;
	}

	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element);
	if (Identifier.Context() || Identifier.Qualifier())
	{
		// TODO: a qualified name (AnalyzeDefinitionQualifier) and an extension field
		return nullptr;
	}

	const uLang::CUTF8String Name(Identifier._Symbol.GetText());
	if (!FoundNothing(LookupName(Context, Scope.Scope, Name)))
	{
		// TODO: the name is of another definition too: what RequireUnambiguousDefinition reports, and which one a comparison means
		return nullptr;
	}

	TArray<uLang::CUTF8String> DefinedNames;
	DefinedNames.Add(Name);
	if (DefinesInInnerType(*Definition.ValueDomain(), Context.GetQueryData<FTypeFormerWords>()->TypeMacro, DefinedNames))
	{
		// TODO: a `type{..}` in the value domain that defines the name too (RequireUnambiguousDefinition)
		return nullptr;
	}
	return &Definition;
}

// As AnalyzeWhere of the legacy compiler, for the range of `type{X:int where 0 <= X, X < 256}`
static void AnalyzeWhere(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprWhere& Where, FTypeExpression& Result)
{
	const VerseInc::CExprDefinition* DefinitionOrNull = GetWhereDefinition(Context, Project, Scope, Where);
	if (DefinitionOrNull == nullptr)
	{
		return;
	}
	const VerseInc::CExprDefinition& Definition = *DefinitionOrNull;
	const uLang::CUTF8String Name(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Definition.Element())._Symbol.GetText());

	FTypeExpression ValueDomain;
	AnalyzeTypeExpression(Context, Project, Scope, *Definition.ValueDomain(), ValueDomain);
	if (ValueDomain.Kind != ETypeExpressionKind::IsType)
	{
		// TODO: not handled, or not a type: the unknown type (GetFunctionTypes)
		return;
	}

	// The bounds start from no bound, not from those of the definition's type
	const ETypeKind LhsKind = FindUnknownBound(Scope.Function, ValueDomain.PositiveType) != nullptr ? ETypeKind::Variable : GetNormalType(ValueDomain.PositiveType).Get()->Kind;
	TQueryHandle<FType> Type;
	if (LhsKind != ETypeKind::Int && LhsKind != ETypeKind::Float)
	{
		// TODO: ErrSemantic_Unimplemented, "The 'where' operator is only supported in function parameter definitions, or as a range-like condition on numerics"
		return;
	}
	if (LhsKind == ETypeKind::Int ? !AnalyzeIntRange(Context, Where, Name, Type) : !AnalyzeFloatRange(Context, Where, Name, Type))
	{
		return;
	}

	// One type for both (AnalyzeMacroCall_Type)
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Type;
	Result.PositiveType = Type;
}

const VerseInc::CExpressionBase* GetTypeMacroValue(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall)
{
	if (!VerseInc::IsPlainIdentifier(*MacroCall.Name(), Context.GetQueryData<FTypeFormerWords>()->TypeMacro) || MacroCall.Name()->HasAttributes())
	{
		// TODO: a macro whose name is a type, `c{..}`, and every other macro (AnalyzeMacroCall).
		// Attributes on `type` are an error (MaybeAppendAttributesNotAllowedError).
		return nullptr;
	}

	if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		return nullptr;
	}
	const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[0];
	if (Clause.Exprs().Num() != 1)
	{
		// TODO: ErrSemantic_MalformedMacro, "`type` clause must contain a single expression."
		return nullptr;
	}
	return Clause.Exprs()[0].Get();
}

// As AnalyzeMacroCall_Type of the legacy compiler: `type{..}`
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static void AnalyzeTypeMacro(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprMacroCall& MacroCall, FTypeExpression& Result)
{
	const VerseInc::CExpressionBase* AbstractValueOrNull = GetTypeMacroValue(Context, MacroCall);
	if (AbstractValueOrNull == nullptr)
	{
		return;
	}

	const VerseInc::CExpressionBase& AbstractValue = *AbstractValueOrNull;
	switch (AbstractValue.GetNodeType())
	{
	case VerseInc::EAstNodeType::Definition:
		AnalyzeFunctionType(Context, Project, Scope, static_cast<const VerseInc::CExprDefinition&>(AbstractValue), Result);
		break;
	case VerseInc::EAstNodeType::Definition_Where:
		AnalyzeWhere(Context, Project, Scope, static_cast<const VerseInc::CExprWhere&>(AbstractValue), Result);
		break;
	default:
		// TODO: ErrSemantic_Unsupported, "type does not yet support subexpressions other than function declarations and 'where' clauses."
		break;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

// As AnalyzeSubtype of the legacy compiler: `subtype(t)` and those with constraints, as `castable_subtype(t)`
static void AnalyzeSubtype(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation, Verse::ETypeConstraintFlags ConstraintFlags, FTypeExpression& Result)
{
	// TODO: square brackets are an error, and the type is made anyway (ErrSemantic_IncompatibleFailure)

	FTypeExpression Inner;
	AnalyzeTypeExpression(Context, Project, Scope, *Invocation.GetArgument(), Inner);
	if (Inner.Kind != ETypeExpressionKind::IsType)
	{
		// TODO: not handled, or not a type: ErrSemantic_ExpectedType (GetTypeTypes)
		return;
	}

	// TODO: ErrSemantic_IncompatibleArgument for an attribute class, "expects its argument to be a class", and for an argument of a castable or
	// concrete subtype that is no class, `any` or `false` (IsValidCastableSubtypeArgument, IsValidConcreteSubtypeArgument). The type is made anyway.
	const TQueryHandle<FType> FalseType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(TypeTypeQuery, FalseType, Inner.NegativeType, ConstraintFlags);
	Result.PositiveType = Context.Execute(TypeTypeQuery, FalseType, Inner.PositiveType, ConstraintFlags);
}

// As AnalyzeGeneratorTypeFormer of the legacy compiler: `generator(t)`
static void AnalyzeGeneratorTypeFormer(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation, FTypeExpression& Result)
{
	// TODO: square brackets are an error, and the type is made anyway (ErrSemantic_IncompatibleFailure)

	const uint32 UploadedAtFNVersion = GetUploadedAtFNVersion(*Scope.Scope.Get());

	FTypeExpression Element;
	AnalyzeTypeExpression(Context, Project, Scope, *Invocation.GetArgument(), Element);
	if (Element.Kind != ETypeExpressionKind::IsType)
	{
		// TODO: not handled, or not a type: ErrSemantic_ExpectedType (GetTypeTypes)
		return;
	}

	// TODO: an attribute class is not a type of element (ValidateNonAttributeType)
	Result.Kind = ETypeExpressionKind::IsType;
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::EnableGenerators(UploadedAtFNVersion))
	{
		// An array before there were generators
		Result.NegativeType = Context.Execute(ArrayTypeQuery, Element.NegativeType);
		Result.PositiveType = Context.Execute(ArrayTypeQuery, Element.PositiveType);
	}
	else
	{
		Result.NegativeType = Context.Execute(GeneratorTypeQuery, Element.NegativeType);
		Result.PositiveType = Context.Execute(GeneratorTypeQuery, Element.PositiveType);
	}
}

// As IsBuiltIn of AnalyzeInvocation of the legacy compiler (LSA:16359-16372), for a callee that is Word: TypeFormer if no
// definition has the name, as one wins over the built-in predicate. NotHandled where the name is not looked up.
static ETypeFormerCall GetBuiltInCall(IQueryContext& Context, const FTypeExpressionScope& Scope, const uLang::CUTF8String& Word, ETypeFormerCall TypeFormer)
{
	const FIdentifierLookup Lookup = LookupName(Context, Scope.Scope, Word);
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		return ETypeFormerCall::NotHandled;
	}
	return FoundNothing(Lookup) ? TypeFormer : ETypeFormerCall::None;
}

// Whether ApplyTypeToType of the legacy compiler changes Type: it is `void`, or is made of it (AsIdentityType, SemanticTypeUtils::Transform)
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static bool HasVoidPart(FFunctionState* Function, const TQueryHandle<FType>& Type)
{
	if (FindUnknownBound(Function, Type) != nullptr)
	{
		return false;
	}

	const FType& NormalType = *GetNormalType(Type).Get();
	switch (NormalType.Kind)
	{
	case ETypeKind::Void:
		return true;
	case ETypeKind::Array:
		return HasVoidPart(Function, NormalType.As<FArrayType>()->InnerType);
	case ETypeKind::Generator:
		return HasVoidPart(Function, NormalType.As<FGeneratorType>()->InnerType);
	case ETypeKind::Map:
		return HasVoidPart(Function, NormalType.As<FMapType>()->KeyType) || HasVoidPart(Function, NormalType.As<FMapType>()->ValueType);
	case ETypeKind::Pointer:
		return HasVoidPart(Function, NormalType.As<FPointerType>()->NegativeValueType) || HasVoidPart(Function, NormalType.As<FPointerType>()->PositiveValueType);
	case ETypeKind::Reference:
		return HasVoidPart(Function, NormalType.As<FReferenceType>()->NegativeValueType) || HasVoidPart(Function, NormalType.As<FReferenceType>()->PositiveValueType);
	case ETypeKind::Option:
		return HasVoidPart(Function, NormalType.As<FOptionType>()->ValueType);
	case ETypeKind::TypeType:
		return HasVoidPart(Function, NormalType.As<FTypeType>()->NegativeType) || HasVoidPart(Function, NormalType.As<FTypeType>()->PositiveType);
	case ETypeKind::Tuple:
		for (const TQueryHandle<FType>& Element : NormalType.As<FTupleType>()->Elements)
		{
			if (HasVoidPart(Function, Element))
			{
				return true;
			}
		}
		return false;
	case ETypeKind::Function:
		return HasVoidPart(Function, NormalType.As<FFunctionType>()->ParamsType) || HasVoidPart(Function, NormalType.As<FFunctionType>()->ReturnType);
	case ETypeKind::Named:
		return HasVoidPart(Function, NormalType.As<FNamedType>()->ValueType);
	default:
		return false;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

// As SemanticTypeUtils::Instantiate for the two type variables `t` and `u` of Param, an explicit type parameter `t:type` (AnalyzeParam),
// and the constraint of Argument to the parameter's type (ConstrainTypeToType in AnalyzeInvocation). Adds what each variable is in the
// instance. False if not handled.
static bool InstantiateTypeParameter(IQueryContext& Context, const FTypeExpressionScope& Scope, const FFunctionParam& Param, const FTypeExpression& Argument, FTypeVariableSubstitutionList& Substitutions)
{
	const TQueryHandle<FTypeVariableType>& TypeVariable = Param.ImplicitParam;
	const TQueryHandle<FTypeVariableType>& NegativeTypeVariable = TypeVariable.Get()->NegativeTypeVariable;
	const FTypeType* Bound = GetNormalType(TypeVariable.Get()->NegativeType).Get()->As<FTypeType>();
	const FTypeType* NegativeBound = GetNormalType(NegativeTypeVariable.Get()->NegativeType).Get()->As<FTypeType>();
	if (Bound == nullptr || NegativeBound == nullptr || GetNormalType(Bound->NegativeType).Get()->Kind != ETypeKind::False || GetNormalType(Bound->PositiveType).Get()->Kind != ETypeKind::Any)
	{
		// TODO: a bound that is not `type`: it is what the flow types start from (FlowTypeVariableSubsitutions), with the type
		// variables it names substituted, and the argument is met and joined with it
		return false;
	}
	if (GetNormalType(Param.NegativeType).Get()->As<FTypeType>()->Constraints != Verse::ETypeConstraintFlags::None)
	{
		// TODO: the constraints of the parameter's type are checked on the argument's (MatchTypeConstraintFlags in the Type case of
		// MatchImpl), and ErrSemantic_IncompatibleArgument if it has not all of them
		return false;
	}
	if (HasVoidPart(Scope.Function, Argument.NegativeType) || HasVoidPart(Scope.Function, Argument.PositiveType))
	{
		// TODO: `void` in the argument becomes `true` before it is constrained (ApplyTypeToType in ConstrainTypeToType)
		return false;
	}

	// As FlowTypeVariableSubsitutions: each variable gets a negative and a positive flow type, and its negative bound flows into
	// them. Of each flow type its child is kept. The bound of `u` is `type(.., t)`, where the negative flow type of `t` is put for `t`.
	const TQueryHandle<FType> AnyType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
	const TQueryHandle<FType> FalseType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
	const TQueryHandle<FType> NegativeOfT = MeetImpl(Context, Scope.Function, AnyType, Bound->PositiveType);
	const TQueryHandle<FType> PositiveOfT = JoinImpl(Scope.Function, FalseType, Bound->NegativeType);
	const TQueryHandle<FType> PositiveOfU = JoinImpl(Scope.Function, FalseType, NegativeBound->NegativeType);
	if (NegativeOfT.Identity.IsZero() || PositiveOfT.Identity.IsZero() || PositiveOfU.Identity.IsZero())
	{
		// TODO: the cases MeetImpl and JoinImpl do not have
		return false;
	}
	const TQueryHandle<FType> NegativeOfU = MeetImpl(Context, Scope.Function, AnyType, NegativeOfT);

	// As Compose with ExplicitTypeVariableSubsitutions: `t` is the negative flow type of `u` and the positive one of `t`. The
	// parameter's type `type(u, u)` is then of the positive one of `u` and the negative one of `t`, and the argument constrained to
	// it flows over their flow edges: its negative type into the negative one of `u`, its positive type into the positive one of `t`.
	// A type variable with no known bound that is in the argument has been constrained as the Type case of MatchImpl does here
	// (AnalyzeTypeIdentifier).
	// An argument that is an error is of the unknown type and no type type: it is constrained to anything, and nothing flows
	// (the CUnknownType case of MatchImpl)
	const bool bErrorArgument = Argument.NegativeType == Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	FTypeVariableSubstitution Substitution;
	Substitution.TypeVariable = TypeVariable;
	Substitution.NegativeType = NegativeOfU.Identity.IsZero() || bErrorArgument ? NegativeOfU : MeetImpl(Context, Scope.Function, NegativeOfU, Argument.NegativeType);
	Substitution.PositiveType = bErrorArgument ? PositiveOfT : JoinImpl(Scope.Function, PositiveOfT, Argument.PositiveType);
	if (Substitution.NegativeType.Identity.IsZero() || Substitution.PositiveType.Identity.IsZero())
	{
		// TODO: the cases MeetImpl and JoinImpl do not have
		return false;
	}
	Substitutions.Substitutions.Add(MoveTemp(Substitution));

	// `u` is the negative flow type of `t` and the positive one of `u`, which the argument does not flow into: this is what they are
	// when the type expression has been analyzed. In the legacy compiler what is analyzed after it with the instance can flow into them.
	FTypeVariableSubstitution NegativeSubstitution;
	NegativeSubstitution.TypeVariable = NegativeTypeVariable;
	NegativeSubstitution.NegativeType = NegativeOfT;
	NegativeSubstitution.PositiveType = PositiveOfU;
	Substitutions.Substitutions.Add(MoveTemp(NegativeSubstitution));
	return true;
}

// The part of AnalyzeParametricTypeInstance that is before the arguments
FParametricTypeCall GetParametricTypeCall(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation)
{
	FParametricTypeCall Call;

	const VerseInc::CExpressionBase& Callee = *Invocation.GetCallee();
	if (Callee.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Invocation._CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets)
	{
		// TODO: a callee that is no identifier, and a call that may fail (AnalyzeInvocation)
		return Call;
	}
	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Callee);
	if (Identifier.HasAttributes())
	{
		// TODO: attributes on the callee (MaybeAppendAttributesNotAllowedError)
		return Call;
	}
	Call.bCalleeLookedUp = true;
	const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope.Scope, Identifier);
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		// TODO: a callee whose qualifier or context is not handled (LookupIdentifier), and a method (AnalyzeInvocation)
		return Call;
	}

	const FResolvedIdentifier& Resolved = Lookup.Resolved;
	if (Resolved.Kind != EResolvedKind::Definition || !IsSourceMember(*Resolved.Definition.Get()) || Resolved.Definition.Get()->Kind != EDeclarationKind::Function)
	{
		// TODO: `weak_map(k, v)`, which is a call of a built-in function, overloaded functions, a call of a parameter or type
		// variable, and what is no function (ErrSemantic_ExpectedType)
		return Call;
	}
	if (Resolved.Definition.Get()->Scope.Get()->Kind == EScopeKind::Class)
	{
		// TODO: a method as the callee, which is no type (ErrSemantic_ExpectedType), and in a signature that its own depends
		// on an error, ErrSemantic_Unimplemented, "The signature of function `M` depends on itself.": the signature of a
		// method, which no query has
		Call.bMethod = true;
		return Call;
	}
	if (DependsOnRunningDefinition(Context, Project, Scope, Resolved.Definition))
	{
		Call.bDependsOnItself = true;
		return Call;
	}

	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Resolved.Definition).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || !Signature.bParametricTypeScope)
	{
		// TODO: a function that is not handled, and one that is no type (ErrSemantic_ExpectedType)
		return Call;
	}

	// One argument, or a tuple of them
	TArray<const VerseInc::CExpressionBase*> ArgumentNodes;
	const VerseInc::CExpressionBase& Argument = *Invocation.GetArgument();
	if (Argument.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Argument).GetSubExprs())
		{
			ArgumentNodes.Add(SubExpr.Get());
		}
	}
	else
	{
		ArgumentNodes.Add(&Argument);
	}
	if (ArgumentNodes.Num() != Signature.Params.Num())
	{
		// TODO: ErrSemantic_IncompatibleArgument for the wrong number of arguments
		return Call;
	}

	Call.bParametricType = true;
	Call.Function = Resolved.Definition;
	Call.Arguments = MoveTemp(ArgumentNodes);
	return Call;
}

// As AnalyzeInvocation of the legacy compiler for a call, in type position, of a function that is a parametric type: `c(int)`
static void AnalyzeParametricTypeInstance(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation, FTypeExpression& Result)
{
	const FParametricTypeCall Call = GetParametricTypeCall(Context, Project, Scope, Invocation);
	if (Call.bDependsOnItself)
	{
		// As Instantiate with no function type: the callee is an error
		// TODO: ErrSemantic_Unimplemented, "The signature of function `c` depends on itself.", on the function's definition
		SetUnknownType(Context, Result);
		return;
	}
	if (!Call.bParametricType)
	{
		return;
	}
	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Call.Function).Get();

	FTypeVariableSubstitutionList Substitutions;
	for (int32 ParamIndex = 0; ParamIndex < Signature.Params.Num(); ++ParamIndex)
	{
		FTypeExpression ArgumentType;
		AnalyzeTypeExpression(Context, Project, Scope, *Call.Arguments[ParamIndex], ArgumentType);
		if (ArgumentType.Kind != ETypeExpressionKind::IsType)
		{
			// TODO: not handled, or not a type: ErrSemantic_IncompatibleArgument
			return;
		}
		if (!InstantiateTypeParameter(Context, Scope, Signature.Params[ParamIndex], ArgumentType, Substitutions))
		{
			return;
		}
	}

	// The type type the function returns, of its class with these for its type variables
	FTypeDefinition ClassDefinition;
	ClassDefinition.Declaration = Call.Function;
	ClassDefinition.ClassName = GetFunctionBodyMacroName(Call.Function.Get()->Name, Signature.Params);
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(ClassTypeQuery, ClassDefinition, true, Substitutions);
	Result.PositiveType = Context.Execute(ClassTypeQuery, ClassDefinition, false, Substitutions);
}

ETypeFormerCall GetTypeFormerCall(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Callee)
{
	const FTypeFormerWords* Words = Context.GetQueryData<FTypeFormerWords>();
	if (VerseInc::IsPlainIdentifier(Callee, Context.GetQueryData<FTypeExpressionWords>()->TupleCall))
	{
		return ETypeFormerCall::Tuple;
	}
	if (VerseInc::IsPlainIdentifier(Callee, Words->SubtypeCall))
	{
		return ETypeFormerCall::Subtype;
	}
	if (VerseInc::IsPlainIdentifier(Callee, Words->CastableSubtypeCall))
	{
		return GetBuiltInCall(Context, Scope, Words->CastableSubtypeCall, ETypeFormerCall::CastableSubtype);
	}
	if (VerseInc::IsPlainIdentifier(Callee, Words->ConcreteSubtypeCall))
	{
		return GetBuiltInCall(Context, Scope, Words->ConcreteSubtypeCall, ETypeFormerCall::ConcreteSubtype);
	}
	if (VerseInc::IsPlainIdentifier(Callee, Words->CastableConcreteSubtypeCall))
	{
		return GetBuiltInCall(Context, Scope, Words->CastableConcreteSubtypeCall, ETypeFormerCall::CastableConcreteSubtype);
	}
	if (VerseInc::IsPlainIdentifier(Callee, Words->GeneratorCall))
	{
		return ETypeFormerCall::Generator;
	}
	return ETypeFormerCall::None;
}

// As the type formers of AnalyzeInvocation of the legacy compiler
static void AnalyzeTypeInvocation(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation, FTypeExpression& Result)
{
	const VerseInc::CExpressionBase* Callee = Invocation.GetCallee().Get();
	if (Callee == nullptr)
	{
		return;
	}

	switch (GetTypeFormerCall(Context, Project, Scope, *Callee))
	{
	case ETypeFormerCall::Tuple:
		AnalyzeTupleType(Context, Project, Scope, Invocation, Result);
		break;
	case ETypeFormerCall::Subtype:
		AnalyzeSubtype(Context, Project, Scope, Invocation, Verse::ETypeConstraintFlags::None, Result);
		break;
	case ETypeFormerCall::CastableSubtype:
		AnalyzeSubtype(Context, Project, Scope, Invocation, Verse::ETypeConstraintFlags::Castable, Result);
		break;
	case ETypeFormerCall::ConcreteSubtype:
		AnalyzeSubtype(Context, Project, Scope, Invocation, Verse::ETypeConstraintFlags::Concrete, Result);
		break;
	case ETypeFormerCall::CastableConcreteSubtype:
		AnalyzeSubtype(Context, Project, Scope, Invocation, Verse::ETypeConstraintFlags::All, Result);
		break;
	case ETypeFormerCall::Generator:
		AnalyzeGeneratorTypeFormer(Context, Project, Scope, Invocation, Result);
		break;
	case ETypeFormerCall::None:
		AnalyzeParametricTypeInstance(Context, Project, Scope, Invocation, Result);
		break;
	case ETypeFormerCall::NotHandled:
		// TODO: a word of the castable family where no name is looked up (LookupName): the predicate, or a call of a
		// definition of the name. Waits for what the lookup does not handle there.
		break;
	}
}

PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
void AnalyzeTypeExpression(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node, FTypeExpression& Result)
{
	switch (Node.GetNodeType())
	{
	case VerseInc::EAstNodeType::Identifier_Unresolved:
		AnalyzeTypeIdentifier(Context, Project, Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node), Result);
		break;
	case VerseInc::EAstNodeType::Invoke_ArrayFormer:
		AnalyzeArrayTypeFormer(Context, Project, Scope, static_cast<const VerseInc::CExprArrayTypeFormer&>(Node), Result);
		break;
	case VerseInc::EAstNodeType::Invoke_MapFormer:
		AnalyzeMapTypeFormer(Context, Project, Scope, static_cast<const VerseInc::CExprMapTypeFormer&>(Node), Result);
		break;
	case VerseInc::EAstNodeType::Invoke_OptionFormer:
		AnalyzeOptionTypeFormer(Context, Project, Scope, static_cast<const VerseInc::CExprOptionTypeFormer&>(Node), Result);
		break;
	case VerseInc::EAstNodeType::Invoke_Invocation:
		AnalyzeTypeInvocation(Context, Project, Scope, static_cast<const VerseInc::CExprInvocation&>(Node), Result);
		break;
	case VerseInc::EAstNodeType::Invoke_Arrow:
		AnalyzeArrow(Context, Project, Scope, static_cast<const VerseInc::CExprArrow&>(Node), Result);
		break;
	case VerseInc::EAstNodeType::MacroCall:
		AnalyzeTypeMacro(Context, Project, Scope, static_cast<const VerseInc::CExprMacroCall&>(Node), Result);
		break;
	default:
		// TODO: every other expression in type position: a function (MaybeFunctionTypes) and ErrSemantic_ExpectedType (GetFunctionTypes)
		break;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

void TypeExpressionQuery(IQueryContext& Context, TOutputHandle<FTypeExpression> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FScope> Scope, SAstNodeRef Expression)
{
	const VerseInc::CExpressionBase* Node = Expression.Get();
	check(Node != nullptr);

	FTypeExpression Result;
	if (Scope.Get()->Kind == EScopeKind::Class)
	{
		// TODO: an expression of a member of a class, struct or interface, analyzed from the class's scope, in the class of a
		// parametric type with the function's parameters and type variables: the type and the signature of a member of a
		// class, with their `semacompare` facts
	}
	else
	{
		AnalyzeTypeExpression(Context, Project, FTypeExpressionScope{Scope, Expression, nullptr}, *Node, Result);
	}

	OutHandle.Finalize(MoveTemp(Result));
}
