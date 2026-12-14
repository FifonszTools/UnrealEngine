// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/TypeExpressionQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionUseChecks.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/IdentifierQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"

#include <cmath>
#include <limits>

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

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
// 23 - TypeExpressionQuery handles an expression of a member of a class, struct or interface that is not the class of a
//      parametric type
// 24 - and of a member of the class of a parametric type, with the type variables of the function's signature
// 25 - what the analysis reports is the glitch list of the running query's output; effects that may not be used together make
//      the set the legacy compiler makes of them
// 26 - a literal and an enumerator are no type, which what reads them reports: a type former makes the unknown type of one.
//      A map type former with more than one key and a `type{..}` of more than one expression, of a literal or of a name
//      are of the unknown type.
// 27 - an option type former too
// 28 - the key of a map type is checked only where the check reads no super type list and no attribute of a class; a
//      parameter or type variable in `type{..}` is not handled
// 29 - TypeExpressionQuery handles an expression in the body of a function or under the value of a data definition, the type
//      of a local, where a name closes no ring of types
// 30 - not any more: the analysis of the root analyzes the type of a local. An expression in the body of a function closes no
//      ring of types, which GetRingUse tells by where the expression is; IsMapKeyTypeChecked
// 31 - an identifier that means data, a function, a module or a module alias is what the legacy compiler makes of it: no
//      type, which what reads it reports, or the unknown type with the glitch of the identifier. A name that nothing has is
//      reported, and is the unknown type. Data in an option type former is reported there. `Self` is no type. A `where`
//      reports what is no range, and takes `Inf` as a bound of a float. An expression under the value of data closes no
//      ring of types.
// 32 - data of a module that is written after the definition the expression is in has no type yet: the legacy compiler's
//      glitch, and the unknown type. Not handled: data of another snippet, a use in a definition that an expression analyzed
//      before the data's type may name, every use in a ring of types that has data, and a function that
//      is not called in a ring of signatures. A local typed by a parameter of a function whose signature the expression is
//      not in is not handled. The search for a name in the other modules asks each module for the name alone.
// 33 - data of a module that is written before the definition the expression is in has its type, whatever names that
//      definition earlier
// 34 - a `class`, `struct`, `interface`, `enum`, `union` or `module` macro is reported, and is the unknown type
// 35 - a ring of types is closed at the uses of its first definition in the source alone: such a use is reported, of a
//      type alias on the identifier and of a function on the function's definee, and is of the unknown type; any other use
//      in the ring asks for the type. A use in a ring through the class of a parametric type is not handled, in a member
//      of that class too.
// 36 - a name that means members of a class of which one may override another is answered with no override link read: an
//      identifier of it is not handled, a call of methods is a method as the callee, and the word of a type former with such
//      a name is no type former. An identifier that means an instance member is reported in an expression of a data member
//      of a class, struct or interface, of each member it means. Every element of a tuple type is analyzed.
// 37 - where the caller has the names checked (FTypeExpressionScope::UseChecks), each identifier is checked as a use by
//      the one function of each rule (DefinitionUseChecks.h), the identifiers of its qualifier and of the left of its dot
//      too, and a function that returns a class is answered once it is known to be no attribute. An expression with a
//      check that is not handled is not handled. A query that answers a type checks none.
static constexpr uint32 GTypeExpressionQueryVersion = 37;

struct FTypeExpressionWords
{
	// The callee of a tuple type
	uLang::CUTF8String TupleCall;

	// The name of the class of `<intrinsic>`
	uLang::CUTF8String IntrinsicClass;

	// The names AnalyzeIdentifier takes before any lookup
	TArray<uLang::CUTF8String> ReservedNames;

	// The names of operators that are reserved (IsReservedOperatorSymbol)
	FOperatorNames Operators;

	// `Self`, and `Inf` of the built-in definitions
	uLang::CUTF8String SelfName;
	uLang::CUTF8String InfName;
};
NESS_REFLECT_STRUCT(, FTypeExpressionWords, void, TupleCall, IntrinsicClass, ReservedNames, Operators, SelfName, InfName);

// From the reserved symbols of the legacy compiler
static FTypeExpressionWords MakeTypeExpressionWords()
{
	FTypeExpressionWords Words;
	Words.TupleCall = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Tuple));
	Words.IntrinsicClass = "intrinsic";

	// The innate macros, of whatever version, `Self`, `super` and `local`
	const FMacroWords MacroWords = MakeMacroWords();
	Words.ReservedNames.Append(MacroWords.Words);
	Words.ReservedNames.Append(MacroWords.AwaitWords);
	Words.ReservedNames.Add(MacroWords.BatchWord);
	Words.ReservedNames.Add(MacroWords.FirstWord);
	Words.ReservedNames.Add(MacroWords.ProfileWord);
	Words.ReservedNames.Add(MacroWords.UnionWord);
	Words.ReservedNames.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Self)));
	Words.ReservedNames.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Super)));
	Words.ReservedNames.Add(uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Local)));
	Words.Operators = MakeOperatorNames();
	Words.SelfName = uLang::CUTF8String(VerseLegacy::GetReservedSymbol(VerseLegacy::EReservedSymbol::Self));
	Words.InfName = "Inf";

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
	AddTypeRelations(Registration);

	// For the checks of a use of a name, which read the attributes and the access levels (it adds AddAccessLevelAnalysis)
	AddDefinitionUseChecks(Registration);
	AddAttributeAnalysis(Registration);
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
				Result.Analysis = EFunctionMemberAnalysis::Analyzed;
				Result.Kind = EDefinitionKind::TypeVariable;
				Result.TypeVariable = &TypeVariable;
				return Result;
			}
		}
		const int32 DataParamIndex = Function->DataParams.IndexOfByKey(Definition);
		if (DataParamIndex != INDEX_NONE)
		{
			// The data definition CreateExplicitParamDataDefinition made (LSA:9092), with the type AnalyzeParam gave it
			Result.Analysis = EFunctionMemberAnalysis::Analyzed;
			Result.DataType = Function->DataParamTypes[DataParamIndex];
			return Result;
		}
		if (Function->bAnalyzingParams && Definition.Get()->Scope == Function->Scope)
		{
			Result.Analysis = EFunctionMemberAnalysis::BeforeType;
			Result.Function = Function;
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

FTypeExpressionScope FTypeExpressionScope::MakeFunctionScope(FFunctionState& InFunction) const
{
	FTypeExpressionScope FunctionScope = *this;
	FunctionScope.Scope = InFunction.Scope;
	FunctionScope.Function = &InFunction;
	return FunctionScope;
}

bool GetMemberScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const SAstNodeRef& Root, FFunctionState& OutFunction, FTypeExpressionScope& OutScope)
{
	OutScope = FTypeExpressionScope{Scope, Root, nullptr};

	const FScope& MemberScope = *Scope.Get();
	if (MemberScope.Kind == EScopeKind::Class && MemberScope.Parent.Get()->Kind == EScopeKind::Function)
	{
		// The class of a parametric type is in the function's scope, and each type variable of the function is itself in it
		// (AnalyzeClass in the function's body, LSA:6222-6231): a member names the variables the function's signature has
		if (!MakeParametricTypeState(Context, Project, MemberScope.Type, OutFunction))
		{
			// TODO: the members of the class of a function whose signature is not handled, as one that is used in its own
			// body: its return types are flow types (Generalized, ValidateFunctionBody). Waits for flow types.
			return false;
		}
		check(OutFunction.Scope == MemberScope.Parent);
		OutScope.Function = &OutFunction;
	}
	return true;
}

// Whether Node, a node of the member the definition Definition is, is the value of Definition or under it
static bool IsUnderValue(const SAstNodeRef& Definition, const SAstNodeRef& Node)
{
	const VerseInc::CExpressionBase* Value = static_cast<const VerseInc::CExprDefinition&>(*Definition.Get()).Value().Get();
	if (Value == nullptr)
	{
		return false;
	}

	// What is under a node follows it in the tree's nodes, and the value is the last of what a definition has under it
	const VerseInc::SAstTree& Ast = Definition.Member.Get()->Ast;
	return Ast.FindNodeIndex(Node.Id) >= Ast.FindNodeIndex(MakeAstNodeRef(Definition, *Value).Id);
}

ERingUse GetRingUse(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const TQueryHandle<FDefinition>& Target)
{
	if (Scope.bSuperType)
	{
		// No query reads the super types of a class to know a type. The legacy compiler runs the super types task of a class
		// at a use of the class (LSA:13671), and makes an error of a type alias in a super type whose own task is then in
		// progress. Whether it is depends on which of the two it comes to first. With everything known the alias has its type.
		return ERingUse::None;
	}
	if (Scope.bAttribute)
	{
		return ERingUse::None;
	}
	if (!HasTypeDependencies(Target.Get()->Kind) || !IsModuleOrSnippet(*Target.Get()->Scope.Get()))
	{
		// Nothing more is read of Target, or it is a member of a class, which is in no ring
		return ERingUse::None;
	}

	// The scope the member the expression is in is written in: around the functions whose signature the expression is in
	TQueryHandle<FScope> MemberScope = Scope.Scope;
	while (MemberScope.Get()->Kind == EScopeKind::Function)
	{
		MemberScope = MemberScope.Get()->Parent;
	}

	TQueryHandle<FDefinition> Running;
	const bool bInClass = MemberScope.Get()->Kind == EScopeKind::Class;
	if (bInClass)
	{
		// A member of a class: no query reads its type or signature to know another type, so it closes no ring. Of the class
		// that is the body of a function, the legacy compiler analyzes the value domains and signatures of the members where
		// the function is first used: they are of the function's body (FTypeDependencies::RingOfBody).
		Running = MemberScope.Get()->Type;
		if (MemberScope.Get()->Parent.Get()->Kind != EScopeKind::Function || !IsModuleOrSnippet(*Running.Get()->Scope.Get()))
		{
			return ERingUse::None;
		}

		// The member of the class's body, which GetScopeMember finds by the definition of the body alone
		FScope Body;
		Body.Definition = Running.Get()->Node;
		const SAstNodeRef Member = GetScopeMember(Body, Scope.Root);
		if (Member.Get() == nullptr || Member.Get()->GetNodeType() != VerseInc::EAstNodeType::Definition || IsUnderValue(Member, Scope.Root))
		{
			// The value of a member or the body of a method, which is analyzed after the types
			return ERingUse::None;
		}
	}
	else
	{
		// The definition the expression is in: a top-level member of a snippet, or a member of the body of a `module{..}`
		const SAstNodeRef RunningNode = GetScopeMember(*MemberScope.Get(), Scope.Root);
		Running = Context.Execute(DefinitionQuery, RunningNode, TLazyQueryHandle<FScope>(MemberScope), EDefinitionSite::Member);
		if (!HasTypeDependencies(Running.Get()->Kind))
		{
			// Nothing reads the type of the running definition
			return ERingUse::None;
		}
		if ((Running.Get()->Kind == EDeclarationKind::Function || Running.Get()->Kind == EDeclarationKind::Data) && IsUnderValue(RunningNode, Scope.Root))
		{
			// The body of a function or the value of data, which no query reads to know a type or a signature: the type of a
			// local. Of data it rests on no type query running DataDefinitionValueQuery: only the collection of glitches and
			// the dump do.
			return ERingUse::None;
		}
	}

	const FTypeDependencies& Dependencies = *Context.Execute(TypeDependenciesQuery, Project, Running).Get();
	checkf(Dependencies.References.Contains(Target), TEXT("A type expression of %hs uses %hs, which ProjectTypeDependenciesQuery did not find."),
		Running.Get()->Name.AsCString(), Target.Get()->Name.AsCString());
	if (bInClass)
	{
		return Dependencies.RingOfBody.Contains(Target) ? ERingUse::ThroughBody : ERingUse::None;
	}
	if (!Dependencies.Ring.Contains(Target))
	{
		return Dependencies.BodyRing.Contains(Target) ? ERingUse::ThroughBody : ERingUse::None;
	}
	if (Dependencies.Ring.ContainsByPredicate([](const TQueryHandle<FDefinition>& Member) { return Member.Get()->Kind == EDeclarationKind::Data; }))
	{
		return ERingUse::HasData;
	}
	return Dependencies.Closing.Contains(Target) ? ERingUse::Closes : ERingUse::None;
}

// As a CExprError of the legacy compiler: its type is the unknown type, and so are the types it denotes (GetTypeTypes)
static void SetUnknownType(IQueryContext& Context, FTypeExpression& Result)
{
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	Result.PositiveType = Result.NegativeType;
	Result.Definition = TQueryHandle<FDefinition>();
}

// An expression that is analyzed and is a value of no type of types: what a reader makes of it is GetTypeTypes or GetFunctionTypes
static void SetNotType(FTypeExpression& Result, const char* ErrorDesc)
{
	Result.Kind = ETypeExpressionKind::NotType;
	Result.ErrorDesc = ErrorDesc;
}

// What stands in the place of Node, an expression that is analyzed and is no type: of an option type former the data in it,
// which AnalyzeOptionTypeFormer leaves there (LSA:15135-15146). A former that stays denotes an option, a type.
static const VerseInc::CExpressionBase& GetPlacedExpression(const VerseInc::CExpressionBase& Node)
{
	const VerseInc::CExpressionBase* Placed = &Node;
	while (Placed->GetNodeType() == VerseInc::EAstNodeType::Invoke_OptionFormer)
	{
		Placed = static_cast<const VerseInc::CExprOptionTypeFormer&>(*Placed).GetInnerTypeAst().Get();
	}
	return *Placed;
}

PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
bool IsNoSubtypeOfTypeKind(ETypeKind Kind)
{
	switch (Kind)
	{
	case ETypeKind::Logic:
	case ETypeKind::Int:
	case ETypeKind::Rational:
	case ETypeKind::Float:
	case ETypeKind::Char8:
	case ETypeKind::Char32:
	case ETypeKind::Path:
	case ETypeKind::Range:
	case ETypeKind::Class:
	case ETypeKind::Module:
	case ETypeKind::Enumeration:
	case ETypeKind::Array:
	case ETypeKind::Generator:
	case ETypeKind::Map:
	case ETypeKind::Option:
	case ETypeKind::Tuple:
		return true;
	default:
		return false;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

// As MaybeFunctionTypes (LSA:23539-23612) of Type, the result type of an analyzed expression whose GetErrorDesc is ErrorDesc
static void AnalyzeValueTypeTypes(IQueryContext& Context, const FTypeExpressionScope& Scope, const TQueryHandle<FType>& Type, const char* ErrorDesc, FTypeExpression& Result)
{
	if (IsUnknownType(Type))
	{
		// An expression whose type is the unknown type, or has it in it, is an error that was reported where it was made:
		// its type is what it denotes (LSA:23609-23612)
		Result.Kind = ETypeExpressionKind::IsType;
		Result.NegativeType = Type;
		Result.PositiveType = Type;
		Result.Definition = TQueryHandle<FDefinition>();
		return;
	}
	if (const FTypeType* TypeType = AsTypeType(Scope.Function, Type))
	{
		// TODO: the constraints of the type of types (STypeTypes::_Constraints)
		Result.Kind = ETypeExpressionKind::IsType;
		Result.NegativeType = TypeType->NegativeType;
		Result.PositiveType = TypeType->PositiveType;
		return;
	}

	const FType& NormalType = *GetNormalType(Type).Get();
	if (NormalType.Kind == ETypeKind::Function)
	{
		if (NormalType.As<FFunctionType>()->bClosed)
		{
			// TODO: a closed function in type position (ETypeTypesTag::Function), which GetFunctionTypes takes and GetTypeTypes
			// reports. Waits for functions as types.
			return;
		}
		SetNotType(Result, ErrorDesc);
	}
	else if (IsNoSubtypeOfTypeKind(NormalType.Kind))
	{
		// IsSubtype is not asked: of a class it reads the super types, which may be those being analyzed
		SetNotType(Result, ErrorDesc);
	}

	// TODO: any other type, by IsSubtype of it and `type`, and the flow types of one that is a subtype: `false`, a type
	// variable (LSA:23575-23593). Waits for flow types.
}

// The definition the expression of Scope is in if that is a member of a snippet or of the body of a `module{..}`, else null
static TQueryHandle<FDefinition> GetRunningModuleMember(IQueryContext& Context, const FTypeExpressionScope& Scope)
{
	TQueryHandle<FScope> MemberScope = Scope.Scope;
	while (MemberScope.Get()->Kind == EScopeKind::Function)
	{
		MemberScope = MemberScope.Get()->Parent;
	}
	if (!IsModuleOrSnippet(*MemberScope.Get()))
	{
		return TQueryHandle<FDefinition>();
	}
	return Context.Execute(DefinitionQuery, GetScopeMember(*MemberScope.Get(), Scope.Root), TLazyQueryHandle<FScope>(MemberScope), EDefinitionSite::Member);
}

// Whether a glitch on Node is reported: it has a Vst node of its own. What reports on a node with none is not handled.
static bool HasVstNode(const VerseInc::CExpressionBase& Node)
{
	return !Node.GetMappedVstNode().Member.IsNullOrEmpty();
}

// As Instantiate of a function whose type task is in progress (LSA:23816-23826): the glitch of a use that closes a ring of
// types, on the definee of Function, which may be in another definition than the use. False if the definee has no Vst node
// of its own: nothing is reported, and the use is not handled.
static bool ReportSignatureDependsOnItself(const FTypeExpressionScope& Scope, const FDefinition& Function)
{
	const VerseInc::CExpressionBase* Node = Function.Node.Get();
	const VerseInc::CExpressionBase* Definee = Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition
		? static_cast<const VerseInc::CExprDefinition&>(*Node).Element().Get() : nullptr;
	if (Definee == nullptr || !HasVstNode(*Definee))
	{
		return false;
	}
	ReportGlitch(Scope, *Definee, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
		uLang::CUTF8String("The signature of function `%s` depends on itself.", Function.Name.AsCString()));
	return true;
}

// As the test that an initializer names no variable that is initialized after it (LSA:13993-14012), of Data, data of a
// module named in the expression of Scope. The data member being analyzed is the definition whose value domain the
// expression is in (LSA:21782).
static bool IsInitializedAfterRunning(IQueryContext& Context, const FTypeExpressionScope& Scope, const TQueryHandle<FDefinition>& DataHandle)
{
	const FDefinition& Data = *DataHandle.Get();
	const TQueryHandle<FDefinition> Running = GetRunningModuleMember(Context, Scope);
	if (Running.Identity.IsZero() || Running.Get()->Kind != EDeclarationKind::Data || !(GetModule(*Running.Get()) == GetModule(Data)))
	{
		return false;
	}

	const auto GetSnippet = [](TQueryHandle<FScope> Snippet)
	{
		while (Snippet.Get()->Kind != EScopeKind::Snippet)
		{
			Snippet = Snippet.Get()->Parent;
		}
		return Snippet;
	};
	return GetSnippet(Running.Get()->Scope) != GetSnippet(Data.Scope)
		|| Context.Execute(DefinitionOrdinalQuery, Running).Get()->IsAtOrBefore(*Context.Execute(DefinitionOrdinalQuery, DataHandle).Get());
}

// As the `Self` case of AnalyzeIdentifier (LSA:14805-14841) and MaybeFunctionTypes, for `Self` in type position
static void AnalyzeSelf(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier, FTypeExpression& Result)
{
	if (Identifier.HasAttributes() || Identifier.Qualifier() || !HasVstNode(Identifier))
	{
		// TODO: attributes (MaybeAppendAttributesNotAllowedError) and a qualifier on `Self`, ErrSemantic_Unsupported
		return;
	}

	// There is a `Self` in the members of a class (AnalyzeClass, LSA:6307-6309)
	TQueryHandle<FScope> MemberScope = Scope.Scope;
	while (MemberScope.Get()->Kind == EScopeKind::Function)
	{
		MemberScope = MemberScope.Get()->Parent;
	}
	if (IsModuleOrSnippet(*MemberScope.Get()))
	{
		ReportGlitch(Scope, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_UnexpectedIdentifier, "`Self` may only be used in an instance scope.");
		SetUnknownType(Context, Result);
		return;
	}
	check(MemberScope.Get()->Kind == EScopeKind::Class);

	// The data member being analyzed is the one whose value domain the expression is in (LSA:21782): the member of the
	// class's body, which GetScopeMember finds by the definition of the body alone
	FScope Body;
	Body.Definition = MemberScope.Get()->Type.Get()->Node;
	const TQueryHandle<FDefinition> Running = Context.Execute(DefinitionQuery, GetScopeMember(Body, Scope.Root), TLazyQueryHandle<FScope>(MemberScope), EDefinitionSite::ClassMember);
	if (Running.Get()->Kind == EDeclarationKind::Data)
	{
		ReportGlitch(Scope, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "`Self` in an instance variable initializer is not yet implemented.");
	}

	// A CExprSelf, whose type is the class: no type of types
	SetNotType(Result, "'Self'");
}

// The member of a module or of a class that the expression of Scope is in, null where it is in neither
static TQueryHandle<FDefinition> GetRunningMember(IQueryContext& Context, const FTypeExpressionScope& Scope)
{
	TQueryHandle<FScope> MemberScope = Scope.Scope;
	while (MemberScope.Get()->Kind == EScopeKind::Function)
	{
		MemberScope = MemberScope.Get()->Parent;
	}
	if (IsModuleOrSnippet(*MemberScope.Get()))
	{
		return Context.Execute(DefinitionQuery, GetScopeMember(*MemberScope.Get(), Scope.Root), TLazyQueryHandle<FScope>(MemberScope), EDefinitionSite::Member);
	}
	if (MemberScope.Get()->Kind != EScopeKind::Class)
	{
		return TQueryHandle<FDefinition>();
	}

	// The member of the class's body, which GetScopeMember finds by the definition of the body alone
	FScope Body;
	Body.Definition = MemberScope.Get()->Type.Get()->Node;
	return Context.Execute(DefinitionQuery, GetScopeMember(Body, Scope.Root), TLazyQueryHandle<FScope>(MemberScope), EDefinitionSite::ClassMember);
}

// The use a name in an expression of Scope is checked as, where the names are checked (FTypeExpressionScope::UseChecks)
static FDefinitionUse MakeDefinitionUse(const FTypeExpressionScope& Scope)
{
	FDefinitionUse Use = *Scope.UseChecks;
	Use.Scope = Scope.Scope;
	return Use;
}

// The checks of a use of Definition, which Identifier means (ResolveIdentifierToDefinition, LSA:13763-13769), and of each
// name of its qualifier and of what is on the left of its dot, which LookupIdentifier analyzed. False if one is not handled.
// None is made where the names are not checked: a type and a level read this analysis, and a check reads both.
static bool RequireUsableIdentifier(const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier, const TQueryHandle<FDefinition>& Definition)
{
	if (Scope.UseChecks == nullptr)
	{
		return true;
	}

	const FDefinitionUse Use = MakeDefinitionUse(Scope);
	bool bHandled = true;
	if (Identifier.Qualifier() && !IsLocalQualifier(Use.Context, Use.Scope, *Identifier.Qualifier()))
	{
		// `(local:)` names no definition
		bHandled = RequireUsableNames(Use, *Identifier.Qualifier()) && bHandled;
	}
	if (Identifier.Context())
	{
		bHandled = RequireUsableNames(Use, *Identifier.Context()) && bHandled;
	}
	bHandled = RequireUsable(Use, Identifier, Definition) && bHandled;
	return bHandled;
}

// As the loop over what a lookup found (LSA:15081-15104), for Identifier in type position, which names an instance member:
// reported where the expression is of a data member of a class, struct or interface (_Context._DataMembers, LSA:21782)
static void ReportInstanceMemberUse(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier, const uLang::CUTF8String& Name)
{
	const TQueryHandle<FDefinition> Running = GetRunningMember(Context, Scope);
	if (Running.Identity.IsZero() || Running.Get()->Kind != EDeclarationKind::Data || Running.Get()->Scope.Get()->Kind != EScopeKind::Class)
	{
		return;
	}
	ReportGlitch(Scope, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
		uLang::CUTF8String("Accessing instance member `%s` from this scope is not yet implemented.", Name.AsCString()));
}

// Identifier in type position, a name of which means members of a class of which one may override another
// (GetOverriddenMembers): no name of it is looked up
static void AnalyzeOverriddenMemberIdentifier(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier)
{
	if (!Identifier.Qualifier() && !Identifier.Context())
	{
		// Each of the members is an instance member, and the legacy compiler, which has no override link where it analyzes a
		// type, finds every one: reported of each that is accessible (LSA:15081-15104)
		const uLang::CUTF8String Name(Identifier._Symbol.GetText());
		for (const TQueryHandle<FDefinition>& Member : GetOverriddenMembers(Context, Scope.Scope, Name).Visible)
		{
			if (IsAccessibleFromWithNoLink(Context, Project, Member, Scope.Scope) == EAccessible::Yes)
			{
				ReportInstanceMemberUse(Context, Scope, Identifier, Name);
			}
		}
	}

	// TODO: what the name denotes: the member the override links leave (LookupName), and of data what its type denotes
	// (GetDataUse). A link reads the value domains and the signatures of the members of the name, and the expression may be in
	// one: the ring finder over the members of a class. The legacy compiler has no link where it analyzes a type and finds
	// every member of the name: ErrSemantic_AmbiguousIdentifier of data (LSA:12951-13187), and ErrSemantic_Unimplemented,
	// "Referencing an overloaded function without immediately calling it is not yet implemented", of methods.
}

// As the Data case of ResolveIdentifierToDefinition (LSA:13983-14087) finds Data. Data that is used before it is written
// has no type yet (LSA:14077-14083), by the position of the use; data written before the use has its type. The legacy
// compiler reports the first also of data written before, where it analyzes the definition of the use early: not followed.
// TODO: GetRunningMember, GetRunningModuleMember and AnalyzeSelf repeat one walk
EDataUse GetDataUse(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const TQueryHandle<FDefinition>& DataHandle)
{
	const FDefinition& Data = *DataHandle.Get();
	if (!IsModuleOrSnippet(*Data.Scope.Get()))
	{
		// TODO: an instance member: what its type denotes, after what ReportInstanceMemberUse reported. Its type is not asked
		// for: no query reads the type of a member of a class to know another type (GetRingUse). Waits for the ring finder
		// over the members of a class.
		return EDataUse::NotHandled;
	}
	if (Data.bVar || Data.bLive)
	{
		// TODO: a `var` or `live`, a CExprPointerToReference with the effects of a read and the error of a module's `var`
		// (LSA:14050-14074). Waits for the glitches of identifiers.
		return EDataUse::NotHandled;
	}
	if (Scope.bAttribute)
	{
		// The legacy compiler analyzes an attribute once every value domain is (Deferred_Attributes, LSA:724)
		// TODO: data with no value domain, whose type is that of its value, analyzed after the attributes
		// (Deferred_NonFunctionExpressions, LSA:22016): the use is an error (LSA:14075-14082)
		check(Data.Node.Get()->GetNodeType() == VerseInc::EAstNodeType::Definition);
		return static_cast<const VerseInc::CExprDefinition&>(*Data.Node.Get()).ValueDomain() ? EDataUse::HasType : EDataUse::NotHandled;
	}
	if (IsInitializedAfterRunning(Context, Scope, DataHandle))
	{
		return EDataUse::InitializedAfter;
	}

	const TQueryHandle<FDefinition> RunningHandle = GetRunningMember(Context, Scope);
	if (RunningHandle.Identity.IsZero())
	{
		return EDataUse::NotHandled;
	}
	const FDefinition& Running = *RunningHandle.Get();
	if (Running.Kind == EDeclarationKind::Function || Running.Kind == EDeclarationKind::Data)
	{
		if (IsUnderValue(Running.Node, Scope.Root))
		{
			// A use under the body of a function or the value of data is none before the data, wherever it is written
			// TODO: the value of a definition with no value domain, as the body of a function with no return type
			return static_cast<const VerseInc::CExprDefinition&>(*Running.Node.Get()).ValueDomain() ? EDataUse::HasType : EDataUse::NotHandled;
		}
	}
	else if (Running.Kind != EDeclarationKind::TypeAlias && Running.Kind != EDeclarationKind::TypeDefinition && Running.Kind != EDeclarationKind::TypeUnlessDefined
		&& Running.Kind != EDeclarationKind::TypeIfGenerators)
	{
		// What a type alias names and the super types of a class are told by position too.
		// TODO: an expression of any other member
		return EDataUse::NotHandled;
	}

	// By the position of the definition the expression is in
	const auto GetSnippet = [](TQueryHandle<FScope> Snippet)
	{
		while (Snippet.Get()->Kind != EScopeKind::Snippet)
		{
			Snippet = Snippet.Get()->Parent;
		}
		return Snippet;
	};
	if (GetSnippet(Running.Scope) != GetSnippet(Data.Scope))
	{
		// TODO: data of another snippet, which has a type if the legacy compiler came to its snippet first: the order of
		// the snippets of a module, of the modules of a package and of the packages
		return EDataUse::NotHandled;
	}
	if (!Context.Execute(DefinitionOrdinalQuery, DataHandle).Get()->IsAtOrBefore(*Context.Execute(DefinitionOrdinalQuery, RunningHandle).Get()))
	{
		// Used before the data is written
		return EDataUse::NoTypeYet;
	}

	if (GetRingUse(Context, Project, Scope, DataHandle) != ERingUse::None)
	{
		// TODO: a ring of types that has data: the definition whose task the legacy compiler comes to first finds the data
		// with no type, ErrSemantic_Unimplemented, "Can't access a data definition's value from a preceding expression."
		return EDataUse::NotHandled;
	}
	return EDataUse::HasType;
}

// As the Data case of ResolveIdentifierToDefinition (LSA:13983-14087) and MaybeFunctionTypes, for Identifier in type position,
// which means Data, a data definition of the source
static void AnalyzeDataIdentifier(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier,
	const TQueryHandle<FDefinition>& DataHandle, FTypeExpression& Result)
{
	const FDefinition& Data = *DataHandle.Get();
	const EDataUse Use = GetDataUse(Context, Project, Scope, DataHandle);
	if (Use == EDataUse::NotHandled || (Use != EDataUse::HasType && !HasVstNode(Identifier)))
	{
		return;
	}
	if (Use == EDataUse::InitializedAfter)
	{
		ReportGlitch(Scope, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			"Accessing a variable from the initializer of a variable that precedes it in the same snippet, or is located in a different snippet, isn't implemented yet. "
			"You can fix this by either (1) changing the order of definitions in the same snippet, or (2) moving definitions from another snippet to this one, or (3) place the definitions in the other snippet into a submodule.");
		SetUnknownType(Context, Result);
		return;
	}
	if (Use == EDataUse::NoTypeYet)
	{
		// The identifier stays, of data with no type: what it denotes is unknown
		ReportGlitch(Scope, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Can't access a data definition's value from a preceding expression.");
		SetUnknownType(Context, Result);
		return;
	}

	const FDataDefinitionType& DataType = *Context.Execute(DataDefinitionTypeQuery, Project, DataHandle).Get();
	if (DataType.Kind != EDataDefinitionTypeKind::HasType)
	{
		// TODO: data whose type is not handled
		return;
	}
	AnalyzeValueTypeTypes(Context, Scope, DataType.PositiveType, Data.Name.AsCString(), Result);
}

// As the Function case of ResolveIdentifierToDefinition (LSA:13829-13982) and MaybeFunctionTypes, for an identifier in type
// position that is not called and means Function, a function of the source whose signature does not depend on the running one
static void AnalyzeFunctionIdentifier(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier,
	const TQueryHandle<FDefinition>& FunctionHandle, FTypeExpression& Result)
{
	const FDefinition& Function = *FunctionHandle.Get();
	if (Function.Scope.Get()->Kind == EScopeKind::Class)
	{
		// TODO: a method, which is no type (ErrSemantic_ExpectedType), after what ReportInstanceMemberUse reported. Its
		// signature is not asked for (GetParametricTypeCall).
		return;
	}

	const VerseInc::CExpressionBase* Node = Function.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const FTypeExpressionWords& Words = *Context.GetQueryData<FTypeExpressionWords>();
	for (const VerseInc::CExpressionBase* Attributed = static_cast<const VerseInc::CExprDefinition&>(*Node).Element().Get(); Attributed != nullptr;
		Attributed = Attributed->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation ? static_cast<const VerseInc::CExprInvocation&>(*Attributed).GetCallee().Get() : nullptr)
	{
		if (Attributed->_Attributes.ContainsByPredicate([&Words](const VerseInc::SAttribute& Attribute) { return IsAttributeHack(Attribute, Words.IntrinsicClass); }))
		{
			// TODO: ErrSemantic_Unimplemented, "References to overloaded, super qualified, and intrinsic functions are not yet
			// implemented." (LSA:13937-13955)
			return;
		}
	}

	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, FunctionHandle).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || Signature.ExtensionFieldAccessorKind != EExtensionFieldAccessorKind::Function)
	{
		// TODO: a function whose signature is not handled, and an extension field, which is called (LSA:13958-13976)
		return;
	}
	const FFunctionType& FunctionType = *Signature.PositiveType.Get();
	if (FunctionType.Effects.bSuspends)
	{
		// TODO: a `<suspends>` RPC is ErrSemantic_AttributeNotAllowed and an error (LSA:13926-13935)
		return;
	}

	if (Scope.UseChecks == nullptr)
	{
		if (GetNormalType(FunctionType.ReturnType).Get()->Kind == ETypeKind::Class)
		{
			// TODO: a function that returns a class. ErrSemantic_IncorrectUseOfAttributeType of an attribute class is a task
			// the legacy analyzer makes after the super types (LSA:13863-13876), and reading them here may wait for the
			// running query: the class may be the one whose super types are analyzed. The class may also close a ring of
			// types through this use, which no ring here has (3502).
			return;
		}
	}
	else if (!RequireNoAttributeFunction(MakeDefinitionUse(Scope), Identifier, FunctionHandle, GetNormalType(FunctionType.ReturnType)))
	{
		return;
	}
	AnalyzeValueTypeTypes(Context, Scope, Signature.PositiveType, "function identifier", Result);
}

// As CreateContextString (LSA:14338-14353) for an expression of Scope. False if not handled.
static bool CreateContextString(const TQueryHandle<FScope>& Scope, uLang::CUTF8String& OutContext)
{
	for (TQueryHandle<FScope> Around = Scope; !Around.Identity.IsZero(); Around = Around.Get()->Parent)
	{
		const EScopeKind ScopeKind = Around.Get()->Kind;
		if (ScopeKind == EScopeKind::Enumeration)
		{
			// TODO: no type expression is written in one
			return false;
		}
		if (ScopeKind != EScopeKind::ModulePart && ScopeKind != EScopeKind::Class && ScopeKind != EScopeKind::Function)
		{
			continue;
		}
		const char* Kind = ScopeKind == EScopeKind::ModulePart ? "module" : ScopeKind == EScopeKind::Class ? "class" : "function";
		OutContext = uLang::CUTF8String("\nUsed inside %s %s.\n", Kind, GetScopePath(Around).AsCString());
		return true;
	}
	OutContext = uLang::CUTF8String();
	return true;
}

// As the unknown identifier of AnalyzeIdentifier (LSA:14959-15019) for Identifier, a plain name that no scope has
static void AnalyzeUnknownIdentifier(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier, FTypeExpression& Result)
{
	// Where there is a `Self` the extension fields of the name are looked up too (LSA:14949-14954): asked for wherever the
	// expression is, which finds no fewer
	const uLang::CUTF8String Name(Identifier._Symbol.GetText());
	const FTypeExpressionWords& Words = *Context.GetQueryData<FTypeExpressionWords>();
	if (Identifier.HasAttributes() || Words.ReservedNames.Contains(Name) || (!Identifier._bAllowReservedOperators && IsReservedOperatorSymbol(Words.Operators, Identifier._Symbol.GetText())))
	{
		// TODO: a name AnalyzeIdentifier takes before any lookup: an innate macro that is not called as one,
		// ErrSemantic_Unimplemented (LSA:14698-14735), `super` and `local` (LSA:14843-14917) and the name of a reserved
		// operator (LSA:14442-14450): with macro calls and the bodies of functions. Attributes on the identifier
		// (MaybeAppendAttributesNotAllowedError).
		return;
	}
	const FIdentifierLookup ExtensionLookup = LookupName(Context, Scope.Scope, MakeExtensionFieldOpName(Identifier._Symbol.GetText()));
	if (ExtensionLookup.Kind != EIdentifierLookupKind::Scope || ExtensionLookup.Resolved.Kind != EResolvedKind::Nothing)
	{
		// TODO: an extension field of the name, or a lookup of it that is not handled
		return;
	}

	// The search of every module of the program for the name, for the hint of a missing `using`
	for (const uLang::CUTF8String& Path : Context.Execute(ProjectModulePathsQuery, Project).Get()->Paths)
	{
		const FModuleMember& Member = *Context.Execute(ModuleMemberQuery, Context.Execute(ModulePartsQuery, Project, Path), Name).Get();
		if (Member.Declarations.Num() != 0 || Member.bSubmodule || !Member.BuiltIn.Identity.IsZero() || Member.BuiltInDefinitions.Num() != 0)
		{
			// TODO: a definition of the name in a module that is not used: the hints of CreateGlitchForMissingUsing, and
			// the message of one that the package's version does not have yet (LSA:14975-15012)
			return;
		}
	}

	uLang::CUTF8String ContextString;
	if (!CreateContextString(Scope.Scope, ContextString) || !HasVstNode(Identifier))
	{
		return;
	}
	ReportGlitch(Scope, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier, uLang::CUTF8String("Unknown identifier `%s`.%s", Name.AsCString(), ContextString.AsCString()));
	SetUnknownType(Context, Result);
}

// As the TypeAlias case of AnalyzeIdentifier and MaybeFunctionTypes of the legacy compiler
static void AnalyzeTypeIdentifier(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier, FTypeExpression& Result)
{
	if (!Identifier.Context() && Context.GetQueryData<FTypeExpressionWords>()->SelfName.ToStringView() == Identifier._Symbol.GetText())
	{
		// Before any lookup
		AnalyzeSelf(Context, Scope, Identifier, Result);
		return;
	}

	if (GetOverriddenMembers(Context, Scope.Scope, Identifier) != EOverriddenMembers::None)
	{
		AnalyzeOverriddenMemberIdentifier(Context, Project, Scope, Identifier);
		return;
	}

	const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope.Scope, Identifier);
	if (Lookup.Kind != EIdentifierLookupKind::Scope)
	{
		// TODO: a qualifier or a context that is not handled, and a name used where the lookup from the scope is not handled
		// (LookupIdentifier)
		return;
	}

	// TODO: attributes on the identifier are an error (MaybeAppendAttributesNotAllowedError, LSA:11568-11571), on the name of an
	// attribute too, as `X<a<b>>`

	const FResolvedIdentifier& Resolved = Lookup.Resolved;
	if (Resolved.Kind == EResolvedKind::Nothing && !Identifier.Context() && !Identifier.Qualifier())
	{
		AnalyzeUnknownIdentifier(Context, Project, Scope, Identifier, Result);
		return;
	}
	if (Resolved.Kind != EResolvedKind::Definition)
	{
		// TODO: nothing after a qualifier or a context: ErrSemantic_UnknownIdentifier, "Unknown member" (LSA:14690-14696).
		// More than one definition, as a parameter or type variable whose name a scope around its function has too:
		// ErrSemantic_AmbiguousIdentifier, "could be one of many types", and the unknown type. None of them accessible:
		// ErrSemantic_Inaccessible, and the unknown type (LSA:14919-14929).
		return;
	}
	if (!RequireUsableIdentifier(Scope, Identifier, Resolved.Definition))
	{
		return;
	}
	Result.Definition = Resolved.Definition;

	const FDefinition& Definition = *Resolved.Definition.Get();
	const bool bValue = IsModule(Definition) || (IsFunctionMember(Definition) && GetFunctionMemberState(Scope.Function, Resolved.Definition).TypeVariable == nullptr)
		|| (IsSourceMember(Definition) && DefinesNoType(Definition.Kind));
	if (bValue && Identifier.HasAttributes())
	{
		// TODO: attributes on an identifier that means a value, which are an error where they are on one that means a type
		// too (MaybeAppendAttributesNotAllowedError)
		return;
	}
	if (IsSourceMember(Definition) && !IsLocal(Definition) && Definition.Scope.Get()->Kind == EScopeKind::Class)
	{
		// As CDefinition::IsInstanceMember
		ReportInstanceMemberUse(Context, Scope, Identifier, Definition.Name);
	}
	if (IsFunctionMember(Definition))
	{
		// A definition of a function whose signature the expression is in: what it is, the analysis of that signature knows
		const FFunctionMemberState MemberState = GetFunctionMemberState(Scope.Function, Resolved.Definition);
		FFunctionTypeVariable* TypeVariable = MemberState.TypeVariable;
		if (TypeVariable == nullptr)
		{
			if (MemberState.Analysis == EFunctionMemberAnalysis::NotAnalyzed)
			{
				// TODO: a parameter of a function whose signature the expression is not in, as the type of a local of its
				// body: data, which is no type (ErrSemantic_ExpectedType). And a type variable of a function with no state
				// here, as that of a parametric type in a method of its class. Waits for the state of a function in a body.
				return;
			}
			if (MemberState.Analysis == EFunctionMemberAnalysis::BeforeType)
			{
				if (!HasVstNode(Identifier))
				{
					return;
				}

				// A parameter whose type is not analyzed yet is data with no type, an explicit type parameter too: a use in
				// its own type or in that of a parameter before it is an error, as the task of the Data case finds it with no
				// type (LSA:14077-14083) before the signature is analyzed to the end
				ReportGlitch(Scope, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Can't access a data definition's value from a preceding expression.");
				MemberState.Function->EarlyUses.Add(&Identifier);
				SetUnknownType(Context, Result);
				return;
			}

			// A parameter whose type is analyzed is data: as the Data case of ResolveIdentifierToDefinition, which reports
			// nothing of a parameter of the function the expression is in, and MaybeFunctionTypes
			AnalyzeValueTypeTypes(Context, Scope, MemberState.DataType, Definition.Name.AsCString(), Result);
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
			FTypeRelationContext Relation{Context, Project, GetUploadedAtFNVersion(*Scope.Scope.Get()), Scope.Function};
			const TQueryHandle<FType> NegativeType = Meet(Relation, TypeVariable->NegativeType, TypeType);
			if (NegativeType.Identity.IsZero())
			{
				// TODO: what Meet does not handle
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
		if (Definition.Kind == EDeclarationKind::Data)
		{
			AnalyzeDataIdentifier(Context, Project, Scope, Identifier, Resolved.Definition, Result);
			return;
		}
		const ERingUse RingUse = GetRingUse(Context, Project, Scope, Resolved.Definition);
		if (RingUse == ERingUse::HasData || RingUse == ERingUse::ThroughBody)
		{
			// TODO: a ring that has data, where the use the legacy compiler makes an error of is the one its order of work
			// comes to first (GetDataUse). And a ring through the body of a function with no return type: the legacy compiler
			// analyzes the body where the function is first used (StrongConnectFunctionVertex, LSA:24834). If that is in the
			// type task of a definition of the ring, a use of that definition under the body is this error (LSA:14099-14108,
			// 23816-23826); if not, the function is used in its own body, where it is not generalized, and an argument of it
			// is ErrSemantic_IncompatibleArgument.
			return;
		}
		if (RingUse == ERingUse::Closes)
		{
			if (Definition.Kind == EDeclarationKind::Function)
			{
				// A function that is not called, as Instantiate with no function type in the Function case of
				// ResolveIdentifierToDefinition (LSA:13851-13861)
				if (!ReportSignatureDependsOnItself(Scope, Definition))
				{
					return;
				}
			}
			else
			{
				if (!HasVstNode(Identifier))
				{
					return;
				}

				// As !TypeAlias->IsInitialized() in the TypeAlias case of AnalyzeIdentifier (LSA:14099-14108)
				ReportGlitch(Scope, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
					uLang::CUTF8String("The type of type alias `%s` depends on itself.", Definition.Name.AsCString()));
			}

			// The identifier is an error
			SetUnknownType(Context, Result);
			return;
		}

		if (Definition.Kind == EDeclarationKind::Enumerator)
		{
			// As a CExprEnumLiteral, whose type is the enumeration
			SetNotType(Result, "enumerator");
			return;
		}
		if (Definition.Kind == EDeclarationKind::Function)
		{
			AnalyzeFunctionIdentifier(Context, Project, Scope, Identifier, Resolved.Definition, Result);
			return;
		}
		if (Definition.Kind == EDeclarationKind::Import)
		{
			// As the ModuleAlias case of ResolveIdentifierToDefinition (LSA:14149-14174): the error leaves the identifier what
			// it is, a value of the type of the module the alias names
			if (Context.Execute(ModuleAliasQuery, Resolved.Definition).Get()->Kind != EModuleReferenceKind::Module || !HasVstNode(Identifier))
			{
				// TODO: an alias that is not handled, and an alias of no module, whose type is the unknown type
				return;
			}
			ReportGlitch(Scope, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Unexpected module alias.");
			SetNotType(Result, "module alias identifier");
			return;
		}
		check(!DefinesNoType(Definition.Kind));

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
		// As the Module case of ResolveIdentifierToDefinition (LSA:14133-14148): the error leaves the identifier what it is,
		// a value of the module's type
		if (!HasVstNode(Identifier))
		{
			return;
		}
		ReportGlitch(Scope, Identifier, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Unexpected module.");
		SetNotType(Result, "module identifier");
		return;
	}

	const FBuiltInDefinition& BuiltIn = *Definition.BuiltIn.Get();
	if (BuiltIn.Kind != EDefinitionKind::TypeAlias)
	{
		// TODO: a built-in class. Each is an attribute class: a type (CClass::GetTypeType), but not of data or of an element (ValidateNonAttributeType)
		// TODO: with it, an attribute that is a value of such a class, as data typed `predicts`, is not handled (AnalyzeTypeAttribute, AttributeValidationQueries.cpp)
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
	AnalyzeTypeTypes(Context, Project, Scope, *Former.GetInnerTypeAst(), Element);
	if (Element.Kind != ETypeExpressionKind::IsType)
	{
		// Not handled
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
		// An error, which AnalyzeMapTypeFormer reports
		return nullptr;
	}
	return &*Former.KeyTypeAsts()[0];
}

// Whether the comparability of Type reads the members of a struct, or the super types or the attributes of a class or
// interface, which the legacy compiler knows when it asks and which may name the type that is being made
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static bool ReadsOtherDefinitions(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type)
{
	if (FindUnknownBound(Relation.Function, Type) != nullptr)
	{
		return false;
	}

	const FType& NormalType = *GetNormalType(Type).Get();
	switch (NormalType.Kind)
	{
	case ETypeKind::Class:
	{
		// A built-in class has no kind here, and the class of a parametric type has the attributes of its function
		const TQueryHandle<FDefinition>& Declaration = NormalType.As<FClassType>()->Definition.Declaration;
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		const VerseInc::CExprMacroCall* MacroCall = Declaration.IsNullOrEmpty() || Declaration.Get()->Kind == EDeclarationKind::Function ? nullptr
			: GetClassMacroCall(Relation.Context, *Declaration.Get(), ClassKind);
		if (MacroCall == nullptr || ClassKind == EClassDefinitionKind::Struct || MacroCall->Clauses().Num() != 1)
		{
			return true;
		}

		// With no super type list and no attribute it is not comparable
		const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Declaration.Get()->Node.Get());
		return MacroCall->Name()->HasAttributes() || DefinitionNode.HasAttributes() || (DefinitionNode.Element() && DefinitionNode.Element()->HasAttributes());
	}
	case ETypeKind::Array:
		return ReadsOtherDefinitions(Relation, NormalType.As<FArrayType>()->InnerType);
	case ETypeKind::Map:
		return ReadsOtherDefinitions(Relation, NormalType.As<FMapType>()->KeyType) || ReadsOtherDefinitions(Relation, NormalType.As<FMapType>()->ValueType);
	case ETypeKind::Option:
		return ReadsOtherDefinitions(Relation, NormalType.As<FOptionType>()->ValueType);
	case ETypeKind::Tuple:
		for (const TQueryHandle<FType>& Element : NormalType.As<FTupleType>()->Elements)
		{
			if (ReadsOtherDefinitions(Relation, Element))
			{
				return true;
			}
		}
		return false;
	case ETypeKind::Variable:
		return true;
	default:
		return false;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

// What ValidateMapKeyType of the legacy compiler reports of KeyType by. False where the check is not made.
static bool GetMapKeyComparability(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const TQueryHandle<FType>& KeyType, EComparability& OutComparability)
{
	OutComparability = EComparability::ComparableAndHashable;
	if (FindUnknownBound(Scope.Function, KeyType) != nullptr)
	{
		// A type variable whose bound is not known yet: flow types
		return false;
	}

	if (IsUnknownType(KeyType))
	{
		// The type of an expression that is an error: nothing is reported of it
		return true;
	}

	const TQueryHandle<FType> KeyNormalType = GetNormalType(KeyType);
	const uint32 UploadedAtFNVersion = GetUploadedAtFNVersion(*Scope.Scope.Get());
	FTypeRelationContext Relation{Context, Project, UploadedAtFNVersion, Scope.Function};
	if (ReadsOtherDefinitions(Relation, KeyNormalType))
	{
		// TODO: a key that is, or is made of, a struct, a class or interface with a super type list or an attribute, or a type
		// variable. The check's home is a validation made after the types exist, as the Deferred_ValidateAttributes task it
		// is in the legacy compiler.
		return false;
	}

	if (!GetComparability(Relation, KeyNormalType, OutComparability))
	{
		return false;
	}
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::OptionTypeDoesntIgnoreValueHashability(UploadedAtFNVersion) && KeyNormalType.Get()->Kind == ETypeKind::Option)
	{
		// TODO: before 31.00 an option was hashable where its value was comparable
		return false;
	}
	return true;
}

bool IsMapKeyTypeChecked(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const TQueryHandle<FType>& KeyType)
{
	EComparability Comparability = EComparability::Incomparable;
	return GetMapKeyComparability(Context, Project, Scope, KeyType, Comparability);
}

// As ValidateMapKeyType of the legacy compiler for the key type a map type former names
static void ValidateMapKeyType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const TQueryHandle<FType>& KeyType, const VerseInc::CExpressionBase& ErrorNode)
{
	EComparability Comparability = EComparability::Incomparable;
	if (Scope.Glitches == nullptr || !GetMapKeyComparability(Context, Project, Scope, KeyType, Comparability))
	{
		// Nothing is reported here, or the check is not made
		return;
	}

	switch (Comparability)
	{
	case EComparability::Incomparable:
		ReportGlitch(Scope, ErrorNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
			uLang::CUTF8String("'%s' cannot be used as the type of map keys because it is not comparable for equality.", AsCode(Context, *KeyType.Get()).AsCString()));
		break;
	case EComparability::Comparable:
		ReportGlitch(Scope, ErrorNode, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			uLang::CUTF8String("Use of '%s' as a map key is not yet implemented.", AsCode(Context, *KeyType.Get()).AsCString()));
		break;
	case EComparability::ComparableAndHashable:
		break;
	}
}

static void AnalyzeMapTypeFormer(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprMapTypeFormer& Former, FTypeExpression& Result)
{
	const VerseInc::CExpressionBase* KeyType = GetMapKeyType(Former);
	if (KeyType == nullptr)
	{
		// The former is an error
		ReportGlitch(Scope, Former, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument, "Map type constructor expects exactly one key type argument");
		SetUnknownType(Context, Result);
		return;
	}

	FTypeExpression Key;
	AnalyzeTypeTypes(Context, Project, Scope, *KeyType, Key);

	FTypeExpression Value;
	AnalyzeTypeTypes(Context, Project, Scope, *Former.ValueTypeAst(), Value);

	if (Key.Kind != ETypeExpressionKind::IsType || Value.Kind != ETypeExpressionKind::IsType)
	{
		// Not handled
		return;
	}

	// TODO: an attribute class is not a type of key or value (ValidateNonAttributeType)
	ValidateMapKeyType(Context, Project, Scope, Key.NegativeType, *KeyType);
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(MapTypeQuery, Key.NegativeType, Value.NegativeType, false);
	Result.PositiveType = Context.Execute(MapTypeQuery, Key.PositiveType, Value.PositiveType, false);
}

static void AnalyzeOptionTypeFormer(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprOptionTypeFormer& Former, FTypeExpression& Result)
{
	const VerseInc::CExpressionBase& ValueNode = *Former.GetInnerTypeAst();
	FTypeExpression Value;
	AnalyzeTypeExpression(Context, Project, Scope, ValueNode, Value);
	if (Value.Kind == ETypeExpressionKind::NotType)
	{
		if (!HasVstNode(GetPlacedExpression(ValueNode)))
		{
			// TODO: an expression with no Vst node of its own
			return;
		}
		if (!Value.Definition.Identity.IsZero() && (Value.Definition.Get()->Kind == EDeclarationKind::Data || Value.Definition.Get()->Kind == EDeclarationKind::Parameter))
		{
			// As LSA:15135-15146: the data takes the former's place, and what reads it there reports that it is no type
			ReportGlitch(Scope, GetPlacedExpression(ValueNode), VerseLegacy::EDiagnostic::ErrSemantic_NamedOrOptNonType,
				uLang::CUTF8String("Either `%s` should be a type or it is mistakenly a `?named` argument without a `:= Value`. Also note that parameters variables do not need to be named with a `?` in their function body.",
					Value.Definition.Get()->Name.AsCString()));
			Result = MoveTemp(Value);
			return;
		}
		if (Scope.Glitches != nullptr)
		{
			ReportExpectedType(*Scope.Glitches, ValueNode, Value);
		}
		SetUnknownType(Context, Value);
	}
	if (Value.Kind != ETypeExpressionKind::IsType)
	{
		// Not handled
		return;
	}

	// TODO: an attribute class is not a type of value (ValidateNonAttributeType)
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(OptionTypeQuery, Value.NegativeType);
	Result.PositiveType = Context.Execute(OptionTypeQuery, Value.PositiveType);
}

static void AnalyzeTupleType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation, FTypeExpression& Result)
{
	if (Invocation._CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets)
	{
		// The type is made anyway
		ReportGlitch(Scope, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleFailure, "Tuple type uses round brackets / parentheses `tuple(..)` rather than square `[]` or curly `{}` brackets.");
	}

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

	// Every element is analyzed, for what each reports
	bool bHandled = true;
	FTypeList NegativeTypes;
	FTypeList PositiveTypes;
	for (const VerseInc::CExpressionBase* ElementNode : ElementNodes)
	{
		FTypeExpression Element;
		AnalyzeTypeTypes(Context, Project, Scope, *ElementNode, Element);
		bHandled = bHandled && Element.Kind == ETypeExpressionKind::IsType;
		NegativeTypes.Types.Add(Element.NegativeType);
		PositiveTypes.Types.Add(Element.PositiveType);
	}
	if (!bHandled)
	{
		return;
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

bool GetEffectsFromAttributes(const FScope& Scope, const VerseInc::CExpressionBase& Attributed, const FBuiltInTable& Table, const FEffectSet& DefaultEffects, FGlitchList* Glitches, FEffectSet& OutEffects)
{
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::DecidesEffectNoLongerImpliesComputes(GetUploadedAtFNVersion(Scope)))
	{
		// TODO: a package uploaded before 31.00, where `decides` sets what `computes` does too (_EffectDescriptorTable_Pre3100)
		return false;
	}

	// As FindAllAttributeIdentifiersHack: the first effect class each attribute is the name of
	TArray<TQueryHandle<FBuiltInDefinition>> EffectClasses;
	TArray<const VerseInc::CExpressionBase*> EffectAttributes;
	for (const VerseInc::SAttribute& Attribute : Attributed._Attributes)
	{
		for (const FEffectDescriptor& Descriptor : Table.EffectDescriptorTable)
		{
			if (IsAttributeHack(Attribute, Descriptor.Class.Get()->Name))
			{
				EffectClasses.Add(Descriptor.Class);
				EffectAttributes.Add(Attribute._Expression.Get());
				break;
			}
		}
	}

	// An effect that is there twice, for each two of them. The set is made anyway.
	if (Glitches != nullptr)
	{
		for (int32 I = 0; I < EffectClasses.Num(); ++I)
		{
			for (int32 J = I + 1; J < EffectClasses.Num(); ++J)
			{
				if (EffectClasses[I] == EffectClasses[J])
				{
					ReportGlitch(*Glitches, *EffectAttributes[I], VerseLegacy::EDiagnostic::ErrSemantic_InvalidEffectDeclaration,
						uLang::CUTF8String("Redundant effect attribute <%s>", EffectClasses[I].Get()->Name.AsCString()));
				}
			}
		}
	}

	FConvertEffectClassesError Error;
	const TOptional<FEffectSet> Effects = ConvertEffectClassesToEffectSet(Table, EffectClasses, DefaultEffects, &Error);
	if (!Effects.IsSet())
	{
		// Only the first two that may not be used together, and the set that is made anyway
		if (Glitches != nullptr)
		{
			ReportGlitch(*Glitches, Attributed, VerseLegacy::EDiagnostic::ErrSemantic_InvalidEffectDeclaration,
				uLang::CUTF8String("Effect attribute <%s> cannot be combined with <%s>", Error.First.Get()->Name.AsCString(), Error.Second.Get()->Name.AsCString()));
		}
		OutEffects = Error.ResultSet;
		return true;
	}
	OutEffects = Effects.GetValue();

	return true;
}

void ReportGlitch(const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node, VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message)
{
	// TODO: a node with no Vst node of its own, which the legacy compiler reports on the node it is analyzing (_Context._VstNode)
	if (Scope.Glitches != nullptr && !Node.GetMappedVstNode().Member.IsNullOrEmpty())
	{
		ReportGlitch(*Scope.Glitches, Node, Id, MoveTemp(Message));
	}
}

void ReportExpectedType(FGlitchList& Glitches, const VerseInc::CExpressionBase& Node, const FTypeExpression& TypeExpression)
{
	check(TypeExpression.Kind == ETypeExpressionKind::NotType);
	const VerseInc::CExpressionBase& Placed = GetPlacedExpression(Node);
	if (!Placed.GetMappedVstNode().Member.IsNullOrEmpty())
	{
		ReportGlitch(Glitches, Placed, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedType, uLang::CUTF8String("Expected a type, got %s instead.", TypeExpression.ErrorDesc.AsCString()));
	}
}

void AnalyzeTypeTypes(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node, FTypeExpression& Result)
{
	AnalyzeTypeExpression(Context, Project, Scope, Node, Result);
	if (Result.Kind == ETypeExpressionKind::NotType)
	{
		if (Scope.Glitches != nullptr)
		{
			ReportExpectedType(*Scope.Glitches, Node, Result);
		}
		SetUnknownType(Context, Result);
	}
}

// As AnalyzeNumberLiteral, AnalyzeCharLiteral and AnalyzeStringLiteral of the legacy compiler, for a literal in type position
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static void AnalyzeTypeLiteral(const VerseInc::CExpressionBase& Node, FTypeExpression& Result)
{
	switch (Node.GetNodeType())
	{
	case VerseInc::EAstNodeType::Literal_Number:
	{
		const VerseInc::CExprNumber& Number = static_cast<const VerseInc::CExprNumber&>(Node);
		if (Number._bIsFloat ? (Number._FloatFormat != VerseInc::CExprNumber::EFloatFormat::F64 || Number._bFloatOutOfRange) : (Number._bOverflowed || Number._Magnitude > static_cast<uint64>(MAX_int64)))
		{
			// TODO: the errors of a number literal, which is then an error (AnalyzeNumberLiteral): the glitches of expressions
			return;
		}
		SetNotType(Result, Number._bIsFloat ? "float literal" : "integer literal");
		break;
	}
	case VerseInc::EAstNodeType::Literal_Char:
		SetNotType(Result, "char literal");
		break;
	case VerseInc::EAstNodeType::Literal_String:
		SetNotType(Result, "string literal");
		break;
	default:
		break;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

// As AnalyzeArrow of the legacy compiler
static void AnalyzeArrow(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprArrow& Arrow, FTypeExpression& Result)
{
	FTypeExpression Domain;
	AnalyzeTypeTypes(Context, Project, Scope, *Arrow.Domain(), Domain);

	FTypeExpression Range;
	AnalyzeTypeTypes(Context, Project, Scope, *Arrow.Range(), Range);

	if (Domain.Kind != ETypeExpressionKind::IsType || Range.Kind != ETypeExpressionKind::IsType)
	{
		// Not handled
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
		// function declarations and 'where' clauses." (AnalyzeMacroCall_Type), unless what AnalyzeDefinition makes of it is an
		// error; `var F()` is ErrSemantic_Unimplemented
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
		// A body is an error, which AnalyzeFunctionType reports.
		// TODO: with no return type it is a parametric type, which returns a flow type.
		return false;
	}
	return true;
}

// The function with no body of `type{_(:int)<transacts>:int}`
static void AnalyzeFunctionType(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition, FTypeExpression& Result)
{
	if (!IsFunctionTypeDefinition(Context, Definition))
	{
		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation && Definition.ValueDomain() && Definition.Value() && !Definition.HasAttributes())
		{
			const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(*Element);
			const VerseInc::CExpressionBase* Callee = Invocation.GetCallee().Get();
			if (Callee != nullptr && Callee->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && !Callee->HasAttributes()
				&& !static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee).Context() && !static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee).Qualifier()
				&& Invocation._CallsiteBracketStyle != VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets)
			{
				// As AnalyzeMacroCall_Type: a function with a body
				// TODO: the type, which is the function's all the same, and what the analysis of its signature and body reports
				ReportGlitch(Scope, Definition, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "`type` does not yet support function definitions with a body");
			}
		}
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

// What the analysis of the right side of a `where` comes to
enum class EWhereRange : uint8
{
	NotHandled,

	// Reported: the `where` is an error (ReplaceWhereWithError)
	Error,

	Range,
};

// As NotRange of AnalyzeWhere and of what it calls (LSA:12198-12202): the glitch of a `where` that is no range of numbers
static EWhereRange ReportNotRange(const FTypeExpressionScope& Scope, const VerseInc::CExprWhere& Where, const char* WhereContext)
{
	ReportGlitch(Scope, Where, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
		uLang::CUTF8String("The 'where' operator is limited to numeric range-like clauses with literal bounds. e.g. `type{X:int where 0 <= X, X < 256}` or `type{X:int where X > 0}`. %s", WhereContext));
	return EWhereRange::Error;
}

// Of an operand of a comparison of a `where`: the number literal it is, with each `-` on it, null if it is none
static const VerseInc::CExprNumber* GetWhereNumber(const VerseInc::CExpressionBase& Operand, bool& bOutNegative)
{
	// A `-` on a number literal folds into it (AnalyzeUnaryArithmetic)
	const VerseInc::CExpressionBase* Immediate = &Operand;
	bOutNegative = false;
	while (Immediate->GetNodeType() == VerseInc::EAstNodeType::Invoke_UnaryArithmetic)
	{
		bOutNegative = !bOutNegative;
		Immediate = static_cast<const VerseInc::CExprUnaryArithmetic&>(*Immediate).Operand().Get();
	}
	return Immediate->GetNodeType() == VerseInc::EAstNodeType::Literal_Number ? static_cast<const VerseInc::CExprNumber*>(Immediate) : nullptr;
}

// What an operand of a comparison of a `where` is once the legacy compiler has analyzed it as an expression
enum class EWhereOperand : uint8
{
	NotHandled,

	// The definition on the left of the `where`
	Definition,

	// A number literal, with each `-` on it
	Number,

	// `Inf`, with or without a `-`
	Inf,

	// Data that is neither, with nothing reported of it
	OtherData,
};

// Operand as AnalyzeAndExtractWhereBound reads it after its analysis (LSA:12243-12253): the literal of a number, whether an
// `Inf` or a number is negated
static EWhereOperand GetWhereOperand(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Operand, const uLang::CUTF8String& Name,
	const VerseInc::CExprNumber*& OutNumber, bool& bOutNegative)
{
	OutNumber = GetWhereNumber(Operand, bOutNegative);
	if (OutNumber != nullptr)
	{
		// TODO: the errors of a number literal (AnalyzeNumberLiteral), WarnSemantic_DeprecatedOctalLiteral among them
		const bool bValid = OutNumber->_bIsFloat ? (OutNumber->_FloatFormat == VerseInc::CExprNumber::EFloatFormat::F64 && !OutNumber->_bFloatOutOfRange)
			: (!OutNumber->_bOverflowed && OutNumber->_Magnitude <= static_cast<uint64>(MAX_int64) + (bOutNegative ? 1 : 0));
		return bValid ? EWhereOperand::Number : EWhereOperand::NotHandled;
	}

	// One `-` on a name (IsInf, LSA:12213-12217)
	const VerseInc::CExpressionBase* Named = &Operand;
	bOutNegative = Named->GetNodeType() == VerseInc::EAstNodeType::Invoke_UnaryArithmetic;
	if (bOutNegative)
	{
		Named = static_cast<const VerseInc::CExprUnaryArithmetic&>(*Named).Operand().Get();
	}
	if (Named->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Named->HasAttributes())
	{
		// TODO: any other expression, which is ErrSemantic_Unimplemented after what its own analysis reports. Waits for
		// expressions in a type position.
		return EWhereOperand::NotHandled;
	}
	const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Named);
	if (Identifier.Context() || Identifier.Qualifier())
	{
		return EWhereOperand::NotHandled;
	}
	if (VerseInc::IsPlainIdentifier(Identifier, Name))
	{
		return bOutNegative ? EWhereOperand::NotHandled : EWhereOperand::Definition;
	}

	if (GetOverriddenMembers(Context, Scope.Scope, Identifier) != EOverriddenMembers::None)
	{
		// TODO: a member of a class as a bound, which is no number (AnalyzeOverriddenMemberIdentifier)
		return EWhereOperand::NotHandled;
	}
	const FIdentifierLookup Lookup = LookupIdentifier(Context, Scope.Scope, Identifier);
	if (Lookup.Kind != EIdentifierLookupKind::Scope || Lookup.Resolved.Kind != EResolvedKind::Definition)
	{
		return EWhereOperand::NotHandled;
	}
	const FDefinition& Found = *Lookup.Resolved.Definition.Get();
	if (IsBuiltIn(Found))
	{
		// `Inf` and `NaN`, floats
		const FBuiltInDefinition& BuiltIn = *Found.BuiltIn.Get();
		if (BuiltIn.Kind != EDefinitionKind::Data)
		{
			return EWhereOperand::NotHandled;
		}
		if (BuiltIn.Name == Context.GetQueryData<FTypeExpressionWords>()->InfName)
		{
			return EWhereOperand::Inf;
		}
		return bOutNegative ? EWhereOperand::NotHandled : EWhereOperand::OtherData;
	}
	if (bOutNegative || !IsSourceMember(Found) || Found.Kind != EDeclarationKind::Data || GetDataUse(Context, Project, Scope, Lookup.Resolved.Definition) != EDataUse::HasType)
	{
		// TODO: what the analysis of the name reports: the call of the operator of a negated name, the glitches of the Data
		// case of a member of a class, a `var`, a parameter and data that is initialized later or has no type yet, and of
		// any other definition its own. Waits for expressions in a type position.
		return EWhereOperand::NotHandled;
	}
	return EWhereOperand::OtherData;
}

// One comparison of a `where` as `Name <op> <bound>`, as AnalyzeWhereRhsExpressions and AnalyzeAndExtractWhereBound of the
// legacy compiler. The bound is the literal and whether it is negated, or of a float with no literal an infinity.
static EWhereRange GetWhereBound(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprWhere& Where, const VerseInc::CExpressionBase& Clause, const uLang::CUTF8String& Name,
	bool bFloat, VerseInc::CExprComparison::EOp& OutComparator, const VerseInc::CExprNumber*& OutNumber, bool& bOutNegative)
{
	if (Clause.GetNodeType() != VerseInc::EAstNodeType::Invoke_Comparison)
	{
		return ReportNotRange(Scope, Where, "A clause in the right hand side of the `where` is not a comparison");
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

	// Both operands are analyzed as expressions before either is looked at (LSA:12243-12253)
	const VerseInc::CExprNumber* IdentifierNumber = nullptr;
	bool bIdentifierNegative = false;
	const EWhereOperand IdentifierKind = GetWhereOperand(Context, Project, Scope, *Identifier, Name, IdentifierNumber, bIdentifierNegative);
	const EWhereOperand ImmediateKind = GetWhereOperand(Context, Project, Scope, *Immediate, Name, OutNumber, bOutNegative);
	if (IdentifierKind == EWhereOperand::NotHandled || ImmediateKind == EWhereOperand::NotHandled)
	{
		return EWhereRange::NotHandled;
	}

	// IsInf holds of the bound of a float alone
	if (bFloat && IdentifierKind == EWhereOperand::Inf)
	{
		if (ImmediateKind != EWhereOperand::Definition)
		{
			return ReportNotRange(Scope, Where, "Right hand side of 'where' refers to a definition that is not the one on the left side.");
		}
		OutComparator = VerseLegacy::Verse::Vst::BinaryCompareOpFlip(OutComparator);
		OutNumber = nullptr;
		bOutNegative = bIdentifierNegative;
		return EWhereRange::Range;
	}
	if (IdentifierKind != EWhereOperand::Definition)
	{
		return ReportNotRange(Scope, Where, "Right hand side of 'where' refers to a definition that is not the one on the left side.");
	}
	if (ImmediateKind == EWhereOperand::Number || (bFloat && ImmediateKind == EWhereOperand::Inf))
	{
		return EWhereRange::Range;
	}
	return ReportNotRange(Scope, Where, "Clause had non-literal, non-`Inf` number as part of a sub-expression");
}

PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
// The range of ints the comparisons of a `where` leave, as the int case of AnalyzeWhere of the legacy compiler
static EWhereRange AnalyzeIntRange(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprWhere& Where, const uLang::CUTF8String& Name, TQueryHandle<FType>& OutType)
{
	using EComparator = VerseInc::CExprComparison::EOp;

	FIntBound Min;
	FIntBound Max;
	for (const uLang::TSPtr<VerseInc::CExpressionBase>& Clause : Where.Rhs())
	{
		EComparator Comparator;
		const VerseInc::CExprNumber* Number = nullptr;
		bool bNegative = false;
		const EWhereRange Bounded = GetWhereBound(Context, Project, Scope, Where, *Clause, Name, false, Comparator, Number, bNegative);
		if (Bounded != EWhereRange::Range)
		{
			return Bounded;
		}
		if (Number->_bIsFloat)
		{
			return ReportNotRange(Scope, Where, "Right side of 'where' is comparing an int to a floating point literal");
		}

		int64 Bound = static_cast<int64>(bNegative ? ~Number->_Magnitude + 1 : Number->_Magnitude);
		switch (Comparator)
		{
		case EComparator::lt:
			if (Bound == MIN_int64)
			{
				ReportGlitch(Scope, Where, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
					"ints are currently only 64-bit so it's not possible for an int to be strictly less than the minimum int64");
				return EWhereRange::Error;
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
				ReportGlitch(Scope, Where, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
					"ints are currently only 64-bit so it's not possible for an int to be strictly greater than the maximum int64");
				return EWhereRange::Error;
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
			return ReportNotRange(Scope, Where, "A comparison in the rhs is not one of <, <=, >, >=.");
		}
	}

	OutType = Context.Execute(IntTypeQuery, Min, Max);
	return EWhereRange::Range;
}

// As AnalyzeIntRange, for the float case
static EWhereRange AnalyzeFloatRange(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprWhere& Where, const uLang::CUTF8String& Name, TQueryHandle<FType>& OutType)
{
	using EComparator = VerseInc::CExprComparison::EOp;

	double Min = -std::numeric_limits<double>::infinity();
	double Max = std::numeric_limits<double>::infinity();
	for (const uLang::TSPtr<VerseInc::CExpressionBase>& Clause : Where.Rhs())
	{
		EComparator Comparator;
		const VerseInc::CExprNumber* Number = nullptr;
		bool bNegative = false;
		const EWhereRange Bounded = GetWhereBound(Context, Project, Scope, Where, *Clause, Name, true, Comparator, Number, bNegative);
		if (Bounded != EWhereRange::Range)
		{
			return Bounded;
		}
		if (Number != nullptr && !Number->_bIsFloat)
		{
			return ReportNotRange(Scope, Where, "Right side of 'where' is comparing an float to an integer literal");
		}

		// A bound with no literal is `Inf`. The bounds are inclusive: next to an infinity is the greatest float, and the
		// zero is the one away from the side the bound moves to, as zeros are not told apart.
		const double Infinity = std::numeric_limits<double>::infinity();
		double Bound = Number == nullptr ? Infinity : Number->_FloatValue;
		Bound = bNegative ? -Bound : Bound;
		switch (Comparator)
		{
		case EComparator::lt:
			if (Bound == -Infinity)
			{
				// TODO: ErrSemantic_Unimplemented, "It's not possible for a float to be strictly less than negative infinity".
				// The legacy compiler replaces the `where` alone and leaves its definition with no Ast node and the
				// identifiers of its value domain unresolved (LSA:12468-12472). What the queries make of that node is open.
				return EWhereRange::NotHandled;
			}
			Bound = Bound == Infinity ? std::numeric_limits<double>::max() : std::nexttoward(Bound != 0.0 ? Bound : -0.0, -Infinity);
			[[fallthrough]];
		case EComparator::lteq:
			Max = Max <= Bound ? Max : Bound;
			break;
		case EComparator::gt:
			if (Bound == Infinity)
			{
				// TODO: ErrSemantic_Unimplemented, "It's not possible for a float to be strictly greater than infinity", as above
				// (LSA:12491-12495)
				return EWhereRange::NotHandled;
			}
			Bound = Bound == -Infinity ? -std::numeric_limits<double>::max() : std::nexttoward(Bound != 0.0 ? Bound : 0.0, Infinity);
			[[fallthrough]];
		case EComparator::gteq:
			Min = Min >= Bound ? Min : Bound;
			break;
		default:
			return ReportNotRange(Scope, Where, "A comparison in the rhs is not one of <, <=, >, >=.");
		}
	}

	OutType = Context.Execute(FloatTypeQuery, GetFloatTypeBound(Min), GetFloatTypeBound(Max));
	return EWhereRange::Range;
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
	if (GetOverriddenMembers(Context, Scope.Scope, Name).Kind != EOverriddenMembers::None || !FoundNothing(LookupName(Context, Scope.Scope, Name)))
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

	if (Where.GetMappedVstNode().Member.IsNullOrEmpty())
	{
		// TODO: a `where` with no Vst node of its own, which an error is reported on
		return;
	}

	// As GetFunctionTypes in the type of the definition (LSA:21789): what is no type is reported, and is the unknown type
	FTypeExpression ValueDomain;
	AnalyzeTypeTypes(Context, Project, Scope, *Definition.ValueDomain(), ValueDomain);
	if (ValueDomain.Kind != ETypeExpressionKind::IsType)
	{
		// Not handled
		return;
	}

	// The bounds start from no bound, not from those of the definition's type
	const ETypeKind LhsKind = FindUnknownBound(Scope.Function, ValueDomain.PositiveType) != nullptr ? ETypeKind::Variable : GetNormalType(ValueDomain.PositiveType).Get()->Kind;
	TQueryHandle<FType> Type;
	if (LhsKind != ETypeKind::Int && LhsKind != ETypeKind::Float)
	{
		// The `where` is an error (ReplaceWhereWithError)
		ReportGlitch(Scope, Where, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
			"The 'where' operator is only supported in function parameter definitions, or as a range-like condition on numerics");
		SetUnknownType(Context, Result);
		return;
	}
	const EWhereRange Range = LhsKind == ETypeKind::Int ? AnalyzeIntRange(Context, Project, Scope, Where, Name, Type) : AnalyzeFloatRange(Context, Project, Scope, Where, Name, Type);
	if (Range != EWhereRange::Range)
	{
		if (Range == EWhereRange::Error)
		{
			SetUnknownType(Context, Result);
		}
		return;
	}

	// One type for both (AnalyzeMacroCall_Type)
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Type;
	Result.PositiveType = Type;
}

bool IsTypeMacroCall(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall)
{
	return VerseInc::IsPlainIdentifier(*MacroCall.Name(), Context.GetQueryData<FTypeFormerWords>()->TypeMacro);
}

const VerseInc::CExpressionBase* GetTypeMacroValue(IQueryContext& Context, const VerseInc::CExprMacroCall& MacroCall)
{
	if (!IsTypeMacroCall(Context, MacroCall) || MacroCall.Name()->HasAttributes())
	{
		// TODO: a macro whose name is a type, `c{..}`, and every other macro (AnalyzeMacroCall).
		// Attributes on `type` are an error (MaybeAppendAttributesNotAllowedError): of the value of a type alias
		// DefinitionAttributeGlitchesQuery reports them.
		return nullptr;
	}

	if (!VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1))
	{
		return nullptr;
	}
	const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[0];
	if (Clause.Exprs().Num() != 1)
	{
		// An error, which AnalyzeTypeMacro reports
		return nullptr;
	}
	return Clause.Exprs()[0].Get();
}

// As AnalyzeMacroCall_Class, AnalyzeMacroCall_Enum, AnalyzeMacroCall_Union and AnalyzeMacroCall_Module of the legacy compiler,
// of Macro where a type is written: it is not the value of a definition
static void AnalyzeDefinitionMacro(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprMacroCall& MacroCall, EDefinitionMacro Macro, FTypeExpression& Result)
{
	const bool bClass = Macro == EDefinitionMacro::Class || Macro == EDefinitionMacro::Struct || Macro == EDefinitionMacro::Interface;
	if (!VerseInc::ValidateMacroForm(MacroCall, bClass ? VerseInc::ESimpleMacroForm::m1m2 : VerseInc::ESimpleMacroForm::m1)
		|| (Macro == EDefinitionMacro::Module && MacroCall.Name()->HasAttributes()))
	{
		// TODO: what ValidateMacroForm reports of a macro of another form (LSA:4553-4622), and ErrSemantic_AttributeNotAllowed
		// of an attribute on the name of `module` (LSA:20458)
		return;
	}

	// Require that the MacroCall occurs directly as the Value subexpression of a Definition node: the macro call is an error
	ReportGlitch(Scope, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_NominalTypeInAnonymousContext);
	SetUnknownType(Context, Result);
}

// As AnalyzeMacroCall_Type of the legacy compiler: `type{..}`
PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
static void AnalyzeTypeMacro(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprMacroCall& MacroCall, FTypeExpression& Result)
{
	const EDefinitionMacro DefinitionMacro = GetDefinitionMacro(Context, MacroCall);
	if (DefinitionMacro != EDefinitionMacro::None)
	{
		AnalyzeDefinitionMacro(Context, Scope, MacroCall, DefinitionMacro, Result);
		return;
	}

	const VerseInc::CExpressionBase* AbstractValueOrNull = GetTypeMacroValue(Context, MacroCall);
	if (AbstractValueOrNull == nullptr)
	{
		if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), Context.GetQueryData<FTypeFormerWords>()->TypeMacro) && !MacroCall.Name()->HasAttributes()
			&& VerseInc::ValidateMacroForm(MacroCall, VerseInc::ESimpleMacroForm::m1))
		{
			// The macro call is an error
			ReportGlitch(Scope, MacroCall, VerseLegacy::EDiagnostic::ErrSemantic_MalformedMacro, "`type` clause must contain a single expression.");
			SetUnknownType(Context, Result);
		}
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
	case VerseInc::EAstNodeType::Identifier_Unresolved:
	case VerseInc::EAstNodeType::Literal_Number:
	case VerseInc::EAstNodeType::Literal_Char:
	case VerseInc::EAstNodeType::Literal_String:
	{
		// A value that is no error, a type too, is reported, and the macro call is an error.
		// The legacy compiler analyzes it as a value in a scope of the `type`: of a literal and of a name that is no parameter or
		// type variable that is the same.
		if (AbstractValue.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// No member of a class is one of a function (GetOverriddenMembers)
			const VerseInc::CExprIdentifierUnresolved& ValueIdentifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(AbstractValue);
			const FIdentifierLookup Lookup = GetOverriddenMembers(Context, Scope.Scope, ValueIdentifier) == EOverriddenMembers::None
				? LookupIdentifier(Context, Scope.Scope, ValueIdentifier) : FIdentifierLookup();
			if (Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::Definition && IsFunctionMember(*Lookup.Resolved.Definition.Get()))
			{
				// TODO: a parameter or type variable of the function, which as a value is not constrained to `type` (MaybeFunctionTypes)
				break;
			}
		}
		FTypeExpression Value;
		AnalyzeTypeExpression(Context, Project, Scope, AbstractValue, Value);
		const bool bUnknown = Value.Kind == ETypeExpressionKind::IsType && Value.PositiveType == Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
		if (Value.Kind == ETypeExpressionKind::NotHandled || bUnknown)
		{
			// TODO: what is not handled; an error is not reported again
			break;
		}
		// TODO: what the value's analysis reports beside it: WarnSemantic_UseOfDeprecatedDefinition of a name, WarnSemantic_DeprecatedOctalLiteral
		ReportGlitch(Scope, AbstractValue, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "type does not yet support subexpressions other than function declarations and 'where' clauses.");
		SetUnknownType(Context, Result);
		break;
	}
	default:
		// TODO: ErrSemantic_Unsupported, "type does not yet support subexpressions other than function declarations and 'where' clauses.",
		// of every other expression that is no error: the analysis of expressions
		break;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

// As AnalyzeSubtype of the legacy compiler: `subtype(t)` and those with constraints, as `castable_subtype(t)`
static void AnalyzeSubtype(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation, Verse::ETypeConstraintFlags ConstraintFlags, FTypeExpression& Result)
{
	const bool bCastable = EnumHasAnyFlags(ConstraintFlags, Verse::ETypeConstraintFlags::Castable);
	const bool bConcrete = EnumHasAnyFlags(ConstraintFlags, Verse::ETypeConstraintFlags::Concrete);
	if (Invocation._CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets)
	{
		// As GetConstraintTypeAsCString. The type is made anyway.
		const char* Keyword = bCastable ? (bConcrete ? "castable_concrete_subtype" : "castable_subtype") : (bConcrete ? "concrete_subtype" : "subtype");
		ReportGlitch(Scope, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleFailure,
			uLang::CUTF8String("`%s` uses round brackets / parentheses `%s(..)` rather than square or curly brackets.", Keyword, Keyword));
	}

	FTypeExpression Inner;
	AnalyzeTypeTypes(Context, Project, Scope, *Invocation.GetArgument(), Inner);
	if (Inner.Kind != ETypeExpressionKind::IsType)
	{
		// Not handled
		return;
	}

	// TODO: ErrSemantic_IncompatibleArgument for an attribute class, "expects its argument to be a class" (IsAttributeType)
	// As IsValidCastableSubtypeArgument and IsValidConcreteSubtypeArgument, of what is no error. The type is made anyway.
	if ((bCastable || bConcrete) && FindUnknownBound(Scope.Function, Inner.NegativeType) == nullptr)
	{
		const FType& NormalType = *GetNormalType(Inner.NegativeType).Get();
		const ETypeKind Kind = NormalType.Kind;
		if (Kind == ETypeKind::Variable)
		{
			// TODO: a type variable is what its bound is (StripTypeVariables)
		}
		else if (Kind != ETypeKind::Unknown)
		{
			const bool bClass = Kind == ETypeKind::Class || Kind == ETypeKind::Any || Kind == ETypeKind::False;
			if (bCastable && !bClass)
			{
				ReportGlitch(Scope, *Invocation.GetArgument(), VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
					uLang::CUTF8String("castable_subtype argument `%s` must be a class or interface type.", AsCode(Context, NormalType).AsCString()));
			}
			if (bConcrete && !bClass && Kind != ETypeKind::Comparable)
			{
				ReportGlitch(Scope, *Invocation.GetArgument(), VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
					uLang::CUTF8String("concrete_subtype argument `%s` must be a class or interface type.", AsCode(Context, NormalType).AsCString()));
			}
		}
	}
	const TQueryHandle<FType> FalseType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
	Result.Kind = ETypeExpressionKind::IsType;
	Result.NegativeType = Context.Execute(TypeTypeQuery, FalseType, Inner.NegativeType, ConstraintFlags);
	Result.PositiveType = Context.Execute(TypeTypeQuery, FalseType, Inner.PositiveType, ConstraintFlags);
}

// As AnalyzeGeneratorTypeFormer of the legacy compiler: `generator(t)`
static void AnalyzeGeneratorTypeFormer(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation, FTypeExpression& Result)
{
	if (Invocation._CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets)
	{
		// The type is made anyway
		ReportGlitch(Scope, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleFailure, "`generator` uses round brackets / parentheses `generator(..)` rather than square or curly brackets.");
	}

	const uint32 UploadedAtFNVersion = GetUploadedAtFNVersion(*Scope.Scope.Get());

	FTypeExpression Element;
	AnalyzeTypeTypes(Context, Project, Scope, *Invocation.GetArgument(), Element);
	if (Element.Kind != ETypeExpressionKind::IsType)
	{
		// Not handled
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
	const FOverriddenMembers Members = GetOverriddenMembers(Context, Scope.Scope, Word);
	if (Members.Kind != EOverriddenMembers::None)
	{
		// A member the scope's package sees is a definition of the name, whichever the override links leave
		return Members.Visible.Num() > 0 ? ETypeFormerCall::None : ETypeFormerCall::NotHandled;
	}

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
static bool InstantiateTypeParameter(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const FFunctionParam& Param, const FTypeExpression& Argument,
	FTypeVariableSubstitutionList& Substitutions)
{
	// What flows into a flow type is met or joined with its child: each a question of its own
	const uint32 UploadedAtFNVersion = GetUploadedAtFNVersion(*Scope.Scope.Get());
	const auto MeetTypes = [&Context, &Project, &Scope, UploadedAtFNVersion](const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
	{
		FTypeRelationContext Relation{Context, Project, UploadedAtFNVersion, Scope.Function};
		return Meet(Relation, Type1, Type2);
	};
	const auto JoinTypes = [&Context, &Project, &Scope, UploadedAtFNVersion](const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2)
	{
		FTypeRelationContext Relation{Context, Project, UploadedAtFNVersion, Scope.Function};
		return Join(Relation, Type1, Type2);
	};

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
	const TQueryHandle<FType> NegativeOfT = MeetTypes(AnyType, Bound->PositiveType);
	const TQueryHandle<FType> PositiveOfT = JoinTypes(FalseType, Bound->NegativeType);
	const TQueryHandle<FType> PositiveOfU = JoinTypes(FalseType, NegativeBound->NegativeType);
	if (NegativeOfT.Identity.IsZero() || PositiveOfT.Identity.IsZero() || PositiveOfU.Identity.IsZero())
	{
		// TODO: what Meet and Join do not handle
		return false;
	}
	const TQueryHandle<FType> NegativeOfU = MeetTypes(AnyType, NegativeOfT);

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
	Substitution.NegativeType = NegativeOfU.Identity.IsZero() || bErrorArgument ? NegativeOfU : MeetTypes(NegativeOfU, Argument.NegativeType);
	Substitution.PositiveType = bErrorArgument ? PositiveOfT : JoinTypes(PositiveOfT, Argument.PositiveType);
	if (Substitution.NegativeType.Identity.IsZero() || Substitution.PositiveType.Identity.IsZero())
	{
		// TODO: what Meet and Join do not handle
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
	const EOverriddenMembers Members = GetOverriddenMembers(Context, Scope.Scope, Identifier);
	if (Members != EOverriddenMembers::None)
	{
		// Methods of which one may override another: a method as the callee, below, whichever of them the override links
		// leave. A link reads the signatures of the methods of the name, and the call may be in one.
		// TODO: any other members of a class (AnalyzeOverriddenMemberIdentifier)
		Call.bMethod = Members == EOverriddenMembers::Methods;
		return Call;
	}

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
		// on an error, ErrSemantic_Unimplemented, "The signature of function `M` depends on itself.". Its signature is not
		// asked for: of `M(X:M(int)):int`, or of two methods that name each other, that is a ring of queries, and
		// GetRingUse does not look for one among the members of a class
		Call.bMethod = true;
		return Call;
	}
	const ERingUse RingUse = GetRingUse(Context, Project, Scope, Resolved.Definition);
	if (RingUse != ERingUse::None)
	{
		// TODO: a ring that has data, and one through the body of a function with no return type (AnalyzeTypeIdentifier)
		Call.bDependsOnItself = RingUse == ERingUse::Closes;
		Call.bRingHasData = RingUse == ERingUse::HasData;
		Call.bRingThroughBody = RingUse == ERingUse::ThroughBody;
		Call.Function = Resolved.Definition;
		return Call;
	}

	const FFunctionSignature& Signature = *Context.Execute(FunctionSignatureQuery, Project, Resolved.Definition).Get();
	if (Signature.Kind != EFunctionSignatureKind::HasSignature || !Signature.bParametricTypeScope)
	{
		// TODO: a function that is not handled, and one that is no type (ErrSemantic_ExpectedType)
		Call.bUsedInBody = Signature.Kind == EFunctionSignatureKind::UsedInBody;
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
		// As Instantiate with no function type (LSA:23816-23826): the callee is an error
		if (ReportSignatureDependsOnItself(Scope, *Call.Function.Get()))
		{
			SetUnknownType(Context, Result);
		}
		return;
	}
	if (!Call.bParametricType)
	{
		return;
	}

	// The callee is a use of the function, as any identifier
	check(Invocation.GetCallee()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved);
	if (!RequireUsableIdentifier(Scope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Invocation.GetCallee()), Call.Function))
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
		if (!InstantiateTypeParameter(Context, Project, Scope, Signature.Params[ParamIndex], ArgumentType, Substitutions))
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
	case VerseInc::EAstNodeType::Literal_Number:
	case VerseInc::EAstNodeType::Literal_Char:
	case VerseInc::EAstNodeType::Literal_String:
		AnalyzeTypeLiteral(Node, Result);
		break;
	default:
		// TODO: every other expression in type position, an operator, a call, a macro, a definition: ErrSemantic_ExpectedType
		// (GetFunctionTypes) after what the analysis of the expression itself reports. That analysis reads the types of the
		// definitions the expression names, signatures of overloads among them: it waits for the ring finder to follow what a
		// value in a type position names.
		break;
	}
}
PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

void TypeExpressionQuery(IQueryContext& Context, TOutputHandle<FTypeExpression> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FScope> Scope, SAstNodeRef Expression)
{
	const VerseInc::CExpressionBase* Node = Expression.Get();
	check(Node != nullptr);

	// Of a member of a class, struct or interface from the class's scope, as AnalyzeMemberDefinitions guards it (LSA:4778-4789)
	FTypeExpression Result;
	FFunctionState ClassFunction;
	FTypeExpressionScope ExpressionScope;
	FGlitchList Glitches;
	if (GetMemberScope(Context, Project, Scope, Expression, ClassFunction, ExpressionScope))
	{
		ExpressionScope.Glitches = &Glitches;
		AnalyzeTypeExpression(Context, Project, ExpressionScope, *Node, Result);
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
