// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/IdentifierQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AttributeArgumentQueries.h"
#include "Compiler/AttributeValidationQueries.h"
#include "Compiler/BodyFunctionQueries.h"
#include "Compiler/BuildQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ControlFlowAnalysis.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionFormAnalysis.h"
#include "Compiler/DefinitionMacroNameAnalysis.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/FunctionBodyQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/Legacy/Parser/ReservedSymbols.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"
#include "Compiler/Legacy/Syntax/VstNode.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypePositionValueQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Algo/StableSort.h"
#include "Containers/Map.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "uLang/Common/Text/VerseStringEscaping.h"

#include <cstring>

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - names are looked up from the scope the member is written in, and the version is of that scope's package
// 3 - a name used in a package with a compat constraint root has that as its reason
// 4 - a member of the body of a `module{..}` is dumped as a member of its own; the body of a `module{..}` definition that gives
//     no part is a definition form
// 5 - the body of a `module{..}` in a package with a compat constraint root has that as its reason
// 6 - the kind of a definition is what GetDefinitionKind says: a `castable_subtype` family or `generator` alias has one
// 7 - no case for a built-in name of several functions: the lookup answers more than one
// 8 - a name in a function's signature is looked up from the function's scope: a parameter or type variable has a line
// 9 - a name of the operand of a `using` has what AnalyzeUsingOperandName says of it; a name used in a scope that a `using`
//     that is not handled adds to has that as its reason
// 10 - an operand of a `using` that is a name the legacy compiler takes before any lookup is a `using` operand
// 11 - a `using` is the member DefinitionQuery says is one
// 12 - the operand of a `using` with attributes is looked up
// 13 - a data definition as the operand of a `using` is the definition, and no error
// 14 - a word of the castable family where no name is looked up has a line that says the legacy side may have none
// 15 - an identifier with a qualifier or a context has what LookupIdentifier says of it, and so has what is on the left of
//      its dot, unless the legacy compiler keeps no node of it
// 16 - a specifier is looked up where it is an access attribute DefinitionAccessLevelQuery reads, of every kind of definition
// 17 - a name of a super type of a class or interface is looked up from the scope SuperTypesQuery analyzes it in; an
//      enumerator has its place; a line has the reason `class scope`
// 18 - a name of which no definition is accessible, or of which that is not handled, has that as its reason; a specifier is
//      looked up as DefinitionAccessLevelQuery looks it up, with a qualifier too
// 19 - a name of which no definition is accessible has that as its resolution, which is compared, and is no reason
// 20 - the value domains of the data members and the signatures of the methods of a class, struct or interface have lines,
//      looked up from the class's scope; the reasons `super type scope`, `class member`, `override` and `extension method`
//      replace `class scope`
// 21 - a method as the callee of a call in a type position is `signature`
// 22 - the members of the class of a parametric type are looked up with what the analysis of the function's parameters says;
//      where its signature is not handled, a type alias and a called function other than itself are `signature`
// 23 - `super` is the super class of the class around a function, and `super` where that is an instance of a parametric type
// 24 - the specifiers of a member of a class, struct or interface have lines, looked up from where DefinitionAccessLevelQuery
//      looks them up: the scope the class is in; those of an enumerator have lines, which are not handled
// 25 - `union` is a built-in macro where the build's settings have unions enabled
// 26 - a line has a kind; the value of a data definition has a line per identifier and one per place of an expression, each
//      `expression`
// 27 - the lines under the value of a data definition have the reason `value`
// 28 - a specifier has what DefinitionAttributesQuery found its name to mean: those of a class or enum macro, of `var` and of
//      an enumerator, and those that say no access level
// 29 - a place under a value that DataDefinitionValueQuery analyzed has the analyzed nodes at it, and under one it reported
//      a glitch of the reason `invalid expression`
// 30 - `invalid expression` only under a value an error is reported of: a warning leaves the analyzed nodes
// 31 - an analyzed character, string or path literal has what the literal says; an identifier of an analyzed value that the
//      analysis kept no node of, the word of a built-in macro, is `unresolved`
// 32 - an identifier under a value an error is reported of has the reason `invalid expression`
// 33 - an identifier under a value that DataDefinitionValueQuery analyzed has what the analyzed node at it means, also
//      under a value an error is reported of; `invalid expression` there is of an identifier no node is at
// 34 - the body of a function has a line per identifier and one per place of an expression, as the value of a data
//      definition, with what FunctionBodyQuery analyzed and else the reason `body`; the right side of the definition, and
//      of each definition under a value or a body, is a place
// 35 - an analyzed call has its brackets and the type that is called, a function identifier whether it is super qualified,
//      and a node that can fail `CanFail`
// 36 - a line that is not handled for an override, for access or for a signature has the guard that declined it as its
//      reason: `override in declaration`, `override link`, `access of enclosing method`, `access in data specifier`,
//      `access in using operand`, `method callee` and `used in its own body`; the last two are of the arguments of the call too
// 37 - the arguments of a call have the reason of a callee that the class of a parametric type declines
// 38 - the value domain of a definition under a value or a body is in type position: a line per identifier and no place,
//      analyzed as a type where the analysis made a local of the definition; the node of a local's definition has the local
// 39 - the value domain of a local is walked as what is under it, as the analysis of the root analyzes it
// 40 - an analyzed assignment has its operator
// 41 - an arithmetic operator and a comparison have their `Op`, a negation what an invocation has
// 42 - a use of an explicit type parameter before its type is analyzed is not handled, `function scope`. Data in type
//      position is an error where the type analysis makes it one, and has the reason `data use` where that does not
//      handle it, as has a definition in a ring of types that has data and a function that is not called in a ring;
//      what is on the left of the dot of data that is initialized later has no line of its own
// 43 - an identifier the analysis makes an error of, of a use that found beside another definition a local written after
//      it, says so
// 44 - a use that closes a ring of types is an error, of a function that is not called too, and any other use in the ring
//      is the definition. A use in a ring through the class of a parametric type has the reason `ring through a body`, in
//      a member of that class too: no alias or call there is declined for the function's signature alone.
// 45 - a name that a module the lookup comes to has a declaration of that may be no definition has the reason
//      `module member`
// 46 - a name on the right of a dot whose context is a value, and `(super:)Name`, are what the analysis makes of them: the
//      member of the class, the interface or the struct the type of the context is, or an error. A line has
//      bInstantiatedType, which only the Legacy side sets
// 47 - every name is looked up as any use (LookupName). An identifier in type position with a name that means members of a
//      class of which one may override another is not looked up, as the type analysis looks none up: `overridden member`,
//      which replaces `override in declaration`
// 48 - a built-in macro that is not called, in type position, has the reason `expression`, whatever a lookup finds of it
// 49 - the nodes of an archetype: the CExprArchetypeInstantiation at the macro call, each argument's CExprDefinition with
//      the data definition of the member it gives, and "CanFail" of each by its arguments and its value. The value domain
//      of an argument is not analyzed as a type: an argument makes no local. An error prints the unknown type, as the
//      CExprError has it.
// 57 - the identifier of a function with type variables prints its instantiated type variables, a negative and a positive
//      type each
// 58 - an identifier whose use the analyses now check is no longer `not handled` (DefinitionUseChecks.h)
// 61 - a use of a type variable of the function whose body it is in is a type variable, and `X?` prints what a call does.
//      The element of a tuple prints "CanFail" by the version of the package.
// 62 - the nodes of a `for`: the CExprIteration at the macro call with the code block of its filters and its body, a
//      range, and the definition of a variable or of a key and a value, with the arrow of the two. What an iteration goes
//      over is where the value domain of a definition is, and is a value: its places with the nodes at them, and its
//      identifiers as what the analysis made of them
// 63 - an attribute that is a macro call or a call has a line per identifier and one per place of its expression, as
//      the value of a data definition: with the tree the checks of the definition's attributes had analyzed
//      (DefinitionAttributeGlitchesQuery), and else the reason `attribute arguments`. None of a `module{..}` definition
//      whose attributes the legacy compiler drops.
// 64 - an attribute with arguments of a `module{..}` definition has the reason `attribute of module` where it is not
//      known whether the legacy compiler drops it
// 65 - the archetype of a `concrete_subtype` has `bIsDynamicConcreteType`
// 66 - the value domain of a local that the analysis kept the nodes of: its identifiers have what the nodes mean, and
//      its nodes have their places where it evaluates to no type
// 67 - the value domain of a variant of a union is analyzed, from the union's scope
// 68 - the value domain of a binding among several of a pattern of `case` is analyzed where the value has its node
// 69 - the element of a tuple is printed with its index
// 70 - an identifier of the value domain of a variant of a union has what the queries resolve it to, and says where it is
// 71 - `false` of `set M[K] : false` is unresolved where the tree has the call that removes the key, not of each `set`
//      element with a name as value domain
// 72 - a `for` or a `first` whose name has a qualifier is no iteration: the value domain of a filter is in type position
// 73 - the arguments of a parametric type called with the wrong number of them are analyzed
// 74 - the value domains of the variants of a parametric union, with the function's type variables
// 75 - the value domain of a definition whose left side cannot be defined: its identifiers are unresolved
// 76 - the key or the value of an iteration whose definition stays one has no place
// 77 - a generated name has no place; a local an identifier the analysis made means is data
// 78 - the value domain of a parameter of a function written in a body is analyzed as a type
// 79 - also of a parameter with no name
// 80 - the arguments of a call of a built-in function that returns a type, `weak_map(k, v)`
// 81 - a name of a type expression that means several definitions is the one the type analysis says it means
// 82 - the operand of a `using` that is reported as ambiguous is an error
// 83 - the expression of a `block{..}` in a signature is in type position
// 84 - the body of a `module{..}` in a package with a compat constraint root is that of its part
// 85 - a type in a function written in a value sees the type variables of that function
// 86 - a value or a body with an error node the desugarer made has the reason `invalid expression`, as one an error is
//      reported of
// 87 - a binding of a pattern of `case` with no annotation has no place
// 88 - the expressions of a root with a call of a method with type variables whose type holds an instance of the method's
//      class say so
// 89 - a line says that a variant of an instance of a parametric union is at its place
// 90 - a name that is a function in type position means its definition
// 91 - of a call of a method with type variables whose type holds an instance of the method's class, the lines that say so
//      are those of the name of the method, of what it is under and of a use of a local defined of it, not all of the root
// 92 - the expressions of a root that uses a binding of a pattern of `case` with no annotation say so
// 93 - of two identifiers of one Vst identifier, one made by the desugarer, both lines say what the first became
// 94 - of a use of a binding of a pattern of `case` with no annotation, the lines that say so are those of the use, of
//      what it is under, of a use of a local defined of it and of the callee its type flows into, not all of the root
// 95 - in the signature of a function written in a body, the callee that is a function of the body written before it
// 96 - the identifier written where such a line is says so too
// 97 - the function of a `type{..}` with a name of its own is visited as the one named `_`
// 98 - the value domain of a definition that an error with nothing under it takes the place of has no meaning
// 99 - of a macro call, a call and a member that start with data of a module that has no type yet, the identifier of the
//      data alone is resolved
// 100 - and of one that starts with an unknown identifier, that identifier alone
// 101 - a line of a call of a method with type variables whose type holds an instance of the method's class has what those
//       variables are instantiated with, and one of a use of a binding with no annotation has the types of the bindings
// 102 - a line of an expression whose type may come from a use of a `var` of weak map type has the types of those `var`s
// 103 - a definition under the value domain of a local that the analysis kept the nodes of is in type position: no line of
//       its name and none of its value
// 104 - of a `block{..}` of a signature with statements before its last expression, the last expression is visited as
//       the type
// 105 - the local of a data definition node is said as data, whatever node it is made of
// 106 - a macro in a type whose name is data of the module has no line of the name, which the data has, and its
//       clauses are unresolved where the macro is analyzed as an error
// 107 - the callee of a call in type position that means several functions is the one the call chooses
// 108 - a binding of a pattern of `case` whose annotation is of the unknown type is marked as one with no annotation
// 109 - a specifier that is none of the attributes its definition has is unresolved
// 110 - a line of the call that is the body of a function with no return type and no parameter has the types the callee's
//       type parameters are given
// 111 - the identifiers of a tuple that is the context of a function are unresolved
// 112 - the callee of a call in type position that means several functions, with a context, is the one the call chooses
// 113 - a line of the body of a constructor function with no return type that is the archetype of a call is marked
// 114 - the types of a function type, `type{_(..):t}`, in a value domain that is analyzed as an expression are what the
//       function's signature says
// 115 - a type alias in a super type of the class of a parametric type that leads back to that class has the reason
//       `ring through a body`
static constexpr uint32 GIdentifierDumpQueryVersion = 115;

struct FIdentifierDumpWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// `using`
	FOffsetString UsingMacro;

	// `class`, `interface`: the macros whose super types are analyzed
	TOffsetArray<FOffsetString> SuperTypeMacros;

	// `struct`, `enum`, `union`, `module`, `scoped`, `type`
	FOffsetString StructMacro;
	FOffsetString EnumMacro;
	FOffsetString UnionMacro;
	FOffsetString ModuleMacro;
	FOffsetString ScopedMacro;
	FOffsetString TypeMacro;

	// `import`
	FOffsetString ImportCall;

	// `for`
	FOffsetString ForMacro;

	FMacroWords MacroWords;
};
NESS_REFLECT_STRUCT(, FIdentifierDumpWords, void, UsingMacro, SuperTypeMacros, StructMacro, EnumMacro, UnionMacro, ModuleMacro, ScopedMacro, TypeMacro, ImportCall, ForMacro, MacroWords);

// As the test of the built-in macros in AnalyzeIdentifier (LSA:14556-14598)
FMacroWords MakeMacroWords()
{
	using VerseLegacy::EReservedSymbol;
	using VerseLegacy::GetReservedSymbol;

	FMacroWords Words;
	Words.Words.Add("assert keep");
	for (const EReservedSymbol Symbol : {EReservedSymbol::Array, EReservedSymbol::Block, EReservedSymbol::Let, EReservedSymbol::Branch, EReservedSymbol::Break,
			 EReservedSymbol::Case, EReservedSymbol::Class, EReservedSymbol::Defer, EReservedSymbol::Dictate, EReservedSymbol::Enum, EReservedSymbol::External,
			 EReservedSymbol::For, EReservedSymbol::Interface, EReservedSymbol::Loop, EReservedSymbol::Map, EReservedSymbol::Module, EReservedSymbol::Option,
			 EReservedSymbol::Race, EReservedSymbol::Rush, EReservedSymbol::Scoped, EReservedSymbol::Spawn, EReservedSymbol::Sync, EReservedSymbol::Struct,
			 EReservedSymbol::Using,
			 // `type` only where the identifier is called as a macro, which the name of a macro call is
			 EReservedSymbol::Type})
	{
		Words.Words.Add(uLang::CUTF8String(GetReservedSymbol(Symbol)));
	}
	for (const EReservedSymbol Symbol : {EReservedSymbol::Await, EReservedSymbol::Upon, EReservedSymbol::When})
	{
		Words.AwaitWords.Add(uLang::CUTF8String(GetReservedSymbol(Symbol)));
	}
	Words.BatchWord = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Batch));
	Words.FirstWord = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::First));
	Words.ProfileWord = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Profile));
	Words.UnionWord = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Union));
	return Words;
}

bool IsMacroWord(const FMacroWords& Words, const uLang::CUTF8StringView& Name, uint32 UploadedAtFNVersion, bool bEnableUnions)
{
	using namespace VerseLegacy::VerseFN::UploadedAtFNVersion;

	const auto IsName = [&Name](const uLang::CUTF8String& Word)
	{
		return Word.ToStringView() == Name;
	};
	return Words.Words.ContainsByPredicate(IsName)
		|| (Words.AwaitWords.ContainsByPredicate(IsName) && EnableAwaitMacro(UploadedAtFNVersion))
		|| (IsName(Words.BatchWord) && EnableBatchMacro(UploadedAtFNVersion))
		|| (IsName(Words.FirstWord) && EnableFirstMacro(UploadedAtFNVersion))
		|| (IsName(Words.ProfileWord) && EnableProfileMacro(UploadedAtFNVersion))
		// The target is the Verse VM
		|| (IsName(Words.UnionWord) && bEnableUnions);
}

// From the reserved symbols of the legacy compiler
static FIdentifierDumpWords MakeIdentifierDumpWords()
{
	using VerseLegacy::EReservedSymbol;
	using VerseLegacy::GetReservedSymbol;

	FIdentifierDumpWords Words;
	Words.UsingMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Using));
	Words.SuperTypeMacros.Add(uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Class)));
	Words.SuperTypeMacros.Add(uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Interface)));
	Words.StructMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Struct));
	Words.EnumMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Enum));
	Words.UnionMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Union));
	Words.ModuleMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Module));
	Words.ScopedMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Scoped));
	Words.TypeMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Type));
	Words.ImportCall = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::Import));
	Words.ForMacro = uLang::CUTF8String(GetReservedSymbol(EReservedSymbol::For));
	Words.MacroWords = MakeMacroWords();
	return Words;
}

static void RegisterIdentifierQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&IdentifierDumpQuery, "IdentifierDumpQuery");
	Registration.AddVersion(GIdentifierDumpQueryVersion)
		.AddData(MakeIdentifierDumpWords());
	AddTypeExpressionAnalysis(Registration);
	AddUsingAnalysis(Registration);
}
static const FQueryRegistrar GIdentifierQueriesRegistrar(&RegisterIdentifierQueries);

const char* ToString(EIdentifierNotHandled Reason)
{
	switch (Reason)
	{
	case EIdentifierNotHandled::None: return "";
	case EIdentifierNotHandled::Qualifier: return "qualifier";
	case EIdentifierNotHandled::DottedName: return "dotted name";
	case EIdentifierNotHandled::CompatConstraint: return "compat constraint";
	case EIdentifierNotHandled::FunctionScope: return "function scope";
	case EIdentifierNotHandled::UsingOperand: return "using operand";
	case EIdentifierNotHandled::UsingScope: return "using scope";
	case EIdentifierNotHandled::SuperTypeScope: return "super type scope";
	case EIdentifierNotHandled::ClassMember: return "class member";
	case EIdentifierNotHandled::ModuleMember: return "module member";
	case EIdentifierNotHandled::Override: return "override link";
	case EIdentifierNotHandled::OverriddenMember: return "overridden member";
	case EIdentifierNotHandled::ExtensionMethod: return "extension method";
	case EIdentifierNotHandled::Super: return "super";
	case EIdentifierNotHandled::SuperType: return "super type";
	case EIdentifierNotHandled::Attribute: return "attribute of";
	case EIdentifierNotHandled::MoreThanOne: return "more than one";
	case EIdentifierNotHandled::Access: return "access";
	case EIdentifierNotHandled::AccessOfEnclosingMethod: return "access of enclosing method";
	case EIdentifierNotHandled::AccessInDataSpecifier: return "access in data specifier";
	case EIdentifierNotHandled::AccessInUsingOperand: return "access in using operand";
	case EIdentifierNotHandled::NothingFound: return "nothing found";
	case EIdentifierNotHandled::Signature: return "signature";
	case EIdentifierNotHandled::MethodCallee: return "method callee";
	case EIdentifierNotHandled::UsedInBody: return "used in its own body";
	case EIdentifierNotHandled::BodyRing: return "ring through a body";
	case EIdentifierNotHandled::DefinitionForm: return "definition form";
	case EIdentifierNotHandled::DataUse: return "data use";
	case EIdentifierNotHandled::Expression: return "expression";
	case EIdentifierNotHandled::Value: return "value";
	case EIdentifierNotHandled::Body: return "body";
	case EIdentifierNotHandled::InvalidExpression: return "invalid expression";
	case EIdentifierNotHandled::AttributeArguments: return "attribute arguments";
	}
	checkNoEntry();
	return "";
}

const char* ToString(EIdentifierLineKind Kind)
{
	switch (Kind)
	{
	case EIdentifierLineKind::Identifier: return "ident";
	case EIdentifierLineKind::Expression: return "expr";
	}
	checkNoEntry();
	return "";
}

const VerseLegacy::Verse::Vst::Node* GetAttributeVst(const VerseLegacy::Verse::Vst::Node* VstNode)
{
	namespace Vst = VerseLegacy::Verse::Vst;
	for (; VstNode != nullptr; VstNode = VstNode->GetParent())
	{
		const Vst::Node* Parent = VstNode->GetParent();
		if (Parent != nullptr && Parent->IsA<Vst::Clause>())
		{
			const Vst::Clause::EForm Form = Parent->As<Vst::Clause>().GetForm();
			if (Form == Vst::Clause::EForm::IsAppendAttributeHolder || Form == Vst::Clause::EForm::IsPrependAttributeHolder)
			{
				return VstNode;
			}
		}
	}
	return nullptr;
}

bool IsAttributeWithArguments(const VerseLegacy::Verse::Vst::Node& AttributeVst)
{
	namespace Vst = VerseLegacy::Verse::Vst;
	if (AttributeVst.IsA<Vst::Macro>())
	{
		return true;
	}
	if (!AttributeVst.IsA<Vst::PrePostCall>())
	{
		return false;
	}
	for (const Vst::TNodeRef<Vst::Node>& Child : AttributeVst.GetChildren())
	{
		const Vst::PrePostCall::Op Op = Child->GetTag<Vst::PrePostCall::Op>();
		if (Op == Vst::PrePostCall::SureCall || Op == Vst::PrePostCall::FailCall)
		{
			return true;
		}
	}
	return false;
}

FIdentifierLine MakeExpressionLine(const VerseLegacy::Verse::Vst::Node& VstNode)
{
	FIdentifierLine Line;
	Line.Row = VstNode.Whence().BeginRow() + 1;
	Line.Column = VstNode.Whence().BeginColumn() + 1;
	Line.Kind = EIdentifierLineKind::Expression;
	Line.Text = uLang::CUTF8String("(%s %d:%d)", VstNode.GetElementName(), VstNode.Whence().EndRow() + 1, VstNode.Whence().EndColumn() + 1);
	return Line;
}

const char* SkipDefinitionKind(const char* Definition)
{
	const char* Name = std::strstr(Definition, " (");
	return Name != nullptr ? Name + 1 : Definition;
}

static bool IsSameDefinition(const FIdentifierLine& Line, const uLang::CUTF8String& LegacyResolution)
{
	if (Line.bKindNotStated)
	{
		return std::strcmp(SkipDefinitionKind(Line.Resolution.AsCString()), SkipDefinitionKind(LegacyResolution.AsCString())) == 0;
	}
	return Line.Resolution == LegacyResolution;
}

bool IsSameResolution(const FIdentifierLine& Line, const uLang::CUTF8String& LegacyResolution)
{
	if (Line.bNotAccessible)
	{
		// The legacy compiler has no definition of the name there
		return LegacyResolution == "error" || LegacyResolution == "unresolved";
	}
	if (!Line.bRejected)
	{
		return IsSameDefinition(Line, LegacyResolution);
	}
	return LegacyResolution == "error";
}

bool IsRejectedDefinition(const FIdentifierLine& Line, const uLang::CUTF8String& LegacyResolution)
{
	return Line.bRejected && !Line.bNotAccessible && IsSameDefinition(Line, LegacyResolution);
}

EIdentifierNotHandled GetNotHandled(EIdentifierLookupKind Kind)
{
	switch (Kind)
	{
	case EIdentifierLookupKind::Qualifier: return EIdentifierNotHandled::Qualifier;
	case EIdentifierLookupKind::DottedName: return EIdentifierNotHandled::DottedName;
	case EIdentifierLookupKind::CompatConstraint: return EIdentifierNotHandled::CompatConstraint;
	case EIdentifierLookupKind::Using: return EIdentifierNotHandled::UsingScope;
	case EIdentifierLookupKind::SuperTypeScope: return EIdentifierNotHandled::SuperTypeScope;
	case EIdentifierLookupKind::ClassMember: return EIdentifierNotHandled::ClassMember;
	case EIdentifierLookupKind::ModuleMember: return EIdentifierNotHandled::ModuleMember;
	case EIdentifierLookupKind::Override: return EIdentifierNotHandled::Override;
	case EIdentifierLookupKind::OverriddenMember: return EIdentifierNotHandled::OverriddenMember;
	case EIdentifierLookupKind::ExtensionMethod: return EIdentifierNotHandled::ExtensionMethod;
	case EIdentifierLookupKind::Super: return EIdentifierNotHandled::Super;
	case EIdentifierLookupKind::Access: return EIdentifierNotHandled::Access;
	case EIdentifierLookupKind::AccessOfEnclosingMethod: return EIdentifierNotHandled::AccessOfEnclosingMethod;
	case EIdentifierLookupKind::AccessInDataSpecifier: return EIdentifierNotHandled::AccessInDataSpecifier;
	case EIdentifierLookupKind::AccessInUsingOperand: return EIdentifierNotHandled::AccessInUsingOperand;
	case EIdentifierLookupKind::Scope: break;
	}
	return EIdentifierNotHandled::None;
}

uLang::CUTF8String GetNotHandledReason(const FIdentifierLine& Line)
{
	if (Line.NotHandled == EIdentifierNotHandled::Attribute)
	{
		return uLang::CUTF8String("%s %s", ToString(Line.NotHandled), Line.Resolution.AsCString());
	}
	return uLang::CUTF8String(ToString(Line.NotHandled));
}

// Whether Node of Value, the node of the local Definition, is a binding of a pattern of `case` with no annotation,
// `u.N(X := 9)`: the legacy compiler's definition of it has no node of its name and none that says where it is written
static bool IsBindingWithNoAnnotation(const FAnalyzedExpression& Value, int32 Node, const FDefinition& Definition)
{
	if (Value.Nodes[Node].GetNodeType() != VerseInc::EAstNodeType::Definition_Data || Value.GetDataDefinition(Node).Element != -1)
	{
		return false;
	}
	const VerseInc::CExpressionBase* Source = Definition.Node.Get();
	return Source != nullptr && Source->GetNodeType() == VerseInc::EAstNodeType::Definition && !static_cast<const VerseInc::CExprDefinition&>(*Source).ValueDomain();
}

// Whether Node of Value, the node of the local Definition, is a binding of a pattern of `case` that has the type of its
// payload: one with no annotation, or one whose annotation is of the unknown type, whose value the legacy compiler makes
// anew where it resolves the pattern, a read of the payload with no mapping
static bool IsBindingWithPayloadType(const FAnalyzedExpression& Value, int32 Node, const FDefinition& Definition)
{
	if (IsBindingWithNoAnnotation(Value, Node, Definition))
	{
		return true;
	}
	if (Value.Nodes[Node].GetNodeType() != VerseInc::EAstNodeType::Definition_Data || Value.GetDataDefinition(Node).Element != -1)
	{
		return false;
	}
	const int32 ValueNode = Value.GetDataDefinition(Node).Value;
	return ValueNode != -1 && Value.Nodes[ValueNode].GetNodeType() == VerseInc::EAstNodeType::Invoke_UnionPayload && !Value.Nodes[ValueNode].bMapped;
}

uLang::CUTF8String GetDefinitionText(IQueryContext& Context, const FDefinition& Definition, const EDefinitionKind* MemberKind, bool bWithPlace, bool& bOutHasKind)
{
	namespace Vst = VerseLegacy::Verse::Vst;

	EDefinitionKind Kind = EDefinitionKind::Data;
	bOutHasKind = MemberKind != nullptr || GetDefinitionKind(Context, Definition, Kind);
	if (MemberKind != nullptr)
	{
		Kind = *MemberKind;
	}

	uLang::CUTF8StringBuilder Text;
	Text.Append(bOutHasKind ? ToString(Kind) : "definition");
	Text.Append(' ');
	Text.Append(GetQualifiedName(Definition));

	// Where a member of the source is named. A built-in definition has no place, and a module has parts and no one place.
	// An enumerator, and the key or the value of an iteration, is its name. A generated name is written nowhere.
	const VerseInc::CExpressionBase* Node = IsSourceMember(Definition) && !IsGeneratedLocal(Definition) ? Definition.Node.Get() : nullptr;
	const bool bName = Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved;
	if (bWithPlace && !(bOutHasKind && Kind == EDefinitionKind::Module) && Node != nullptr && (bName || Node->GetNodeType() == VerseInc::EAstNodeType::Definition))
	{
		const VerseInc::CExprIdentifierUnresolved* Name = bName
			? static_cast<const VerseInc::CExprIdentifierUnresolved*>(Node)
			: GetDefinedName(static_cast<const VerseInc::CExprDefinition&>(*Node));
		if (const Vst::Node* NameVst = Name != nullptr ? Name->GetMappedVstNode().Get() : nullptr)
		{
			Text.AppendFormat("@%s:%d:%d", GetSnippetFileName(NameVst->GetSnippetPath()).AsCString(), NameVst->Whence().BeginRow() + 1, NameVst->Whence().BeginColumn() + 1);
		}
	}
	return Text.MoveToString();
}

uLang::CUTF8String GetResolutionText(const FIdentifierLine& Line)
{
	if (Line.NotHandled != EIdentifierNotHandled::None)
	{
		return uLang::CUTF8String("not handled: %s", GetNotHandledReason(Line).AsCString());
	}
	if (Line.bRejected)
	{
		return uLang::CUTF8String("error (%s)", Line.Resolution.AsCString());
	}
	return Line.Resolution;
}

namespace
{
namespace Vst = VerseLegacy::Verse::Vst;

// Whether the legacy compiler keeps a node of the attributes of a definition.
enum class EAttributesKept : uint8
{
	Kept,
	Dropped,
	NotKnown,
};

// Whether Handle holds an instance of the class of the parametric type ClassFunction
static bool HoldsInstanceOfClass(const TQueryHandle<FType>& Handle, const TQueryHandle<FDefinition>& ClassFunction)
{
	if (Handle.IsNullOrEmpty())
	{
		return false;
	}
	const auto Holds = [&ClassFunction](const TQueryHandle<FType>& Inner) { return HoldsInstanceOfClass(Inner, ClassFunction); };
	const auto AnyHolds = [&Holds](TConstArrayView<FTypeVariableSubstitution> Substitutions)
	{
		return Substitutions.ContainsByPredicate([&Holds](const FTypeVariableSubstitution& Substitution) { return Holds(Substitution.NegativeType) || Holds(Substitution.PositiveType); });
	};
	const FType& Type = *Handle.Get();
	switch (Type.Kind)
	{
	case ETypeKind::Class:
		return Type.As<FClassType>()->Definition.Declaration == ClassFunction || AnyHolds(Type.As<FClassType>()->TypeVariableSubstitutions);
	case ETypeKind::Union:
		return AnyHolds(Type.As<FUnionType>()->TypeVariableSubstitutions);
	case ETypeKind::Alias:
		return Holds(Type.As<FAliasType>()->AliasedType);
	case ETypeKind::TypeType:
		return Holds(Type.As<FTypeType>()->NegativeType) || Holds(Type.As<FTypeType>()->PositiveType);
	case ETypeKind::Array:
		return Holds(Type.As<FArrayType>()->InnerType);
	case ETypeKind::Generator:
		return Holds(Type.As<FGeneratorType>()->InnerType);
	case ETypeKind::Map:
		return Holds(Type.As<FMapType>()->KeyType) || Holds(Type.As<FMapType>()->ValueType);
	case ETypeKind::Pointer:
		return Holds(Type.As<FPointerType>()->NegativeValueType) || Holds(Type.As<FPointerType>()->PositiveValueType);
	case ETypeKind::Reference:
		return Holds(Type.As<FReferenceType>()->NegativeValueType) || Holds(Type.As<FReferenceType>()->PositiveValueType);
	case ETypeKind::Option:
		return Holds(Type.As<FOptionType>()->ValueType);
	case ETypeKind::Tuple:
		return Type.As<FTupleType>()->Elements.ContainsByPredicate(Holds);
	case ETypeKind::Named:
		return Holds(Type.As<FNamedType>()->ValueType);
	case ETypeKind::Function:
		return Holds(Type.As<FFunctionType>()->ParamsType) || Holds(Type.As<FFunctionType>()->ReturnType);
	case ETypeKind::Unknown:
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
	case ETypeKind::Range:
	case ETypeKind::Module:
	case ETypeKind::Enumeration:
	case ETypeKind::Variable:
	case ETypeKind::Persistable:
	case ETypeKind::Object:
	case ETypeKind::Slot:
	default:
		return false;
	}
}

// Whether Node of Value is a use of a binding of a pattern of `case` with no annotation, or with one of the unknown type
static bool IsUseOfBindingWithNoAnnotation(const FAnalyzedExpression& Value, int32 Node)
{
	if (Value.Nodes[Node].GetNodeType() != VerseInc::EAstNodeType::Identifier_Data)
	{
		return false;
	}
	const TQueryHandle<FDefinition>& Definition = Value.GetIdentifier(Node).Definition;
	const int32 Local = IsLocal(*Definition.Get()) ? Value.FindLocal(Definition) : -1;
	const int32 LocalNode = Local != -1 ? Value.AnalyzedLocals[Local].Node : -1;
	return LocalNode != -1 && IsBindingWithPayloadType(Value, LocalNode, *Definition.Get());
}

// Whether Node of Value is a use of a `var` whose type is a weak map
static bool IsUseOfWeakMapVar(const FAnalyzedExpression& Value, int32 Node)
{
	if (Value.Nodes[Node].GetNodeType() != VerseInc::EAstNodeType::Identifier_Data || Value.Nodes[Node].ResultType.IsNullOrEmpty())
	{
		return false;
	}
	const FPointerType* Pointer = GetNormalType(Value.Nodes[Node].ResultType).Get()->As<FPointerType>();
	const FMapType* Map = Pointer != nullptr ? GetNormalType(Pointer->PositiveValueType).Get()->As<FMapType>() : nullptr;
	return Map != nullptr && Map->bWeak;
}

// Whether Node of Value names a method with type variables of its own, of the class of a parametric type, on an instance,
// with a type that holds an instance of that class
static bool IsMethodWithInstanceOfItsClass(const FAnalyzedExpression& Value, int32 Node)
{
	if (Value.Nodes[Node].GetNodeType() != VerseInc::EAstNodeType::Identifier_Function || Value.GetInstantiatedTypeVariables(Node).IsEmpty())
	{
		return false;
	}
	const TQueryHandle<FDefinition>& Method = Value.GetIdentifier(Node).Definition;
	if (Method.IsNullOrEmpty() || IsLocal(*Method.Get()) || Method.Get()->Scope.Identity.IsZero() || Method.Get()->Scope.Get()->Kind != EScopeKind::Class)
	{
		return false;
	}
	const TQueryHandle<FDefinition>& ClassFunction = Method.Get()->Scope.Get()->Type;
	return ClassFunction.Get()->Kind == EDeclarationKind::Function && HoldsInstanceOfClass(Value.Nodes[Node].ResultType, ClassFunction);
}

// The nodes of Value whose type may hold the type of a node that IsSource accepts: the node, each node it is under, the
// name and a use of a local whose definition is such a node, and each node that is under
static void MarkNodesWithTypeFrom(const FAnalyzedExpression& Value, TFunctionRef<bool(const FAnalyzedExpression&, int32)> IsSource, TArray<bool>& OutMarked)
{
	OutMarked.Init(false, Value.Nodes.Num());
	TArray<int32> Parents;
	Parents.Init(-1, Value.Nodes.Num());
	for (int32 Node = 0; Node < Value.Nodes.Num(); ++Node)
	{
		for (const int32 Child : Value.GetChildren(Node))
		{
			Parents[Child] = Node;
		}
	}
	const auto IsMarkedDefinition = [&Value, &OutMarked](int32 Node)
	{
		return Node != -1 && OutMarked[Node]
			&& (Value.Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Definition_Data || Value.Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Definition_IterationPair);
	};
	bool bChanged = true;
	while (bChanged)
	{
		bChanged = false;
		for (int32 Node = 0; Node < Value.Nodes.Num(); ++Node)
		{
			if (OutMarked[Node])
			{
				continue;
			}
			bool bMarked = IsSource(Value, Node)
				|| Value.GetChildren(Node).ContainsByPredicate([&OutMarked](int32 Child) { return OutMarked[Child]; });
			if (!bMarked && Value.Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Identifier_Data && !Value.GetIdentifier(Node).Definition.IsNullOrEmpty())
			{
				const int32 Local = Value.FindLocal(Value.GetIdentifier(Node).Definition);
				bMarked = Local != -1 && Value.AnalyzedLocals[Local].Node != -1 && OutMarked[Value.AnalyzedLocals[Local].Node];
			}
			if (!bMarked && Value.Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				bMarked = IsMarkedDefinition(Parents[Node]);
			}
			if (bMarked)
			{
				OutMarked[Node] = true;
				bChanged = true;
			}
		}
	}
}

// The nodes of Value whose type may come from a use of a `var` whose type is a weak map: those of a use of it
// (MarkNodesWithTypeFrom), and the right side of an assignment among them, which is held against the type of the left
static void MarkNodesOfWeakMapVar(const FAnalyzedExpression& Value, TArray<bool>& OutMarked)
{
	MarkNodesWithTypeFrom(Value, IsUseOfWeakMapVar, OutMarked);
	for (int32 Node = 0; Node < Value.Nodes.Num(); ++Node)
	{
		if (!OutMarked[Node] || Value.Nodes[Node].GetNodeType() != VerseInc::EAstNodeType::Assignment)
		{
			continue;
		}
		for (const int32 Child : Value.GetChildren(Node))
		{
			OutMarked[Child] |= Value.Nodes[Child].GetNodeType() == VerseInc::EAstNodeType::Invoke_Type;
		}
	}
}

// The nodes of Value whose type may hold the type of a binding of a pattern of `case` with no annotation: those of a use of
// it (MarkNodesWithTypeFrom), and the callee of a call among them whose type variables the arguments flow into
static void MarkNodesOfUntypedBinding(const FAnalyzedExpression& Value, TArray<bool>& OutMarked)
{
	MarkNodesWithTypeFrom(Value, IsUseOfBindingWithNoAnnotation, OutMarked);
	for (int32 Node = 0; Node < Value.Nodes.Num(); ++Node)
	{
		if (!OutMarked[Node] || Value.Nodes[Node].GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
		{
			continue;
		}
		for (const int32 Child : Value.GetChildren(Node))
		{
			if (Value.Nodes[Child].GetNodeType() == VerseInc::EAstNodeType::Identifier_Function && !Value.GetInstantiatedTypeVariables(Child).IsEmpty())
			{
				OutMarked[Child] = true;
			}
		}
	}
}

struct FIdentifierWalk
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const TQueryHandle<FScope>& Scope;
	const FIdentifierDumpWords& Words;

	// The member that is walked: a top-level member of a snippet, or a member of the body of a `module{..}`
	SAstNodeRef Root;
	const TQueryHandle<FDefinition>& RootDefinition;

	// The member is a `module{..}` definition that gives its module a part: each member of its body is walked as a member of its own
	bool bModulePart = false;

	TOffsetArray<FIdentifierLine>& Lines;

	// The reason nothing under what is walked now is resolved by a query, None where one may be
	EIdentifierNotHandled Forced = EIdentifierNotHandled::None;

	// The one identifier a query analyzes of the expression that is walked now (GetErrorHead), null of any other
	const VerseInc::CExprIdentifierUnresolved* ErrorHead = nullptr;

	// What is walked now is a super type of the member
	bool bSuperType = false;

	// Of a member of the class of a parametric type: what the analysis of the function's parameters says of them and of its
	// type variables, which a member may name. Else null.
	FFunctionState* ClassFunction = nullptr;

	// Of a member that is a function: what the analysis of its parameters knows of it (VisitSignature)
	FFunctionState MemberFunction;

	// Under a function written in a value: what its signature says of it. Else null.
	FFunctionState* LocalFunction = nullptr;

	// Under a function written in a value: the functions of the value its signature sees. Else null.
	const TArray<TQueryHandle<FDefinition>>* BodyFunctions = nullptr;

	// The function a type under a value is written in
	FFunctionState* GetValueFunction()
	{
		return LocalFunction != nullptr ? LocalFunction : MemberFunction.bDefined ? &MemberFunction : nullptr;
	}

	// Reason for what bAnalyzed says no query analyzes, unless a reason is forced already
	EIdentifierNotHandled GetForced(bool bAnalyzed, EIdentifierNotHandled Reason) const
	{
		return bAnalyzed || Forced != EIdentifierNotHandled::None ? Forced : Reason;
	}

	// Where a type expression in the signature of Function is analyzed, or with none one of the member
	FTypeExpressionScope GetScope(FFunctionState* Function) const
	{
		FTypeExpressionScope MemberScope{Scope, Root, ClassFunction};
		MemberScope.bSuperType = bSuperType;
		MemberScope.BodyFunctions = BodyFunctions;
		return Function != nullptr && Function != ClassFunction ? MemberScope.MakeFunctionScope(*Function) : MemberScope;
	}

	// Null of an identifier the desugarer made, which has no Vst identifier of its own
	FIdentifierLine* AddLine(const VerseInc::CExprIdentifierUnresolved& Identifier, uLang::CUTF8String Resolution)
	{
		const Vst::Node* VstNode = Identifier.GetMappedVstNode().Get();
		if (VstNode == nullptr || !VstNode->IsA<Vst::Identifier>())
		{
			return nullptr;
		}

		FIdentifierLine& Line = Lines.AddDefaulted_GetRef();
		Line.Row = VstNode->Whence().BeginRow() + 1;
		Line.Column = VstNode->Whence().BeginColumn() + 1;
		Line.Text = uLang::CUTF8String(Identifier._Symbol.GetText());
		Line.Resolution = MoveTemp(Resolution);
		return &Line;
	}

	// AttributeOf: of the reason Attribute, the kind of what the identifier is a specifier of
	void AddNotHandled(const VerseInc::CExprIdentifierUnresolved& Identifier, EIdentifierNotHandled Reason, const char* AttributeOf = "")
	{
		if (FIdentifierLine* Line = AddLine(Identifier, uLang::CUTF8String(AttributeOf)))
		{
			Line->NotHandled = Reason;
		}
	}

	// A definition, as the identifier dump says it (GetDefinitionText).
	// bRejected: the caller makes the identifier an error.
	// MemberKind: of a parameter or type variable of a function, the kind GetFunctionMemberState says.
	// bWithPlace: as GetDefinitionText takes it.
	void AddDefinition(const VerseInc::CExprIdentifierUnresolved& Identifier, const FDefinition& Definition, bool bRejected, const EDefinitionKind* MemberKind = nullptr, bool bWithPlace = true)
	{
		bool bHasKind = false;
		uLang::CUTF8String Text = GetDefinitionText(Context, Definition, MemberKind, bWithPlace, bHasKind);
		if (FIdentifierLine* Line = AddLine(Identifier, MoveTemp(Text)))
		{
			Line->bRejected = bRejected;
			Line->bKindNotStated = !bHasKind;
		}
	}

	// What the lookup a query makes of the identifier answers. bRejected: the query then makes the identifier an error.
	void AddLookup(const VerseInc::CExprIdentifierUnresolved& Identifier, const FIdentifierLookup& Lookup, bool bRejected)
	{
		if (Lookup.Kind != EIdentifierLookupKind::Scope)
		{
			AddNotHandled(Identifier, GetNotHandled(Lookup.Kind));
			return;
		}

		const FResolvedIdentifier& Resolved = Lookup.Resolved;
		switch (Resolved.Kind)
		{
		case EResolvedKind::Nothing:
			AddNotHandled(Identifier, EIdentifierNotHandled::NothingFound);
			break;
		case EResolvedKind::MoreThanOne:
			AddNotHandled(Identifier, EIdentifierNotHandled::MoreThanOne);
			break;
		case EResolvedKind::Definition:
			AddDefinition(Identifier, *Resolved.Definition.Get(), bRejected);
			break;
		case EResolvedKind::NotAccessible:
			// The legacy compiler makes an error of the name (ErrSemantic_Inaccessible, LSA:14919-14927)
			if (FIdentifierLine* Line = AddLine(Identifier, uLang::CUTF8String("not accessible")))
			{
				Line->bNotAccessible = true;
			}
			break;
		case EResolvedKind::AccessNotHandled:
			// LookupName answers Access for it, or AccessOfEnclosingMethod
			AddNotHandled(Identifier, GetNotHandled(GetAccessLookupKind(Resolved.AccessNotHandled)));
			break;
		}
	}

	// An identifier of the operand of a `using`, and what is on the left of its dots: what AnalyzeUsingOperandName says of each,
	// in the scope as the operand sees it. An error where the legacy compiler makes one of the name (FUsingOperandName::bRejected).
	void VisitUsingOperandName(const VerseInc::CExprIdentifierUnresolved& Identifier, const TQueryHandle<FScope>& OperandScope)
	{
		const FUsingOperandName Name = AnalyzeUsingOperandName(Context, OperandScope, Identifier);
		if (Name.bReserved)
		{
			AddNotHandled(Identifier, EIdentifierNotHandled::UsingOperand);
		}
		else if (Name.Lookup != EIdentifierLookupKind::Scope)
		{
			AddNotHandled(Identifier, GetNotHandled(Name.Lookup));
		}
		else if (Name.Resolved == EResolvedKind::Nothing)
		{
			AddNotHandled(Identifier, EIdentifierNotHandled::NothingFound);
		}
		else if (Name.Resolved == EResolvedKind::MoreThanOne && !Name.Ambiguous.IsEmpty())
		{
			AddLine(Identifier, "error");
		}
		else if (Name.Resolved == EResolvedKind::MoreThanOne)
		{
			AddNotHandled(Identifier, EIdentifierNotHandled::MoreThanOne);
		}
		else
		{
			AddDefinition(Identifier, *Name.Definition.Get(), Name.bRejected);
		}

		const FDefinition* Rejected = Name.bRejected ? Name.Definition.Get() : nullptr;
		VisitContext(Identifier, GetContextNotHandled(Identifier, Name.Lookup, Name.Resolved, Rejected), nullptr, &OperandScope);
	}

	// The reason what is on the left of the dot of Identifier has, None where it has a line of its own. The legacy compiler
	// analyzes the context before it looks the name up (LSA:14388-14400), so the context has its own resolution, also of a name
	// that is not found. It has no node of the context where it makes an error of the name and does not keep it:
	// - a name whose qualifier is an error, before it comes to the context (LSA:14347-14350). The lookup does not say whether
	//   the qualifier of a name that is not found is one, so the context of each such name has the reason.
	// - a name of two or more definitions (LSA:12866-12874)
	// - a type alias it rejects, in a ring of types and in the operand of a `using` (LSA:13968-13982)
	// - data that is initialized after the data whose type the name is in (LSA:13993-14012)
	// Lookup, Resolved: what the lookup says of the name. Rejected: the definition the caller makes an error of, or null.
	// bInitializedAfter: Rejected is such data.
	EIdentifierNotHandled GetContextNotHandled(const VerseInc::CExprIdentifierUnresolved& Identifier, EIdentifierLookupKind Lookup, EResolvedKind Resolved, const FDefinition* Rejected,
		bool bInitializedAfter = false)
	{
		const bool bLookedUp = Lookup == EIdentifierLookupKind::Scope;
		if (Identifier.Qualifier() && (Lookup == EIdentifierLookupKind::Qualifier || (bLookedUp && Resolved == EResolvedKind::Nothing)))
		{
			return EIdentifierNotHandled::Qualifier;
		}

		if (bLookedUp && Resolved == EResolvedKind::MoreThanOne)
		{
			return EIdentifierNotHandled::MoreThanOne;
		}

		EDefinitionKind Kind = EDefinitionKind::Data;
		if (Rejected != nullptr && (bInitializedAfter || (GetDefinitionKind(Context, *Rejected, Kind) && Kind == EDefinitionKind::TypeAlias)))
		{
			return EIdentifierNotHandled::DottedName;
		}
		return EIdentifierNotHandled::None;
	}

	// What is on the left of the dot of Identifier. Reason: what GetContextNotHandled says of the name, or the reason the name
	// itself has where no query looks it up. With none, a context that is a name is a use as any other: of the operand of a
	// `using` what AnalyzeUsingOperandName says, in OperandScope, and of a type what LookupIdentifier says, in the scope of
	// Function.
	void VisitContext(const VerseInc::CExprIdentifierUnresolved& Identifier, EIdentifierNotHandled Reason, FFunctionState* Function, const TQueryHandle<FScope>* OperandScope)
	{
		if (!Identifier.Context())
		{
			return;
		}

		if (Reason == EIdentifierNotHandled::None && Identifier.Context()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			const VerseInc::CExprIdentifierUnresolved& Left = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Identifier.Context());
			if (OperandScope != nullptr)
			{
				VisitUsingOperandName(Left, *OperandScope);
			}
			else
			{
				const FIdentifierLookup LeftLookup = LookupIdentifier(Context, GetScope(Function).Scope, Left);
				AddLookup(Left, LeftLookup, false);
				VisitContext(Left, GetContextNotHandled(Left, LeftLookup.Kind, LeftLookup.Resolved.Kind, nullptr), Function, nullptr);
			}
			return;
		}

		// TODO: a context that is no name (AnalyzeExpressionAst): the analysis of expressions
		TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(false, Reason != EIdentifierNotHandled::None ? Reason : EIdentifierNotHandled::DottedName));
		VisitType(*Identifier.Context(), Function, false);
	}

	// Whether AnalyzeTypeIdentifier found Identifier to be a use of a parameter before the parameter's type is analyzed
	static bool IsEarlyUse(const FFunctionState* Function, const VerseInc::CExprIdentifierUnresolved& Identifier)
	{
		for (; Function != nullptr; Function = Function->Enclosing)
		{
			if (Function->EarlyUses.Contains(&Identifier))
			{
				return true;
			}
		}
		return false;
	}

	// A parameter or type variable of Function or of a function around it: what GetFunctionMemberState says of it, which is
	// what AnalyzeTypeIdentifier asks. bCallee: the identifier is the callee of a call.
	void AddFunctionMember(const VerseInc::CExprIdentifierUnresolved& Identifier, const TQueryHandle<FDefinition>& Target, FFunctionState* Function, bool bCallee)
	{
		const FFunctionMemberState Member = GetFunctionMemberState(Function, Target);
		if (bCallee)
		{
			// TODO: a call of a parameter or type variable in type position (AnalyzeInvocation)
			AddNotHandled(Identifier, EIdentifierNotHandled::FunctionScope);
		}
		else if (Member.Analysis != EFunctionMemberAnalysis::Analyzed || (Member.TypeVariable != nullptr && IsEarlyUse(Function, Identifier)))
		{
			// TODO: a parameter whose type the analysis of the signature did not come to, where it stopped before it at what it
			// does not handle: the use may mean the parameter's type variable. And a use of an explicit type parameter in its
			// own type or in that of a parameter before it, which is an error: the legacy compiler's node is the parameter's
			// data definition, which has a generated name (SetName, LSA:9410).
			AddNotHandled(Identifier, EIdentifierNotHandled::FunctionScope);
		}
		else
		{
			// As AnalyzeTypeIdentifier: an error unless it is a type variable
			AddDefinition(Identifier, *Target.Get(), Member.TypeVariable == nullptr, &Member.Kind);
		}
	}

	// An identifier in type position. bAnalyzed: a query analyzes it there as a type, in the scope of Function.
	// Call: of the call the identifier is the callee of, null of any other.
	// Returns why the identifier is declined where it is in a ring of types that is not handled, None where it is not.
	EIdentifierNotHandled VisitIdentifier(const VerseInc::CExprIdentifierUnresolved& Identifier, FFunctionState* Function, bool bAnalyzed, const FParametricTypeCall* Call = nullptr)
	{
		if (&Identifier == ErrorHead)
		{
			TGuardValue<const VerseInc::CExprIdentifierUnresolved*> HeadGuard(ErrorHead, nullptr);
			TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, EIdentifierNotHandled::None);
			return VisitIdentifier(Identifier, Function, true);
		}
		if (Forced != EIdentifierNotHandled::None)
		{
			AddNotHandled(Identifier, Forced);
			VisitContext(Identifier, Forced, Function, nullptr);
		}
		else if (!bAnalyzed)
		{
			AddNotHandled(Identifier, EIdentifierNotHandled::Expression);
			VisitContext(Identifier, EIdentifierNotHandled::Expression, Function, nullptr);
		}
		else if (IsMacroWord(Identifier) && !(Words.TypeMacro.ToStringView() == Identifier._Symbol.GetText()))
		{
			// TODO: a built-in macro that is not called is an error before any lookup (LSA:14698-14735), whatever the name is
			// found to mean, as `scoped`: the identifier is no name of anything
			AddNotHandled(Identifier, EIdentifierNotHandled::Expression);
			VisitContext(Identifier, EIdentifierNotHandled::Expression, Function, nullptr);
		}
		else if (GetOverriddenMembers(Context, GetScope(Function).Scope, Identifier) != EOverriddenMembers::None)
		{
			// As AnalyzeTypeIdentifier and GetParametricTypeCall: no name of it is looked up
			AddNotHandled(Identifier, EIdentifierNotHandled::OverriddenMember);
			VisitContext(Identifier, EIdentifierNotHandled::OverriddenMember, Function, nullptr);
			return EIdentifierNotHandled::OverriddenMember;
		}
		else
		{
			const FIdentifierLookup Lookup = LookupIdentifier(Context, GetScope(Function).Scope, Identifier);
			const bool bDefinition = Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::Definition;
			bool bRejected = false;
			bool bInitializedAfter = false;
			if (bDefinition && IsFunctionMember(*Lookup.Resolved.Definition.Get()))
			{
				AddFunctionMember(Identifier, Lookup.Resolved.Definition, Function, Call != nullptr);
			}
			else
			{
				// A ring of types that the type analysis does not handle (AnalyzeTypeIdentifier)
				EIdentifierNotHandled Declined = EIdentifierNotHandled::None;
				if (Call != nullptr)
				{
					// As AnalyzeParametricTypeInstance
					bRejected = Call->bDependsOnItself;
					Declined = Call->bRingHasData ? EIdentifierNotHandled::DataUse : Call->bRingThroughBody ? EIdentifierNotHandled::BodyRing : EIdentifierNotHandled::None;
				}
				else if (bDefinition && IsSourceMember(*Lookup.Resolved.Definition.Get()))
				{
					// As AnalyzeTypeIdentifier, of a member of the source
					const TQueryHandle<FDefinition>& Target = Lookup.Resolved.Definition;
					const FTypeExpressionScope TypeScope = GetScope(Function);
					if (Target.Get()->Kind == EDeclarationKind::Data)
					{
						// What the type analysis answers of the identifier: an error unless it denotes a type by the data
						FTypeExpression Analyzed;
						AnalyzeTypeExpression(Context, Project, TypeScope, Identifier, Analyzed);
						Declined = Analyzed.Kind == ETypeExpressionKind::NotHandled ? EIdentifierNotHandled::DataUse : EIdentifierNotHandled::None;
						bRejected = Analyzed.Kind != ETypeExpressionKind::IsFunction && (Analyzed.Kind != ETypeExpressionKind::IsType || Analyzed.Definition.Identity.IsZero());
						bInitializedAfter = bRejected && GetDataUse(Context, Project, TypeScope, Target) == EDataUse::InitializedAfter;
					}
					else
					{
						const ERingUse RingUse = GetRingUse(Context, Project, TypeScope, Target);
						bRejected = RingUse == ERingUse::Closes || DefinesNoType(Target.Get()->Kind);
						if (bRejected && RingUse == ERingUse::None && (Target.Get()->Kind == EDeclarationKind::Function || Target.Get()->Kind == EDeclarationKind::UnionVariant))
						{
							// A function in type position is no error
							FTypeExpression Analyzed;
							AnalyzeTypeExpression(Context, Project, TypeScope, Identifier, Analyzed);
							bRejected = Analyzed.Kind != ETypeExpressionKind::IsFunction;
						}
						Declined = RingUse == ERingUse::HasData ? EIdentifierNotHandled::DataUse : RingUse == ERingUse::ThroughBody ? EIdentifierNotHandled::BodyRing : EIdentifierNotHandled::None;
					}
				}
				if (Declined != EIdentifierNotHandled::None)
				{
					AddNotHandled(Identifier, Declined);
					VisitContext(Identifier, Declined, Function, nullptr);
					return Declined;
				}
				if (Call == nullptr && !Identifier.Context() && Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::MoreThanOne)
				{
					// As AnalyzeTypeIdentifier, of a name that means several definitions: the one the type analysis says it means
					FTypeExpression Analyzed;
					AnalyzeTypeExpression(Context, Project, GetScope(Function), Identifier, Analyzed);
					if (Analyzed.Kind == ETypeExpressionKind::IsType && !Analyzed.Definition.Identity.IsZero())
					{
						AddDefinition(Identifier, *Analyzed.Definition.Get(), false);
						return EIdentifierNotHandled::None;
					}
				}
				if (Call != nullptr && !Call->Function.IsNullOrEmpty() && IsLocal(*Call->Function.Get()))
				{
					// As GetParametricTypeCall: a function written in the body the signature is in, which no scope has
					AddDefinition(Identifier, *Call->Function.Get(), bRejected);
					return EIdentifierNotHandled::None;
				}
				if (Call != nullptr && !Call->Function.IsNullOrEmpty() && Lookup.Kind == EIdentifierLookupKind::Scope && Lookup.Resolved.Kind == EResolvedKind::MoreThanOne)
				{
					// As GetParametricTypeCall: of the functions the name means, the one the call chooses. The legacy compiler keeps
					// the node of the name, and of its context
					AddDefinition(Identifier, *Call->Function.Get(), bRejected);
					VisitContext(Identifier, EIdentifierNotHandled::None, Function, nullptr);
					return EIdentifierNotHandled::None;
				}
				AddLookup(Identifier, Lookup, bRejected);
			}
			const FDefinition* Rejected = bRejected && bDefinition ? Lookup.Resolved.Definition.Get() : nullptr;
			VisitContext(Identifier, GetContextNotHandled(Identifier, Lookup.Kind, Lookup.Resolved.Kind, Rejected, bInitializedAfter), Function, nullptr);
		}
		return EIdentifierNotHandled::None;
	}

	// A parameter, the function of a `type{..}`, or the definition on either side of a `where`: its name is no use of a name,
	// and its value is not in the dump
	void VisitInnerDefinition(const VerseInc::CExprDefinition& Definition, FFunctionState* Function, bool bAnalyzed)
	{
		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		while (Element != nullptr && (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var || Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Live))
		{
			Element = static_cast<const VerseInc::CExprUnaryOp&>(*Element).Operand().Get();
		}
		if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			VisitParams(*static_cast<const VerseInc::CExprInvocation&>(*Element).GetArgument(), Function, bAnalyzed);
		}
		if (Definition.ValueDomain())
		{
			VisitType(*Definition.ValueDomain(), Function, bAnalyzed);
		}
	}

	// The left side, and of the `where` of a parameter the value domain of each definition on the right.
	// What is on the right of any other is a condition, a value: AnalyzeWhere analyzes the type of the left definition alone.
	void VisitWhere(const VerseInc::CExprWhere& Where, FFunctionState* Function, bool bAnalyzed, bool bParameter)
	{
		if (Where.Lhs())
		{
			VisitParams(*Where.Lhs(), Function, bAnalyzed);
		}
		if (!bParameter)
		{
			return;
		}
		for (const uLang::TSPtr<VerseInc::CExpressionBase>& Rhs : Where.Rhs())
		{
			if (Rhs && Rhs->GetNodeType() == VerseInc::EAstNodeType::Definition)
			{
				VisitInnerDefinition(static_cast<const VerseInc::CExprDefinition&>(*Rhs), Function, bAnalyzed);
			}
		}
	}

	// The parameters of a function
	void VisitParams(const VerseInc::CExpressionBase& Params, FFunctionState* Function, bool bAnalyzed)
	{
		if (Params.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
		{
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Params).GetSubExprs())
			{
				VisitParams(*SubExpr, Function, bAnalyzed);
			}
		}
		else if (Params.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			VisitInnerDefinition(static_cast<const VerseInc::CExprDefinition&>(Params), Function, bAnalyzed);
		}
		else if (Params.GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
		{
			VisitWhere(static_cast<const VerseInc::CExprWhere&>(Params), Function, bAnalyzed, true);
		}
	}

	// The parameters and the return type of a function, in the scope AnalyzeFunctionSignature analyzes them in.
	// Enclosing: the function the definition is in the signature of, null of a function of the module.
	void VisitSignature(const VerseInc::CExprDefinition& Definition, const VerseInc::CExprInvocation& Invocation, FFunctionState* Enclosing, bool bAnalyzed)
	{
		// What the analysis of the signature knows of the function when it has analyzed the parameters: as the analysis of the
		// signature the function is in left it, or else of an analysis of this function alone. That of the member itself is
		// kept: the members of the class of a parametric type are looked up with it.
		FFunctionState InnerState;
		FFunctionState& OwnState = Root.Get() == &Definition ? MemberFunction : InnerState;
		FFunctionState* Function = Enclosing;
		EIdentifierNotHandled Reason = EIdentifierNotHandled::Signature;
		if (bAnalyzed && Forced == EIdentifierNotHandled::None)
		{
			const FTypeExpressionScope EnclosingScope = GetScope(Enclosing);
			if (GetScopeLookupKind(EnclosingScope.Scope) == EIdentifierLookupKind::Using)
			{
				// As MakeFunctionDefinitions
				Reason = EIdentifierNotHandled::UsingScope;
			}
			// The function's definition, as AnalyzeFunctionDefinition makes it: a method is a member of its class
			Function = FindInnerState(Enclosing, GetFunctionScope(Context, MakeAstNodeRef(Root, Definition), EnclosingScope.Scope).Get()->Function);
			if (Function == nullptr)
			{
				Function = &OwnState;
				MakeFunctionState(Context, Project, EnclosingScope, Definition, OwnState);
			}
			bAnalyzed = Function->bDefined;
		}
		else
		{
			bAnalyzed = false;
		}
		TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(bAnalyzed, Reason));

		// The context of an extension method is the first of its parameters
		const VerseInc::CExpressionBase* Callee = Invocation.GetCallee().Get();
		if (Callee != nullptr && Callee->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee).Context())
		{
			const VerseInc::CExpressionBase& ExtensionContext = *static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee).Context();
			if (ExtensionContext.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
			{
				// A context that is a tuple is an error and no parameter: it is not analyzed
				const int32 FirstLine = Lines.Num();
				VisitParams(ExtensionContext, Function, false);
				for (int32 Line = FirstLine; bAnalyzed && Line < Lines.Num(); ++Line)
				{
					Lines[Line].NotHandled = EIdentifierNotHandled::None;
					Lines[Line].Resolution = "unresolved";
				}
			}
			else
			{
				VisitParams(ExtensionContext, Function, bAnalyzed);
			}
		}
		VisitParams(*Invocation.GetArgument(), Function, bAnalyzed);
		if (Definition.ValueDomain())
		{
			VisitType(*Definition.ValueDomain(), Function, bAnalyzed);
		}
	}

	// As AnalyzeIdentifier takes the name of a macro call as a built-in macro
	bool IsMacroWord(const VerseInc::CExpressionBase& Name) const
	{
		if (Name.GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			return false;
		}
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Name);
		if (Identifier.Context())
		{
			return false;
		}

		return ::IsMacroWord(Words.MacroWords, Identifier._Symbol.GetText(), GetUploadedAtFNVersion(*Scope.Get()), Context.Execute(BuildSettingsQuery).Get()->bEnableUnions);
	}

	// `type{..}` in type position, as AnalyzeTypeMacro, and any other macro
	void VisitTypeMacro(const VerseInc::CExprMacroCall& MacroCall, FFunctionState* Function, bool bAnalyzed)
	{
		// A name that is data of the module has its lines as that member
		const VerseInc::CExpressionBase& MacroName = *MacroCall.Name();
		if (MacroName.GetNodeType() == VerseInc::EAstNodeType::Definition && IsModuleOrSnippet(*Scope.Get()) && IsDeclarationInType(Context, Scope, MakeAstNodeRef(Root, MacroName)))
		{
			FTypeExpression Type;
			if (bAnalyzed)
			{
				AnalyzeDefinitionMacroNameInTypePosition(Context, Project, GetScope(Function), MacroCall, Type);
			}
			for (const VerseInc::CExprMacroCall::CClause& Clause : MacroCall.Clauses())
			{
				for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : Clause.Exprs())
				{
					const int32 FirstLine = Lines.Num();
					VisitType(*Expr, Function, false);
					for (int32 Line = FirstLine; Type.Kind != ETypeExpressionKind::NotHandled && Line < Lines.Num(); ++Line)
					{
						// The clauses of a macro that is an error are not analyzed
						Lines[Line].NotHandled = EIdentifierNotHandled::None;
						Lines[Line].Resolution = "unresolved";
					}
				}
			}
			return;
		}

		// TODO: the name of a macro call that is no built-in macro, as the class of `c{..}` (AnalyzeMacroCall, AnalyzeTypeMacroCall)
		if (!IsMacroWord(MacroName))
		{
			VisitType(MacroName, Function, false);
		}

		const VerseInc::CExpressionBase* BlockValue = bAnalyzed ? GetSignatureBlockValue(Context, GetScope(Function), MacroCall) : nullptr;
		if (BlockValue != nullptr)
		{
			// As AnalyzeBlockInTypePosition. The statements before the last expression are of the value the block is.
			for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : MacroCall.Clauses()[0].Exprs())
			{
				if (Expr.Get() != BlockValue)
				{
					VisitType(*Expr, Function, false);
				}
			}
			VisitType(*BlockValue, Function, true);
			return;
		}

		const VerseInc::CExpressionBase* Value = bAnalyzed ? GetTypeMacroValue(Context, MacroCall) : nullptr;
		if (Value == nullptr)
		{
			for (const VerseInc::CExprMacroCall::CClause& Clause : MacroCall.Clauses())
			{
				for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : Clause.Exprs())
				{
					VisitType(*Expr, Function, false);
				}
			}
		}
		else if (Value->GetNodeType() == VerseInc::EAstNodeType::Definition && IsFunctionTypeDefinition(Context, GetScope(Function), static_cast<const VerseInc::CExprDefinition&>(*Value)))
		{
			// As AnalyzeFunctionType
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*Value);
			VisitSignature(Definition, static_cast<const VerseInc::CExprInvocation&>(*Definition.Element()), Function, true);
		}
		else if (Value->GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
		{
			// As AnalyzeWhere
			const VerseInc::CExprWhere& Where = static_cast<const VerseInc::CExprWhere&>(*Value);
			VisitWhere(Where, Function, GetWhereDefinition(Context, Project, GetScope(Function), Where) != nullptr, false);
		}
		else
		{
			VisitType(*Value, Function, false);
		}
	}

	// A call in type position, as AnalyzeTypeInvocation
	void VisitTypeInvocation(const VerseInc::CExprInvocation& Invocation, FFunctionState* Function, bool bAnalyzed)
	{
		const VerseInc::CExpressionBase* Callee = Invocation.GetCallee().Get();
		const ETypeFormerCall TypeFormer = Callee != nullptr ? GetTypeFormerCall(Context, Project, GetScope(Function), *Callee) : ETypeFormerCall::None;
		bool bArgumentsAnalyzed = bAnalyzed && TypeFormer != ETypeFormerCall::None;
		if (TypeFormer == ETypeFormerCall::NotHandled)
		{
			// The word is the built-in predicate or a use of a name, by a lookup that is not handled: a line with why, which the
			// legacy side has only if it is a use
			const VerseInc::CExprIdentifierUnresolved& Word = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee);
			const int32 NumLines = Lines.Num();
			VisitIdentifier(Word, Function, bAnalyzed);
			if (Lines.Num() > NumLines)
			{
				check(Lines.Last().NotHandled != EIdentifierNotHandled::None);
				Lines.Last().bMayBeNoUse = true;
			}
		}
		else if (Callee != nullptr && TypeFormer == ETypeFormerCall::None)
		{
			// As AnalyzeParametricTypeInstance, which analyzes the arguments of a parametric type alone.
			// The word of a type former is no use of a name.
			const FParametricTypeCall Call = bAnalyzed ? GetParametricTypeCall(Context, Project, GetScope(Function), Invocation) : FParametricTypeCall();
			bArgumentsAnalyzed = Call.bParametricType || (Call.bBuiltInTypeFunction && !Call.bWrongArgumentCount);
			if (Call.bMethod)
			{
				// Whether the call closes a ring of signatures, and is then an error, takes the method's signature.
				// The arguments are not analyzed for the same reason.
				TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(false, EIdentifierNotHandled::MethodCallee));
				VisitType(*Callee, Function, false);
				VisitCallArguments(Invocation, Function, false, true);
				return;
			}
			if (Call.bCalleeLookedUp)
			{
				EIdentifierNotHandled Declined = VisitIdentifier(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee), Function, true, &Call);
				if (Declined == EIdentifierNotHandled::None && Call.bUsedInBody)
				{
					Declined = EIdentifierNotHandled::UsedInBody;
				}
				if (Declined != EIdentifierNotHandled::None)
				{
					// The arguments are not analyzed where the callee is declined or has no signature
					TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(false, Declined));
					VisitCallArguments(Invocation, Function, false, true);
					return;
				}
			}
			else
			{
				VisitType(*Callee, Function, false);
			}
		}

		VisitCallArguments(Invocation, Function, bArgumentsAnalyzed, TypeFormer == ETypeFormerCall::None || TypeFormer == ETypeFormerCall::Tuple);
	}

	// One argument, or with bTuple a tuple of them where the callee takes several
	void VisitCallArguments(const VerseInc::CExprInvocation& Invocation, FFunctionState* Function, bool bArgumentsAnalyzed, bool bTuple)
	{
		const VerseInc::CExpressionBase& Argument = *Invocation.GetArgument();
		if (Argument.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple && bTuple)
		{
			for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Argument).GetSubExprs())
			{
				VisitType(*SubExpr, Function, bArgumentsAnalyzed);
			}
		}
		else
		{
			VisitType(Argument, Function, bArgumentsAnalyzed);
		}
	}

	// Every identifier of an expression in type position, with those on the left of its dots.
	// bAnalyzed follows the cases of AnalyzeTypeExpression: what it does not analyze as a type has no lookup.
	PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
	void VisitType(const VerseInc::CAstNode& Node, FFunctionState* Function, bool bAnalyzed)
	{
		bAnalyzed = bAnalyzed && Forced == EIdentifierNotHandled::None;

		const VerseInc::EAstNodeType NodeType = Node.GetNodeType();
		if (bAnalyzed && (NodeType == VerseInc::EAstNodeType::MacroCall || NodeType == VerseInc::EAstNodeType::Invoke_Invocation || NodeType == VerseInc::EAstNodeType::Identifier_Unresolved))
		{
			// As AnalyzeTypeExpression: of the expression, the identifier it starts with alone is analyzed
			if (const VerseInc::CExprIdentifierUnresolved* Head = GetErrorHead(Context, Project, GetScope(Function), static_cast<const VerseInc::CExpressionBase&>(Node)))
			{
				TGuardValue<const VerseInc::CExprIdentifierUnresolved*> HeadGuard(ErrorHead, Head);
				VisitType(Node, Function, false);
				return;
			}
		}

		bool bChildrenAnalyzed = false;
		switch (NodeType)
		{
		case VerseInc::EAstNodeType::Identifier_Unresolved:
			VisitIdentifier(static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node), Function, bAnalyzed);
			return;
		case VerseInc::EAstNodeType::Definition:
			VisitInnerDefinition(static_cast<const VerseInc::CExprDefinition&>(Node), Function, false);
			return;
		case VerseInc::EAstNodeType::Definition_Where:
			VisitWhere(static_cast<const VerseInc::CExprWhere&>(Node), Function, false, false);
			return;
		case VerseInc::EAstNodeType::MacroCall:
			VisitTypeMacro(static_cast<const VerseInc::CExprMacroCall&>(Node), Function, bAnalyzed);
			return;
		case VerseInc::EAstNodeType::Invoke_Invocation:
			VisitTypeInvocation(static_cast<const VerseInc::CExprInvocation&>(Node), Function, bAnalyzed);
			return;
		case VerseInc::EAstNodeType::Invoke_MapFormer:
			// As AnalyzeMapTypeFormer
			bChildrenAnalyzed = bAnalyzed && GetMapKeyType(static_cast<const VerseInc::CExprMapTypeFormer&>(Node)) != nullptr;
			break;
		case VerseInc::EAstNodeType::Invoke_ArrayFormer:
		case VerseInc::EAstNodeType::Invoke_OptionFormer:
		case VerseInc::EAstNodeType::Invoke_Arrow:
			bChildrenAnalyzed = bAnalyzed;
			break;
		default:
			break;
		}

		Node.VisitChildrenLambda([this, Function, bChildrenAnalyzed](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			VisitType(Child, Function, bChildrenAnalyzed);
		});
	}
	PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS

	// The attributes of the definition as DefinitionAttributesQuery analyzed them, null of one no query analyzes
	const FDefinitionAttributes* GetAnalyzedAttributes(const FDefinition* Declaration, const TQueryHandle<FDefinition>& Definition)
	{
		return Declaration != nullptr ? Context.Execute(DefinitionAttributesQuery, Project, Definition).Get() : nullptr;
	}

	// The specifiers on Attributed that are identifiers, each with what DefinitionAttributesQuery found its name to mean,
	// and the attributes on it that have arguments (VisitAttributeArguments).
	// Analyzed: the attributes of the definition, null where no query analyzes those of Attributed.
	// Kind: what they are attributes of, "class". AttributesOf: as VisitAttributeArguments has it. Kept: as
	// GetAttributesKept says of the definition.
	void VisitSpecifiers(const VerseInc::CExpressionBase& Attributed, const FDefinitionAttributes* Analyzed, const char* Kind, const TQueryHandle<FDefinition>* AttributesOf,
		EAttributesKept Kept = EAttributesKept::Kept)
	{
		// The attribute of the node, null if it is none that was looked up. bOutListed: it is one the definition has.
		const auto FindLookedUp = [this, Analyzed](const VerseInc::CExpressionBase& Expression, bool& bOutListed) -> const FDefinitionAttribute*
		{
			bOutListed = false;
			if (Analyzed == nullptr)
			{
				return nullptr;
			}
			const uint64 Id = MakeAstNodeRef(Root, Expression).Id.Hash;
			for (const TOffsetArray<FDefinitionAttribute>* List : {&Analyzed->Attributes, &Analyzed->MacroAttributes, &Analyzed->VarAttributes, &Analyzed->MovedAttributes})
			{
				if (const FDefinitionAttribute* Found = List->FindByPredicate([Id](const FDefinitionAttribute& Candidate) { return Candidate.Node.Hash == Id; }))
				{
					bOutListed = true;
					return Found->bName ? Found : nullptr;
				}
			}
			return nullptr;
		};

		for (const VerseInc::SAttribute& Attribute : Attributed._Attributes)
		{
			const Vst::Node* AttributeVst = GetAttributeVst(Attribute._Expression->GetMappedVstNode().Get());
			if (AttributeVst != nullptr && IsAttributeWithArguments(*AttributeVst))
			{
				// Not a built-in macro, as `scoped{..}`, whose modules are not in the dump
				if (Kept != EAttributesKept::Dropped
					&& (!AttributeVst->IsA<Vst::Macro>() || Attribute._Expression->GetNodeType() != VerseInc::EAstNodeType::MacroCall
						|| !IsMacroWord(*static_cast<const VerseInc::CExprMacroCall&>(*Attribute._Expression).Name())))
				{
					VisitAttributeArguments(*Attribute._Expression, *AttributeVst, AttributesOf, Kept == EAttributesKept::NotKnown ? Kind : nullptr);
				}
				continue;
			}
			if (Attribute._Type != VerseInc::SAttribute::EType::Specifier || Attribute._Expression->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				continue;
			}
			const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Attribute._Expression);
			if (Identifier.Context())
			{
				continue;
			}

			bool bListed = false;
			const FDefinitionAttribute* LookedUp = Forced == EIdentifierNotHandled::None ? FindLookedUp(Identifier, bListed) : nullptr;
			if (Forced != EIdentifierNotHandled::None)
			{
				AddNotHandled(Identifier, Forced);
			}
			else if (LookedUp != nullptr)
			{
				FIdentifierLookup Lookup;
				Lookup.Kind = LookedUp->LookupKind;
				Lookup.Resolved = LookedUp->Resolved;
				AddLookup(Identifier, Lookup, false);
			}
			else if (Analyzed != nullptr && !Analyzed->bNotHandled && !bListed)
			{
				// None of the attributes the definition has: the legacy compiler keeps no node of it. Of a `module{..}`
				// definition after the first explicit one of its module, of the `module` macro, and a repeated `native` of
				// the function of a parametric type.
				AddLine(Identifier, "unresolved");
			}
			else
			{
				// TODO: an attribute DefinitionAttributesQuery looks no name up of: of a definition it does not handle, and
				// one that may be a scoped level by name on a definition that is not data
				AddNotHandled(Identifier, EIdentifierNotHandled::Attribute, Kind);
			}
		}
	}

	// The value domains and signatures of the members of a `class`, `struct` or `interface` body, from the class's scope
	void VisitClassMembers(const VerseInc::CExprMacroCall& MacroCall, const FDefinition* Declaration)
	{
		// As TypeMembersQuery: the class the legacy compiler makes of the definition, and the members it makes in it
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		const bool bClass = Declaration != nullptr && GetClassMacroCall(Context, *Declaration, ClassKind) == &MacroCall;
		const TQueryHandle<FScope> ClassScope = bClass ? Context.Execute(ScopeQuery, MakeClassScopeKey(RootDefinition)) : Scope;
		const FTypeMembers NoMembers;
		const FTypeMembers& Members = bClass ? *Context.Execute(TypeMembersQuery, RootDefinition).Get() : NoMembers;

		for (const uLang::TSRef<VerseInc::CExpressionBase>& MemberAst : MacroCall.Clauses()[MacroCall.Clauses().Num() - 1].Exprs())
		{
			if (MemberAst->GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				continue;
			}
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*MemberAst);
			const SAstNodeRef MemberNode = MakeAstNodeRef(Root, Definition);
			const FTypeMember* Member = Members.Members.FindByPredicate([&MemberNode](const FTypeMember& Candidate) { return Candidate.Definition.Get()->Node.Id.Hash == MemberNode.Id.Hash; });

			// A member the legacy compiler makes no definition of, or one of a form no query handles, is analyzed by none
			const bool bMember = Member != nullptr && !Member->bNotHandled;
			const TQueryHandle<FDefinition> NoDefinition;
			FIdentifierWalk MemberWalk{Context, Project, ClassScope, Words, MemberNode, bMember ? Member->Definition : NoDefinition, false, Lines};
			MemberWalk.Forced = GetForced(bMember, EIdentifierNotHandled::DefinitionForm);

			// The class of a parametric type is in the function's scope (AnalyzeMacroCall_Class in the body of the function):
			// a member may name the function's parameters and type variables, as the analysis of the parameters left them
			if (MemberWalk.Forced == EIdentifierNotHandled::None && bClass && Declaration->Kind == EDeclarationKind::Function)
			{
				if (MemberFunction.bDefined)
				{
					MemberWalk.ClassFunction = &MemberFunction;
				}
				else
				{
					// TODO: the members of the class of a function whose parameters are not handled: parametric classes
					MemberWalk.Forced = EIdentifierNotHandled::Signature;
				}
			}
			MemberWalk.VisitClassMember(Definition, bMember ? Member->Definition.Get() : nullptr, bMember ? &Member->Definition : nullptr);
		}
	}

	// The value domains of the variants of the `union` the member is, from the union's scope
	void VisitUnionVariants(const VerseInc::CExprMacroCall& MacroCall)
	{
		// As TypeMembersQuery: the variants the legacy compiler makes
		const TQueryHandle<FScope> UnionScope = Context.Execute(ScopeQuery, MakeUnionScopeKey(RootDefinition));
		const FTypeMembers& Members = *Context.Execute(TypeMembersQuery, RootDefinition).Get();
		for (const uLang::TSRef<VerseInc::CExpressionBase>& MemberAst : MacroCall.Clauses()[0].Exprs())
		{
			const SAstNodeRef MemberNode = MakeAstNodeRef(Root, *MemberAst);
			const FTypeMember* Member = Members.Members.FindByPredicate([&MemberNode](const FTypeMember& Candidate) { return Candidate.Definition.Get()->Node.Id.Hash == MemberNode.Id.Hash; });
			if (Member == nullptr)
			{
				// No variant: nothing of it is analyzed
				TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(false, EIdentifierNotHandled::DefinitionForm));
				VisitType(*MemberAst, nullptr, false);
				continue;
			}

			// As UnionVariantTypeQuery. A value is an error, and is not analyzed.
			const int32 FirstLine = Lines.Num();
			FIdentifierWalk MemberWalk{Context, Project, UnionScope, Words, MemberNode, Member->Definition, false, Lines};
			MemberWalk.Forced = Forced;

			// The union of a parametric type is in the function's scope: a value domain may name the function's type variables
			if (MemberWalk.Forced == EIdentifierNotHandled::None && RootDefinition.Get()->Kind == EDeclarationKind::Function)
			{
				if (MemberFunction.bDefined)
				{
					MemberWalk.ClassFunction = &MemberFunction;
				}
				else
				{
					// TODO: the variants of the union of a function whose parameters are not handled
					MemberWalk.Forced = EIdentifierNotHandled::Signature;
				}
			}
			MemberWalk.VisitType(*static_cast<const VerseInc::CExprDefinition&>(*MemberAst).ValueDomain(), MemberWalk.ClassFunction, true);

			// The legacy compiler keeps no analyzed node of the value domain of a variant (CExprUnionVariant)
			for (int32 LineIndex = FirstLine; LineIndex < Lines.Num(); ++LineIndex)
			{
				Lines[LineIndex].bVariantValueDomain = Lines[LineIndex].Kind == EIdentifierLineKind::Identifier;
			}
		}
	}

	// A member of a class: Declaration is what it declares and Handle its handle, null of one that no query analyzes
	void VisitClassMember(const VerseInc::CExprDefinition& Definition, const FDefinition* Declaration, const TQueryHandle<FDefinition>* Handle)
	{
		VisitDefinitionSpecifiers(Definition, Declaration, Handle);

		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		while (Element != nullptr && (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var || Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Live))
		{
			Element = static_cast<const VerseInc::CExprUnaryOp&>(*Element).Operand().Get();
		}

		const bool bFunction = Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation;
		if (bFunction)
		{
			// As FunctionSignatureQuery of a method: its parameters and return type, from the function's scope in the class's
			VisitSignature(Definition, static_cast<const VerseInc::CExprInvocation&>(*Element), ClassFunction, Declaration != nullptr && Declaration->Kind == EDeclarationKind::Function);
		}
		else if (Definition.ValueDomain())
		{
			// As DataDefinitionTypeQuery of a data member: its value domain, from the class's scope
			const bool bData = Declaration != nullptr && GetDataMemberName(*Declaration) != nullptr;
			TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(bData, EIdentifierNotHandled::DefinitionForm));
			VisitType(*Definition.ValueDomain(), ClassFunction, bData);
		}

		// The default of a data member, the body of a method
		if (!bFunction && Definition.Value())
		{
			VisitDataValue(Definition, Declaration);
		}
		else if (Definition.Value() && (Definition.ValueDomain() || IsBodyValue(*Definition.Value())))
		{
			VisitFunctionBody(Definition, Declaration);
		}
	}

	// The line of the place VstNode is, among those from FirstLine on: a place has one line however many nodes are at it
	int32 FindOrAddPlace(const Vst::Node& VstNode, int32 FirstLine)
	{
		FIdentifierLine Place = MakeExpressionLine(VstNode);
		for (int32 Index = FirstLine; Index < Lines.Num(); ++Index)
		{
			const FIdentifierLine& Line = Lines[Index];
			if (Line.Kind == Place.Kind && Line.Row == Place.Row && Line.Column == Place.Column && Line.Text == Place.Text)
			{
				return Index;
			}
		}
		return Lines.Add(MoveTemp(Place));
	}

	// Node or the first node under it that is the analyzed node of Source, a desugared node of the value. -1 if none.
	static int32 FindAnalyzedNode(const FAnalyzedExpression& Value, int32 Node, const VerseInc::CAstNode& Source)
	{
		if (Value.Nodes[Node].bMapped && Value.FindVstNode(Node) == nullptr && Value.GetSource(Node) == &Source)
		{
			return Node;
		}
		for (const int32 Child : Value.GetChildren(Node))
		{
			const int32 Found = FindAnalyzedNode(Value, Child, Source);
			if (Found != -1)
			{
				return Found;
			}
		}
		return -1;
	}

	// Whether Target is Node or under it
	static bool IsNodeUnder(const FAnalyzedExpression& Value, int32 Node, int32 Target)
	{
		if (Node == Target)
		{
			return true;
		}
		for (const int32 Child : Value.GetChildren(Node))
		{
			if (IsNodeUnder(Value, Child, Target))
			{
				return true;
			}
		}
		return false;
	}

	static bool HasAnalyzedNode(const FAnalyzedExpression& Value, int32 Node, const VerseInc::CAstNode& Source)
	{
		return FindAnalyzedNode(Value, Node, Source) != -1;
	}

	// Whether Target is a node of the parameters of a function definition that is Node or under it
	// Node, the node at the place of a definition, is an error with nothing under it that no local has: nothing of the
	// definition is analyzed, and no definition is made
	static bool IsErrorOfNoLocal(const FAnalyzedExpression& Value, int32 Node)
	{
		return Node != -1 && Value.Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Error_ && Value.GetChildren(Node).Num() == 0
			&& !Value.AnalyzedLocals.ContainsByPredicate([Node](const FAnalyzedLocal& Local) { return Local.Node == Node; });
	}

	static bool IsParameterNode(const FAnalyzedExpression& Value, int32 Node, int32 Target)
	{
		if (Value.Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Definition_Function && IsNodeUnder(Value, Value.GetFunctionDefinition(Node).Element, Target))
		{
			return true;
		}
		for (const int32 Child : Value.GetChildren(Node))
		{
			if (IsParameterNode(Value, Child, Target))
			{
				return true;
			}
		}
		return false;
	}

	// The value of a data definition or the body of a function as the desugarer made it: a line per identifier, and one per
	// place, a Vst node that a node of the value is mapped to. Reason: why no place has its analyzed nodes, None if the
	// value is analyzed; a place that no analyzed node is at stays unresolved.
	// Value: the analyzed value, null of a value that is not handled, whose identifiers have the reason too. An
	// identifier of an analyzed value has what the analyzed node at it means, and is unresolved if that means no definition.
	// One the analysis kept no node of is unresolved, the word of a built-in macro, and has the reason `invalid expression`
	// under a value an error is reported of. The lookup is not asked again. bGenerator: Node is a filter that says what an
	// iteration goes over (ListIterationGenerators). bValueDomain: under the value domain of a local that the analysis kept
	// the nodes of, which is in type position: its identifiers, with what their nodes mean, and no place but those of its
	// nodes (VisitAnalyzedValue). The word of a type former is no identifier there.
	void VisitValuePlaces(const VerseInc::CAstNode& Node, int32 FirstLine, EIdentifierNotHandled Reason, const FAnalyzedExpression* Value, const TMap<const Vst::Node*, int32>& Identifiers,
		bool bGenerator = false, bool bValueDomain = false)
	{
		if (bValueDomain && Node.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			// A definition in type position: its name is no use of a name, and its value is not in the dump (VisitInnerDefinition)
			const VerseInc::CExprDefinition& Inner = static_cast<const VerseInc::CExprDefinition&>(Node);
			const VerseInc::CExpressionBase* Element = Inner.Element().Get();
			while (Element != nullptr && (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var || Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Live))
			{
				Element = static_cast<const VerseInc::CExprUnaryOp&>(*Element).Operand().Get();
			}

			// The function of a `type{..}` that the analysis made a function of, and a parameter of it: the types are what the
			// function's signature says, as of a function written in the value
			FFunctionState TypeFunctionState;
			const int32 InnerNode = Value != nullptr ? FindAnalyzedNode(*Value, Value->Root, Inner) : -1;
			const bool bTypeFunction = InnerNode != -1 && Value->Nodes[InnerNode].GetNodeType() == VerseInc::EAstNodeType::Definition_Function
				&& MakeBodyFunctionState(Context, Project, Value->GetFunctionDefinition(InnerNode).Function, TypeFunctionState);
			TypeFunctionState.Enclosing = GetValueFunction();
			const bool bSignatureType = bTypeFunction || (InnerNode != -1 && LocalFunction != nullptr && IsParameterNode(*Value, Value->Root, InnerNode));
			TGuardValue<FFunctionState*> TypeFunctionGuard(LocalFunction, bTypeFunction ? &TypeFunctionState : LocalFunction);
			const TArray<TQueryHandle<FDefinition>> TypeBodyFunctions =
				bTypeFunction ? GetEarlierBodyFunctions(Context, Project, *Value->GetFunctionDefinition(InnerNode).Function.Get()) : TArray<TQueryHandle<FDefinition>>();
			TGuardValue<const TArray<TQueryHandle<FDefinition>>*> TypeBodyFunctionsGuard(BodyFunctions, bTypeFunction ? &TypeBodyFunctions : BodyFunctions);
			if (Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
			{
				VisitValuePlaces(*static_cast<const VerseInc::CExprInvocation&>(*Element).GetArgument(), FirstLine, Reason, Value, Identifiers, false, true);
			}
			if (Inner.ValueDomain() && bSignatureType)
			{
				VisitValueDomain(Inner, Reason, Value);
			}
			else if (Inner.ValueDomain())
			{
				VisitValuePlaces(*Inner.ValueDomain(), FirstLine, Reason, Value, Identifiers, false, true);
			}
			return;
		}

		if (const Vst::Node* VstNode = Node.GetMappedVstNode().Get())
		{
			if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node);
				const int32* Analyzed = Identifiers.Find(VstNode);
				if (Value == nullptr)
				{
					// As its places
					AddNotHandled(Identifier, Reason);
				}
				else if (Analyzed == nullptr)
				{
					if (Reason == EIdentifierNotHandled::InvalidExpression && !HasAnalyzedNode(*Value, Value->Root, Identifier))
					{
						AddNotHandled(Identifier, Reason);
					}
					else
					{
						AddLine(Identifier, "unresolved");
					}
				}
				else if (Value->Nodes[*Analyzed].GetNodeType() == VerseInc::EAstNodeType::Error_)
				{
					if (FIdentifierLine* Line = AddLine(Identifier, "error"))
					{
						const uint64 Source = Value->Nodes[*Analyzed].Source.Hash;
						Line->bBeforeLocal = Value->UsesBeforeLocal.ContainsByPredicate([Source](const FUseBeforeLocal& Use) { return Use.Source.Hash == Source; });
					}
				}
				else if (Value->Nodes[*Analyzed].GetNodeType() == VerseInc::EAstNodeType::Identifier_OverloadedFunction)
				{
					// The functions it means
					uLang::CUTF8StringBuilder Text;
					Text.Append("overloads ");
					const char* Separator = "";
					for (const TQueryHandle<FDefinition>& Function : Value->GetFunctionOverloads(*Analyzed))
					{
						bool bHasKind = false;
						Text.Append(Separator);
						Text.Append(GetDefinitionText(Context, *Function.Get(), nullptr, true, bHasKind));
						Separator = ", ";
					}
					AddLine(Identifier, Text.MoveToString());
				}
				else
				{
					// A parameter is what its node says it is
					const TQueryHandle<FDefinition>& DefinitionHandle = Value->GetIdentifier(*Analyzed).Definition;
					const FDefinition& Definition = *DefinitionHandle.Get();
					const EDefinitionKind ParameterKind =
						Value->Nodes[*Analyzed].GetNodeType() == VerseInc::EAstNodeType::Identifier_TypeVariable ? EDefinitionKind::TypeVariable : EDefinitionKind::Data;

					// The key or the value of an iteration whose definition stays one has no node of its own
					const int32 Local = IsLocal(Definition) ? Value->FindLocal(DefinitionHandle) : -1;
					const int32 LocalNode = Local != -1 ? Value->AnalyzedLocals[Local].Node : -1;
					const bool bWithPlace = LocalNode == -1
						|| (Value->Nodes[LocalNode].GetNodeType() != VerseInc::EAstNodeType::Definition && !IsBindingWithNoAnnotation(*Value, LocalNode, Definition));
					AddDefinition(Identifier, Definition, false, IsFunctionMember(Definition) ? &ParameterKind : nullptr, bWithPlace);
				}
			}

			if (!bValueDomain)
			{
				FIdentifierLine& Place = Lines[FindOrAddPlace(*VstNode, FirstLine)];
				Place.NotHandled = Reason;
				Place.Resolution = Reason == EIdentifierNotHandled::None ? "unresolved" : "";
			}

			// The right side of a definition under the value, where the legacy analyzer maps the node that applies the return
			// type of a function
			if (!bValueDomain && Node.GetNodeType() == VerseInc::EAstNodeType::Definition && VstNode->IsA<Vst::Definition>())
			{
				FIdentifierLine& RightPlace = Lines[FindOrAddPlace(*VstNode->As<Vst::Definition>().GetOperandRight(), FirstLine)];
				RightPlace.NotHandled = Reason;
				RightPlace.Resolution = Reason == EIdentifierNotHandled::None ? "unresolved" : "";
			}
		}

		// The value domain of a definition under the value is in type position: its identifiers, and no place. One the
		// analysis kept the nodes of has what they mean, and is a value where it evaluates to no type. What an iteration goes
		// over is a value.
		const VerseInc::CExprDefinition* Definition = !bGenerator && Node.GetNodeType() == VerseInc::EAstNodeType::Definition ? static_cast<const VerseInc::CExprDefinition*>(&Node) : nullptr;
		TArray<const VerseInc::CAstNode*, TInlineAllocator<4>> Generators;
		if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall)
		{
			ListIterationGenerators(static_cast<const VerseInc::CExprMacroCall&>(Node), Generators);
		}
		// The word of a type former in a value domain: as in type position, no line, and one that may be a use of a name has
		// one the legacy side may not have. The name of a built-in macro has none either.
		const VerseInc::CExpressionBase* Word = bValueDomain && Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation ? static_cast<const VerseInc::CExprInvocation&>(Node).GetCallee().Get() : nullptr;
		const ETypeFormerCall TypeFormer = Word != nullptr ? GetTypeFormerCall(Context, Project, GetScope(GetValueFunction()), *Word) : ETypeFormerCall::None;
		const VerseInc::CExpressionBase* MacroWord = bValueDomain && Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall ? static_cast<const VerseInc::CExprMacroCall&>(Node).Name().Get() : nullptr;
		MacroWord = MacroWord != nullptr && IsMacroWord(*MacroWord) ? MacroWord : nullptr;

		// A function written in the value: its parameters and type variables are what its signature says
		FFunctionState LocalFunctionState;
		const int32 FunctionNode = Definition != nullptr && Value != nullptr ? FindAnalyzedNode(*Value, Value->Root, *Definition) : -1;
		const bool bLocalFunction = FunctionNode != -1 && Value->Nodes[FunctionNode].GetNodeType() == VerseInc::EAstNodeType::Definition_Function
			&& MakeBodyFunctionState(Context, Project, Value->GetFunctionDefinition(FunctionNode).Function, LocalFunctionState);
		LocalFunctionState.Enclosing = GetValueFunction();
		TGuardValue<FFunctionState*> LocalFunctionGuard(LocalFunction, bLocalFunction ? &LocalFunctionState : LocalFunction);
		const TArray<TQueryHandle<FDefinition>> LocalBodyFunctions =
			bLocalFunction ? GetEarlierBodyFunctions(Context, Project, *Value->GetFunctionDefinition(FunctionNode).Function.Get()) : TArray<TQueryHandle<FDefinition>>();
		TGuardValue<const TArray<TQueryHandle<FDefinition>>*> BodyFunctionsGuard(BodyFunctions, bLocalFunction ? &LocalBodyFunctions : BodyFunctions);
		Node.VisitChildrenLambda([this, FirstLine, Reason, Value, Definition, bValueDomain, Word, TypeFormer, MacroWord, &Generators, &Identifiers](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			if (&Child == MacroWord)
			{
				return;
			}
			if (&Child == Word && TypeFormer != ETypeFormerCall::None)
			{
				if (TypeFormer == ETypeFormerCall::NotHandled)
				{
					const int32 NumLines = Lines.Num();
					VisitValuePlaces(Child, FirstLine, Reason, Value, Identifiers, false, true);
					for (int32 Index = NumLines; Index < Lines.Num(); ++Index)
					{
						Lines[Index].bMayBeNoUse = true;
					}
				}
			}
			else if (Definition != nullptr && &Child == Definition->ValueDomain().Get())
			{
				const int32 Analyzed = Value != nullptr ? FindAnalyzedNode(*Value, Value->Root, *Definition) : -1;
				if (Analyzed != -1 && Value->Nodes[Analyzed].GetNodeType() == VerseInc::EAstNodeType::Definition_Data && Value->GetDataDefinition(Analyzed).ValueDomain != -1)
				{
					VisitValuePlaces(Child, FirstLine, Reason, Value, Identifiers, false, true);
				}
				else if (Value != nullptr
					&& ((!IsDefinitionLhsDefineable(*Definition) && !(Analyzed != -1 && IsParameterNode(*Value, Value->Root, Analyzed))) || IsErrorOfNoLocal(*Value, Analyzed)))
				{
					// An error that keeps the value domain as it is written: its identifiers, which mean nothing. A parameter
					// with no name of a function written in the value is none.
					VisitValuePlaces(Child, FirstLine, Reason, Value, Identifiers, false, true);
				}
				else
				{
					VisitValueDomain(*Definition, Reason, Value);
				}
			}
			else
			{
				VisitValuePlaces(Child, FirstLine, Reason, Value, Identifiers, Generators.Contains(&Child), bValueDomain);
			}
		});
	}

	// The filters of MacroCall that say what an iteration goes over, `X : Domain` and `Key -> Value : Domain`, where it is a
	// `for` or a `first` as AnalyzeMacroCall_For and AnalyzeMacroCall_First come to their filters (LSA:18690-18735): those of
	// the first of two clauses, and of one clause those DesugarBraceIterationForm leaves as they are (LSA:18595-18688). The
	// legacy dump has the same (LegacyIdentifiers.cpp).
	void ListIterationGenerators(const VerseInc::CExprMacroCall& MacroCall, TArray<const VerseInc::CAstNode*, TInlineAllocator<4>>& OutGenerators) const
	{
		const int32 NumClauses = MacroCall.Clauses().Num();
		if (!IsMacroWord(*MacroCall.Name()) || NumClauses < 1 || NumClauses > 2)
		{
			return;
		}
		const VerseInc::CExprIdentifierUnresolved& MacroName = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*MacroCall.Name());
		const uLang::CUTF8StringView Name = MacroName._Symbol.GetText();
		if (MacroName.Qualifier() || (!(Words.ForMacro.ToStringView() == Name) && !(Words.MacroWords.FirstWord.ToStringView() == Name)))
		{
			return;
		}

		const VerseInc::CExprMacroCall::CClause& Clause = MacroCall.Clauses()[0];
		const bool bMakeTuple = Clause.Exprs().Num() > 1 && Clause.Form() == VerseLegacy::Verse::Vst::Clause::EForm::NoSemicolonOrNewline;
		for (int32 Index = 0; Index < Clause.Exprs().Num(); ++Index)
		{
			const VerseInc::CExpressionBase& Filter = *Clause.Exprs()[Index];
			if (Filter.GetNodeType() != VerseInc::EAstNodeType::Definition)
			{
				continue;
			}
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Filter);
			if (Definition.Value() || !Definition.ValueDomain() || !IsIterationGenerator(Definition))
			{
				continue;
			}

			// Of one clause the last, or each between commas, is the value of a name where it is no definition of an
			// identifier or of an arrow to one
			const bool bBody = NumClauses == 1 && (bMakeTuple || Index == Clause.Exprs().Num() - 1);
			const bool bArrow = Definition.Element()->GetNodeType() == VerseInc::EAstNodeType::Invoke_Arrow;
			if (!bBody || !bArrow || static_cast<const VerseInc::CExprArrow&>(*Definition.Element()).Range()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
			{
				OutGenerators.Add(&Filter);
			}
		}
	}

	// The value domain of Definition, a definition under a value or a body. Where the analysis made a local of the
	// definition it is analyzed as a type, from the scope the root is analyzed in and as what is under the value domain
	// (AnalyzeDefinition). Else its identifiers have what those of the value have: Reason and Value as VisitValuePlaces
	// has them. An argument of an archetype makes no local: its node is a definition that is no data definition.
	// A binding of several in a pattern of `case` has a local whose node is mapped to nothing, and is in the value.
	void VisitValueDomain(const VerseInc::CExprDefinition& Definition, EIdentifierNotHandled Reason, const FAnalyzedExpression* Value)
	{
		const int32 Analyzed = Value != nullptr ? FindAnalyzedNode(*Value, Value->Root, Definition) : -1;

		// `set M[K] : false` that the analysis made the call that removes the key of: the tree has the call under `set` and
		// no node at the definition's place, or with removal off an error there that has no child. `false` is no type, and
		// no node is made of it.
		if (Value != nullptr && Reason == EIdentifierNotHandled::None && Definition.Element() && Definition.Element()->GetNodeType() == VerseInc::EAstNodeType::Invoke_Set
			&& Definition.ValueDomain()->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			const VerseInc::CExpressionBase* Operand = static_cast<const VerseInc::CExprSet&>(*Definition.Element()).Operand().Get();
			const bool bRemoval = Analyzed == -1 ? Operand != nullptr && HasAnalyzedNode(*Value, Value->Root, *Operand)
				: Value->Nodes[Analyzed].GetNodeType() == VerseInc::EAstNodeType::Error_ && Value->GetChildren(Analyzed).Num() == 0;
			if (bRemoval)
			{
				AddLine(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Definition.ValueDomain()), "unresolved");
				return;
			}
		}
		// A parameter of a function written in the value has its type from the function's signature
		bool bAnalyzed = Analyzed != -1 && (Value->Nodes[Analyzed].GetNodeType() != VerseInc::EAstNodeType::Definition || IsParameterNode(*Value, Value->Root, Analyzed));
		if (!bAnalyzed && Value != nullptr)
		{
			for (const FAnalyzedLocal& Local : Value->AnalyzedLocals)
			{
				bAnalyzed |= Local.Node != -1 && Value->GetSource(Local.Node) == &Definition && IsNodeUnder(*Value, Value->Root, Local.Node);
			}
		}
		const bool bReason = !bAnalyzed && (Value == nullptr || Reason == EIdentifierNotHandled::InvalidExpression);
		TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, bReason ? Reason : Forced);
		TGuardValue<SAstNodeRef> RootGuard(Root, MakeAstNodeRef(Root, *Definition.ValueDomain()));
		VisitType(*Definition.ValueDomain(), GetValueFunction(), bAnalyzed);
	}

	// Whether Node of Value is what a Vst identifier became, which then has a line: an identifier node, or an error, that is
	// mapped to one. OutVstNode: the Vst identifier.
	static bool IsIdentifierOfVst(const FAnalyzedExpression& Value, int32 Node, const Vst::Node*& OutVstNode)
	{
		const FAnalyzedNode& Analyzed = Value.Nodes[Node];
		if (!Analyzed.bMapped || !(IsIdentifierNode(Analyzed.GetNodeType()) || Analyzed.GetNodeType() == VerseInc::EAstNodeType::Identifier_OverloadedFunction
			|| Analyzed.GetNodeType() == VerseInc::EAstNodeType::Error_))
		{
			return false;
		}
		OutVstNode = Value.GetMappedVstNode(Node);
		return OutVstNode != nullptr && OutVstNode->IsA<Vst::Identifier>();
	}

	// A node of an analyzed value
	struct FValueNode
	{
		int32 Node;

		// How far under the value
		int32 Depth;

		// The Vst node of the line the node is in
		const Vst::Node* Place;
	};

	// Whether Node of Value evaluates to a type: its type is a type of types. As the legacy dump asks of the value domain of
	// a data definition.
	static bool IsTypeNode(const FAnalyzedExpression& Value, int32 Node)
	{
		TQueryHandle<FType> Type = Value.Nodes[Node].ResultType;
		while (!Type.IsNullOrEmpty() && Type.Get()->Kind == ETypeKind::Alias)
		{
			Type = Type.Get()->As<FAliasType>()->AliasedType;
		}
		return !Type.IsNullOrEmpty() && Type.Get()->Kind == ETypeKind::TypeType;
	}

	// Node and the nodes under it in pre-order, each with its own Vst node as its place, or that of the first node under it
	// that has one. Returns Node's place. What an iteration goes over is a node under the definition of its variable.
	// bTypes: also the value domain of a data definition that is a type, which has no place.
	const Vst::Node* ListValueNodes(const FAnalyzedExpression& Value, int32 Node, int32 Depth, TArray<FValueNode>& OutNodes, bool bTypes = false) const
	{
		const Vst::Node* Place = Value.GetMappedVstNode(Node);
		const int32 Index = OutNodes.Add(FValueNode{Node, Depth, Place});
		const int32 ValueDomain = !bTypes && Value.Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Definition_Data ? Value.GetDataDefinition(Node).ValueDomain : -1;
		for (const int32 Child : Value.GetChildren(Node))
		{
			if (Child == ValueDomain && IsTypeNode(Value, Child))
			{
				continue;
			}
			const Vst::Node* ChildPlace = ListValueNodes(Value, Child, Depth + 1, OutNodes, bTypes);
			Place = Place != nullptr ? Place : ChildPlace;
		}
		OutNodes[Index].Place = Place;
		return Place;
	}

	// "CExprNumber type Int(5..5) IntValue 5": the class of an analyzed node, its result type, its effects, and what its
	// class adds, by the names of VisitImmediates of the legacy class. bWithDefinition: also the definition it means, for
	// one with no `ident` line. Last "CanFail" of a node that can fail.
	void AppendAnalyzedNode(uLang::CUTF8StringBuilder& Text, const FAnalyzedExpression& Value, int32 Index, bool bWithDefinition) const
	{
		const FAnalyzedNode& Node = Value.Nodes[Index];
		Text.Append(VerseInc::GetAstNodeTypeInfo(Node.GetNodeType())._CppClassName);
		Text.Append(" type ");

		// An error has no type here, and the unknown type there (CExprError)
		Text.Append(Node.GetNodeType() == VerseInc::EAstNodeType::Error_ && Node.ResultType.IsNullOrEmpty() ? "Unknown" : DumpType(Node.ResultType));

		const char* Separator = " effects ";
		for (int32 Effect = 0; Effect < EVerseEffectNum; ++Effect)
		{
			if (Node.Effects[static_cast<EVerseEffect>(Effect)])
			{
				Text.Append(Separator);
				Text.Append(ToString(static_cast<EVerseEffect>(Effect)));
				Separator = ",";
			}
		}

		if (Node.GetNodeType() == VerseInc::EAstNodeType::Literal_Number)
		{
			const FAnalyzedNumber& Number = Value.GetNumber(Index);
			if (Number.bFloat)
			{
				Text.AppendFormat(" FloatValue %.17g", Number.FloatValue);
			}
			else
			{
				Text.AppendFormat(" IntValue %lld", static_cast<long long>(Number.IntValue));
			}
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Literal_Char)
		{
			Text.AppendFormat(" CodePoint %u", Value.GetCodePoint(Index));
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Literal_String)
		{
			Text.AppendFormat(" String \"%s\"", uLang::VerseStringEscaping::EscapeString(Value.GetString(Index)).AsCString());
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Literal_Path)
		{
			Text.AppendFormat(" Path %s", Value.GetPath(Index).AsCString());
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_Type)
		{
			const FAnalyzedInvokeType& InvokeType = Value.GetInvokeType(Index);
			Text.Append(" NegativeType ");
			Text.Append(DumpType(InvokeType.NegativeType));
			Text.Append(InvokeType.bIsFallible ? " bIsFallible true" : " bIsFallible false");
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Literal_Logic)
		{
			Text.Append(Value.GetLogic(Index).Value ? " Value true" : " Value false");
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_TupleElement)
		{
			Text.AppendFormat(" ElemIdx %lld", static_cast<long long>(Value.GetTupleElement(Index).ElemIdx));
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation)
		{
			if (Value.GetArchetypeInstantiation(Index).bIsDynamicConcreteType)
			{
				Text.Append(" bIsDynamicConcreteType");
			}
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_BinaryArithmetic)
		{
			using EOp = VerseInc::CExprBinaryArithmetic::EOp;
			const EOp Op = static_cast<EOp>(Value.GetInvocation(Index).Op);
			Text.AppendFormat(" Op %s", Op == EOp::Add ? "Add" : Op == EOp::Sub ? "Sub" : Op == EOp::Mul ? "Mul" : "Div");
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_Comparison)
		{
			Text.AppendFormat(" Op %s", VerseLegacy::Verse::Vst::BinaryCompareOpAsCString(static_cast<VerseInc::CExprComparison::EOp>(Value.GetInvocation(Index).Op)));
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation || Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_UnaryArithmetic
			|| Node.GetNodeType() == VerseInc::EAstNodeType::Invoke_QueryValue)
		{
			// The classes that print what CExprInvocation has. Its other subclasses print their operator alone.
			using EBracketingStyle = VerseInc::CExprInvocation::EBracketingStyle;
			const FAnalyzedInvocation& Invocation = Value.GetInvocation(Index);
			const EBracketingStyle Style = static_cast<EBracketingStyle>(Invocation.CallsiteBracketStyle);
			Text.AppendFormat(" CallsiteBracketStyle %s", Style == EBracketingStyle::Parentheses ? "Parentheses" : Style == EBracketingStyle::SquareBrackets ? "SquareBrackets" : "Undefined");
			if (!Invocation.ResolvedCalleeType.IsNullOrEmpty())
			{
				Text.Append(" ResolvedCalleeType ");
				Text.Append(DumpType(Invocation.ResolvedCalleeType));
			}
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Function)
		{
			Text.Append(Value.GetIdentifier(Index).bSuperQualified ? " bSuperQualified true" : " bSuperQualified false");

			// As _InstantiatedTypeVariables, which PrintAst of the legacy compiler does not print
			const char* TypeVariableSeparator = " InstantiatedTypeVariables (";
			for (const FInstantiatedTypeVariable& TypeVariable : Value.GetInstantiatedTypeVariables(Index))
			{
				Text.Append(TypeVariableSeparator);
				Text.Append(DumpType(TypeVariable.NegativeType));
				Text.Append(", ");
				Text.Append(DumpType(TypeVariable.PositiveType));
				Text.Append(")");
				TypeVariableSeparator = " (";
			}
		}
		else if (Node.GetNodeType() == VerseInc::EAstNodeType::Assignment)
		{
			Text.AppendFormat(" Op %s", VerseLegacy::Verse::Vst::AssignmentOpAsCString(static_cast<VerseInc::CExprAssignment::EOp>(Value.GetAssignment(Index).Op)));
		}

		if (Node.GetNodeType() == VerseInc::EAstNodeType::Definition_Data)
		{
			// As CExprDataDefinition::_DataMember: the local, which is data whatever node it is made of
			bool bHasKind = false;
			const FDefinition& DataMember = *Value.GetDataDefinition(Index).Definition.Get();
			const EDefinitionKind DataKind = EDefinitionKind::Data;
			Text.Append(" DataMember ");
			Text.Append(GetDefinitionText(Context, DataMember, &DataKind, !IsBindingWithNoAnnotation(Value, Index, DataMember), bHasKind));
		}

		if (bWithDefinition && IsIdentifierNode(Node.GetNodeType()))
		{
			bool bHasKind = false;
			const FDefinition& Definition = *Value.GetIdentifier(Index).Definition.Get();
			const EDefinitionKind ParameterKind = Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_TypeVariable ? EDefinitionKind::TypeVariable : EDefinitionKind::Data;
			// A local is data, whatever node it is made of
			const int32 Local = IsLocal(Definition) ? Value.FindLocal(Value.GetIdentifier(Index).Definition) : -1;
			const int32 LocalNode = Local != -1 ? Value.AnalyzedLocals[Local].Node : -1;
			Text.AppendFormat(" %s ", GetDefinitionField(Node.GetNodeType()));
			Text.Append(GetDefinitionText(Context, Definition, IsFunctionMember(Definition) || IsLocal(Definition) ? &ParameterKind : nullptr,
				LocalNode == -1 || !IsBindingWithNoAnnotation(Value, LocalNode, Definition), bHasKind));
		}

		if (Value.CanFail(Index, GetUploadedAtFNVersion(*Scope.Get())))
		{
			Text.Append(" CanFail");
		}
	}

	// Whether Node is a variant of an instance of a parametric union: the function that makes it
	static bool IsInstanceVariant(const FAnalyzedNode& Node)
	{
		if (Node.GetNodeType() != VerseInc::EAstNodeType::Literal_UnionVariant || Node.ResultType.IsNullOrEmpty())
		{
			return false;
		}
		const FFunctionType* Constructor = GetNormalType(Node.ResultType).Get()->As<FFunctionType>();
		const FUnionType* Union = Constructor != nullptr ? GetNormalType(Constructor->ReturnType).Get()->As<FUnionType>() : nullptr;
		return Union != nullptr && IsInstance(*Union);
	}

	// The name PrintAst of the legacy compiler gives the definition of an identifier node
	static const char* GetDefinitionField(VerseInc::EAstNodeType Type)
	{
		return Type == VerseInc::EAstNodeType::Identifier_Enum ? "Enumeration"
			: Type == VerseInc::EAstNodeType::Identifier_Module ? "Module"
			: Type == VerseInc::EAstNodeType::Identifier_ModuleAlias ? "ModuleAlias"
			: Type == VerseInc::EAstNodeType::Identifier_Class ? "Class"
			: Type == VerseInc::EAstNodeType::Identifier_TypeAlias ? "TypeAlias"
			: Type == VerseInc::EAstNodeType::Identifier_Data ? "DataDefinition"
			: Type == VerseInc::EAstNodeType::Identifier_TypeVariable ? "TypeVariable"
			: Type == VerseInc::EAstNodeType::Identifier_Function ? "Function"
			: Type == VerseInc::EAstNodeType::Literal_Enum ? "Enumerator"
			: Type == VerseInc::EAstNodeType::Identifier_Union ? "Union"
			: Type == VerseInc::EAstNodeType::Literal_UnionVariant ? "Variant"
			: "Definition";
	}

	// At each place of an analyzed value the nodes that are there, in pre-order. A node is at its own Vst node, one with
	// none where the first node under it that has one is, and one with none under it either where the nearest node above
	// it is. DefinitionVst: where the definition is, the node above the value.
	// Between two nodes of a line is how the second is under the first in the tree: " > " a level down, " >> " two, " , " at
	// the same depth, " ^ " a level up.
	void VisitAnalyzedValue(const FAnalyzedExpression& Value, const Vst::Node* DefinitionVst, int32 FirstLine)
	{
		TArray<FValueNode> Nodes;
		ListValueNodes(Value, Value.Root, 0, Nodes);

		TArray<bool> NodesOfMethodWithInstanceOfItsClass;
		MarkNodesWithTypeFrom(Value, IsMethodWithInstanceOfItsClass, NodesOfMethodWithInstanceOfItsClass);
		TArray<bool> NodesOfUntypedBinding;
		MarkNodesOfUntypedBinding(Value, NodesOfUntypedBinding);

		TArray<bool> NodesOfWeakMapVar;
		MarkNodesOfWeakMapVar(Value, NodesOfWeakMapVar);

		// What the type variables of those methods are instantiated with, and the types of those bindings and `var`s
		TArray<uLang::CUTF8String> MethodVariableTypes;
		TArray<uLang::CUTF8String> UntypedBindingTypes;
		TArray<uLang::CUTF8String> WeakMapTypes;
		for (int32 Node = 0; Node < Value.Nodes.Num(); ++Node)
		{
			if (IsMethodWithInstanceOfItsClass(Value, Node))
			{
				for (const FInstantiatedTypeVariable& TypeVariable : Value.GetInstantiatedTypeVariables(Node))
				{
					MethodVariableTypes.AddUnique(DumpType(TypeVariable.NegativeType));
					MethodVariableTypes.AddUnique(DumpType(TypeVariable.PositiveType));
				}
			}
			if (IsUseOfBindingWithNoAnnotation(Value, Node))
			{
				UntypedBindingTypes.AddUnique(DumpType(Value.Nodes[Node].ResultType));
			}
			if (IsUseOfWeakMapVar(Value, Node))
			{
				WeakMapTypes.AddUnique(DumpType(Value.Nodes[Node].ResultType));
			}
		}

		TArray<const Vst::Node*> PlaceAtDepth;
		TMap<int32, int32> LastDepthOfLine;
		for (FValueNode& ValueNode : Nodes)
		{
			if (ValueNode.Place == nullptr)
			{
				ValueNode.Place = ValueNode.Depth > 0 ? PlaceAtDepth[ValueNode.Depth - 1] : DefinitionVst;
			}
			PlaceAtDepth.SetNum(ValueNode.Depth + 1, EAllowShrinking::No);
			PlaceAtDepth[ValueNode.Depth] = ValueNode.Place;
			if (ValueNode.Place == nullptr)
			{
				continue;
			}

			const int32 LineIndex = FindOrAddPlace(*ValueNode.Place, FirstLine);
			uLang::CUTF8StringBuilder Chain;
			if (const int32* LastDepth = LastDepthOfLine.Find(LineIndex))
			{
				const int32 Down = ValueNode.Depth - *LastDepth;
				Chain.Append(Lines[LineIndex].Resolution.ToStringView());
				Chain.Append(' ');
				for (int32 Level = 0; Level < FMath::Max(FMath::Abs(Down), 1); ++Level)
				{
					Chain.Append(Down > 0 ? '>' : Down < 0 ? '^' : ',');
				}
				Chain.Append(' ');
			}
			const Vst::Node* VstIdentifier = nullptr;
			AppendAnalyzedNode(Chain, Value, ValueNode.Node, !IsIdentifierOfVst(Value, ValueNode.Node, VstIdentifier));
			Lines[LineIndex].Resolution = Chain.MoveToString();
			Lines[LineIndex].bInstanceVariant |= IsInstanceVariant(Value.Nodes[ValueNode.Node]);
			if (NodesOfMethodWithInstanceOfItsClass[ValueNode.Node])
			{
				Lines[LineIndex].bInstanceOfMethodClass = true;
				Lines[LineIndex].MethodVariableTypes = MethodVariableTypes;
			}
			if (NodesOfWeakMapVar[ValueNode.Node])
			{
				Lines[LineIndex].WeakMapTypes = WeakMapTypes;
			}
			if (NodesOfUntypedBinding[ValueNode.Node])
			{
				Lines[LineIndex].UntypedBindingTypes = UntypedBindingTypes;

				// The lines of the place: its expression, and the identifier that is written there
				const int32 Row = Lines[LineIndex].Row;
				const int32 Column = Lines[LineIndex].Column;
				for (int32 Index = FirstLine; Index < Lines.Num(); ++Index)
				{
					FIdentifierLine& Line = Lines[Index];
					Line.bUntypedBinding |= Index == LineIndex ? Line.Kind == EIdentifierLineKind::Expression : Line.Kind == EIdentifierLineKind::Identifier && Line.Row == Row && Line.Column == Column;
				}
			}
			LastDepthOfLine.Add(LineIndex, ValueNode.Depth);
		}
	}

	// The value of Definition, the root of an expression: at each place the analyzed nodes that are there, and of each
	// identifier what its node means. Reason: None of a root that is analyzed, `invalid expression` of one an error is
	// reported of, which each place then has, and else why it is not analyzed, which each place and identifier has.
	// Analyzed: the tree, null of a root with none. RootPlace: a place the analysis maps a node it makes around the value
	// to that no node of the desugarer has, or null.
	void VisitRoot(const VerseInc::CExprDefinition& Definition, EIdentifierNotHandled Reason, const FAnalyzedExpression* Analyzed, const Vst::Node* RootPlace)
	{
		VisitRootNode(*Definition.Value(), Definition.GetMappedVstNode().Get(), Reason, Analyzed, RootPlace);
	}

	// The first identifier in pre-order, of Node and of what is under it, that is mapped to each Vst identifier
	static void ListFirstIdentifiers(const VerseInc::CAstNode& Node, TMap<const Vst::Node*, const VerseInc::CAstNode*>& OutFirst)
	{
		const Vst::Node* VstNode = Node.GetMappedVstNode().Get();
		if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && VstNode != nullptr && VstNode->IsA<Vst::Identifier>() && !OutFirst.Contains(VstNode))
		{
			OutFirst.Add(VstNode, &Node);
		}
		Node.VisitChildrenLambda([&OutFirst](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
		{
			ListFirstIdentifiers(Child, OutFirst);
		});
	}

	// As VisitRoot, of RootNode, the root as the desugarer made it. OwnerVst: where a node of the tree that no place is at or
	// under is, the node above the root.
	void VisitRootNode(const VerseInc::CAstNode& RootNode, const Vst::Node* OwnerVst, EIdentifierNotHandled Reason, const FAnalyzedExpression* Analyzed, const Vst::Node* RootPlace)
	{
		const int32 FirstLine = Lines.Num();

		// The first node in pre-order of each Vst identifier that an identifier of the analyzed value became
		TMap<const Vst::Node*, int32> Identifiers;
		if (Analyzed != nullptr)
		{
			TArray<FValueNode> Nodes;
			ListValueNodes(*Analyzed, Analyzed->Root, 0, Nodes, /*bTypes =*/true);
			for (const FValueNode& ValueNode : Nodes)
			{
				const Vst::Node* VstIdentifier = nullptr;
				if (IsIdentifierOfVst(*Analyzed, ValueNode.Node, VstIdentifier) && !Identifiers.Contains(VstIdentifier))
				{
					Identifiers.Add(VstIdentifier, ValueNode.Node);
				}
			}

			// The desugarer maps an identifier it makes to the Vst identifier of another, the use of a parameter of a
			// localized message. The legacy dump has of both what the first of them became: where the node is of a later one,
			// the first stays as it is and both are unresolved.
			TMap<const Vst::Node*, const VerseInc::CAstNode*> FirstIdentifiers;
			ListFirstIdentifiers(RootNode, FirstIdentifiers);
			for (TMap<const Vst::Node*, int32>::TIterator It = Identifiers.CreateIterator(); It; ++It)
			{
				const VerseInc::CExpressionBase* Source = Analyzed->GetSource(It.Value());
				const VerseInc::CAstNode* const* First = FirstIdentifiers.Find(It.Key());
				if (First != nullptr && Source != nullptr && *First != Source && Source->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
				{
					It.RemoveCurrent();
				}
			}
		}

		VisitValuePlaces(RootNode, FirstLine, Reason, Analyzed, Identifiers);
		if (RootPlace != nullptr)
		{
			FIdentifierLine& Place = Lines[FindOrAddPlace(*RootPlace, FirstLine)];
			Place.NotHandled = Reason;
			Place.Resolution = Reason == EIdentifierNotHandled::None ? "unresolved" : "";
		}
		if (Reason == EIdentifierNotHandled::None)
		{
			check(Analyzed != nullptr);
			VisitAnalyzedValue(*Analyzed, OwnerVst, FirstLine);
		}
	}

	// An attribute with arguments, as an archetype, `@c{..}` or `<c{..}>`, and a call, `@f(..)`: its identifiers and the
	// places of its expression, as the value of a data definition has them, with the tree the checks of the attributes of
	// its definition had analyzed (DefinitionAttributeGlitchesQuery): the dump asks of none itself. One they have no tree
	// of has the reason `attribute arguments`. AttributesOf: the definition whose attributes it is among, null of one no
	// query analyzes. AttributeVst: the attribute as the parser made it. NotKnownKind: what it is an attribute of, "module",
	// where whether the legacy compiler keeps a node of it is not known (GetAttributesKept), and else null.
	void VisitAttributeArguments(const VerseInc::CExpressionBase& Expression, const Vst::Node& AttributeVst, const TQueryHandle<FDefinition>* AttributesOf, const char* NotKnownKind)
	{
		if (NotKnownKind != nullptr)
		{
			// As a specifier of the definition that is a name: `attribute of module`. The legacy side has the lines only if
			// the definition is the first explicit one.
			const int32 FirstLine = Lines.Num();
			VisitRootNode(Expression, &AttributeVst, EIdentifierNotHandled::Attribute, nullptr, nullptr);
			for (int32 Index = FirstLine; Index < Lines.Num(); ++Index)
			{
				Lines[Index].Resolution = NotKnownKind;
				Lines[Index].bMayBeNoUse = true;
			}
			return;
		}

		EIdentifierNotHandled Reason = EIdentifierNotHandled::AttributeArguments;
		TQueryHandle<FAttributeArguments> Arguments;
		if (Forced == EIdentifierNotHandled::None && AttributesOf != nullptr)
		{
			const uint64 Id = MakeAstNodeRef(Root, Expression).Id.Hash;
			const FAttributeValidationResult& Validation = *Context.Execute(DefinitionAttributeGlitchesQuery, Project, *AttributesOf).Get();
			if (const FAttributeWithArguments* Found = Validation.WithArguments.FindByPredicate([Id](const FAttributeWithArguments& Candidate) { return Candidate.Node.Hash == Id; }))
			{
				// A warning leaves the tree compared
				Arguments = Found->Arguments;
				const FGlitchList* Glitches = Arguments.GetMetadataHandle<FGlitchList>().Get();
				Reason = Glitches != nullptr && HasError(*Glitches) ? EIdentifierNotHandled::InvalidExpression : EIdentifierNotHandled::None;
			}
		}
		VisitRootNode(Expression, &AttributeVst, Reason, Reason != EIdentifierNotHandled::AttributeArguments ? &Arguments.Get()->Expression : nullptr, nullptr);
	}

	// Whether the legacy compiler keeps a node of the attributes of the member. It analyzes and drops those of a
	// `module{..}` definition after the first explicit one of its module (LSA:5275-5311), so one with arguments has no line.
	EAttributesKept GetAttributesKept(const FDefinition* Declaration)
	{
		const TQueryHandle<FModuleParts> Module = Declaration != nullptr && Declaration == RootDefinition.Get() ? GetDefinedModule(Context, RootDefinition) : TQueryHandle<FModuleParts>();
		if (Module.Identity.IsZero())
		{
			return EAttributesKept::Kept;
		}
		const FModulePart* NodePart = nullptr;
		if (GetModuleNodePart(*Module.Get(), NodePart))
		{
			return NodePart != nullptr && NodePart->bExplicitDefinition && NodePart->Definition == RootDefinition ? EAttributesKept::Kept : EAttributesKept::Dropped;
		}

		// TODO: which definition is the first explicit one, where a submodule is before a snippet (ModulePartsQuery): the one
		// explicit definition of a module is
		int32 NumExplicit = 0;
		for (const FModulePart& Part : Module.Get()->Parts)
		{
			NumExplicit += !Part.Definition.Identity.IsZero() && Part.bExplicitDefinition ? 1 : 0;
		}
		return NumExplicit == 1 ? EAttributesKept::Kept : EAttributesKept::NotKnown;
	}

	// Whether Value has an error node the desugarer made: the desugarer reported the error, and the root has no glitch of it
	static bool HasDesugaredError(const FAnalyzedExpression& Value)
	{
		for (int32 Node = 0; Node < Value.Nodes.Num(); ++Node)
		{
			const VerseInc::CExpressionBase* Source = Value.Nodes[Node].GetNodeType() == VerseInc::EAstNodeType::Error_ ? Value.GetSource(Node) : nullptr;
			if (Source != nullptr && Source->GetNodeType() == VerseInc::EAstNodeType::Error_)
			{
				return true;
			}
		}
		return false;
	}

	// The value of a data definition. Declaration is what the definition declares, null of one that no query analyzes.
	// As DataDefinitionValueQuery analyzed it. A value that is not handled has the reason `value`.
	void VisitDataValue(const VerseInc::CExprDefinition& Definition, const FDefinition* Declaration)
	{
		EIdentifierNotHandled Reason = EIdentifierNotHandled::Value;
		TQueryHandle<FDataDefinitionValue> Value;
		if (Forced == EIdentifierNotHandled::None && Declaration != nullptr && Declaration->Kind == EDeclarationKind::Data)
		{
			Value = Context.Execute(DataDefinitionValueQuery, Project, RootDefinition);
			if (Value.Get()->Kind != EDataDefinitionValueKind::NotHandled)
			{
				// A warning leaves the tree compared
				const FGlitchList* Glitches = Value.GetMetadataHandle<FGlitchList>().Get();
				const bool bError = (Glitches != nullptr && HasError(*Glitches))
					|| (Value.Get()->Kind == EDataDefinitionValueKind::Analyzed && HasDesugaredError(Value.Get()->Value));
				Reason = bError || Value.Get()->Kind != EDataDefinitionValueKind::Analyzed ? EIdentifierNotHandled::InvalidExpression : EIdentifierNotHandled::None;
			}
		}
		const FAnalyzedExpression* Analyzed = Reason != EIdentifierNotHandled::Value && Value.Get()->Kind == EDataDefinitionValueKind::Analyzed ? &Value.Get()->Value : nullptr;
		VisitRoot(Definition, Reason, Analyzed, nullptr);
	}

	// The body of a function. Declaration is what the definition declares, null of one that no query analyzes.
	// As FunctionBodyQuery analyzed it. A body that is not handled has the reason `body`. The right side of the definition
	// is a place: the node that applies the return type is mapped to it.
	void VisitFunctionBody(const VerseInc::CExprDefinition& Definition, const FDefinition* Declaration)
	{
		EIdentifierNotHandled Reason = EIdentifierNotHandled::Body;
		TQueryHandle<FFunctionBody> Body;
		if (Forced == EIdentifierNotHandled::None && Declaration != nullptr && Declaration->Kind == EDeclarationKind::Function)
		{
			Body = Context.Execute(FunctionBodyQuery, Project, RootDefinition);
			if (Body.Get()->Kind == EFunctionBodyKind::Analyzed)
			{
				// A warning leaves the tree compared
				const FGlitchList* Glitches = Body.GetMetadataHandle<FGlitchList>().Get();
				Reason = (Glitches != nullptr && HasError(*Glitches)) || HasDesugaredError(Body.Get()->Body) ? EIdentifierNotHandled::InvalidExpression : EIdentifierNotHandled::None;
			}
		}

		const Vst::Node* DefinitionVst = Definition.GetMappedVstNode().Get();
		const Vst::Node* RightVst = DefinitionVst != nullptr && DefinitionVst->IsA<Vst::Definition>() ? DefinitionVst->As<Vst::Definition>().GetOperandRight().Get() : nullptr;
		const int32 FirstLine = Lines.Num();
		VisitRoot(Definition, Reason, Reason != EIdentifierNotHandled::Body ? &Body.Get()->Body : nullptr, RightVst);
		if (Reason == EIdentifierNotHandled::None && IsCallOfNoParameter(Definition, *Declaration))
		{
			// What the type parameters of the callee are given: no bound of a type variable nothing has flowed into
			TArray<uLang::CUTF8String> InstanceBodyTypes;
			const FAnalyzedExpression& Value = Body.Get()->Body;
			for (int32 Node = 0; Node < Value.Nodes.Num(); ++Node)
			{
				if (Value.Nodes[Node].GetNodeType() != VerseInc::EAstNodeType::Identifier_Function)
				{
					continue;
				}
				for (const FInstantiatedTypeVariable& TypeVariable : Value.GetInstantiatedTypeVariables(Node))
				{
					for (const uLang::CUTF8String& Type : {DumpType(TypeVariable.NegativeType), DumpType(TypeVariable.PositiveType)})
					{
						if (Type != "Any" && Type != "False")
						{
							InstanceBodyTypes.AddUnique(Type);
						}
					}
				}
			}
			for (int32 Index = FirstLine; Index < Lines.Num(); ++Index)
			{
				if (Lines[Index].Kind == EIdentifierLineKind::Expression)
				{
					Lines[Index].InstanceBodyTypes = InstanceBodyTypes;
				}
			}
		}
		if (Reason == EIdentifierNotHandled::None && GetConstructedInstanceArchetype(Context, *Declaration) != nullptr)
		{
			for (int32 Index = FirstLine; Index < Lines.Num(); ++Index)
			{
				Lines[Index].bConstructedInstanceBody = Lines[Index].Kind == EIdentifierLineKind::Expression;
			}
		}
	}

	// Whether Definition, which Declaration is of, is a function of a module with no return type that is written with no
	// parameter and whose body is one call: `F() := c(int)`
	static bool IsCallOfNoParameter(const VerseInc::CExprDefinition& Definition, const FDefinition& Declaration)
	{
		if (Declaration.Kind != EDeclarationKind::Function || !IsModuleOrSnippet(*Declaration.Scope.Get()) || Definition.ValueDomain() || !Definition.Value()
			|| Definition.Value()->GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation || !Definition.Element()
			|| Definition.Element()->GetNodeType() != VerseInc::EAstNodeType::Invoke_Invocation)
		{
			return false;
		}
		const VerseInc::CExprInvocation& Definee = static_cast<const VerseInc::CExprInvocation&>(*Definition.Element());
		const VerseInc::CExpressionBase* Callee = Definee.GetCallee().Get();
		const VerseInc::CExpressionBase* Argument = Definee.GetArgument().Get();
		return Callee != nullptr && Callee->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved
			&& !static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Callee).Context()
			&& Argument != nullptr && Argument->GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple
			&& static_cast<const VerseInc::CExprMakeTuple&>(*Argument).GetSubExprs().IsEmpty();
	}

	// Whether the value of a function with no return type is its body: none of the forms VisitValue has a case for
	bool IsBodyValue(const VerseInc::CExpressionBase& Value) const
	{
		if (Value.GetNodeType() == VerseInc::EAstNodeType::MacroCall)
		{
			const VerseInc::CExpressionBase& MacroName = *static_cast<const VerseInc::CExprMacroCall&>(Value).Name();
			for (const uLang::CUTF8String& SuperTypeMacro : Words.SuperTypeMacros)
			{
				if (VerseInc::IsPlainIdentifier(MacroName, SuperTypeMacro))
				{
					return false;
				}
			}
			return !VerseInc::IsPlainIdentifier(MacroName, Words.StructMacro) && !VerseInc::IsPlainIdentifier(MacroName, Words.ModuleMacro)
				&& !VerseInc::IsPlainIdentifier(MacroName, Words.EnumMacro) && !VerseInc::IsPlainIdentifier(MacroName, Words.ScopedMacro)
				&& !VerseInc::IsPlainIdentifier(MacroName, Words.UnionMacro);
		}
		if (Value.GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			const VerseInc::CExpressionBase* Callee = static_cast<const VerseInc::CExprInvocation&>(Value).GetCallee().Get();
			return Callee == nullptr || !VerseInc::IsPlainIdentifier(*Callee, Words.ImportCall);
		}
		return true;
	}

	// What the value of Definition, which has no value domain, has in the dump. bFunction: the definition is a function, whose
	// value is its body unless it is a class.
	void VisitValue(const VerseInc::CExprDefinition& Definition, const FDefinition* Declaration, bool bFunction)
	{
		const VerseInc::CExpressionBase& Value = *Definition.Value();
		if (Value.GetNodeType() == VerseInc::EAstNodeType::MacroCall)
		{
			const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(Value);
			for (const uLang::CUTF8String& SuperTypeMacro : Words.SuperTypeMacros)
			{
				if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), SuperTypeMacro))
				{
					if (MacroCall.Clauses().Num() == 2)
					{
						// As SuperTypesQuery: each is a type expression in the scope the class is in, for the class of a
						// parametric type the function's
						FFunctionState FunctionState;
						FTypeExpressionScope SuperTypeScope;
						const bool bAnalyzed = Declaration != nullptr && Forced == EIdentifierNotHandled::None && GetSuperTypeScope(Context, Project, RootDefinition, FunctionState, SuperTypeScope);
						TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(bAnalyzed, EIdentifierNotHandled::SuperType));
						TGuardValue<bool> SuperTypeGuard(bSuperType, true);
						for (const uLang::TSRef<VerseInc::CExpressionBase>& SuperType : MacroCall.Clauses()[0].Exprs())
						{
							VisitType(*SuperType, SuperTypeScope.Function, bAnalyzed);
						}
					}
					if (MacroCall.Clauses().Num() > 0)
					{
						VisitClassMembers(MacroCall, Declaration);
					}
					return;
				}
			}
			if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.ModuleMacro))
			{
				// A `module{..}` that AnalyzeMacroCall_Module makes an error of: nothing in its body is analyzed
				if (!(Declaration != nullptr && bModulePart) && MacroCall.Clauses().Num() == 1)
				{
					TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(false, EIdentifierNotHandled::DefinitionForm));
					for (const uLang::TSRef<VerseInc::CExpressionBase>& Member : MacroCall.Clauses()[0].Exprs())
					{
						VisitMember(*Member, nullptr);
					}
				}
				return;
			}
			if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.StructMacro))
			{
				// The super types of a struct are never analyzed
				if (MacroCall.Clauses().Num() > 0)
				{
					VisitClassMembers(MacroCall, Declaration);
				}
				return;
			}
			if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.EnumMacro))
			{
				// An enum has no super types. The attributes of each enumerator the legacy compiler makes.
				const bool bEnum = Declaration != nullptr && GetEnumMacroCall(Context, *Declaration) == &MacroCall;
				const FTypeMembers NoMembers;
				const FTypeMembers& Members = bEnum ? *Context.Execute(TypeMembersQuery, RootDefinition).Get() : NoMembers;
				for (const VerseInc::CExprMacroCall::CClause& Clause : MacroCall.Clauses())
				{
					for (const uLang::TSRef<VerseInc::CExpressionBase>& Enumerator : Clause.Exprs())
					{
						if (Enumerator->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
						{
							const uint64 Id = MakeAstNodeRef(Root, *Enumerator).Id.Hash;
							const FTypeMember* Member = Members.Members.FindByPredicate([Id](const FTypeMember& Candidate) { return Candidate.Definition.Get()->Node.Id.Hash == Id; });
							const bool bMember = Member != nullptr && !Member->bNotHandled;
							VisitSpecifiers(*Enumerator, bMember ? GetAnalyzedAttributes(Member->Definition.Get(), Member->Definition) : nullptr, "enumerator", bMember ? &Member->Definition : nullptr);
						}
					}
				}
				return;
			}
			if (VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.ScopedMacro))
			{
				// The modules of `scoped{..}` are not in the dump
				return;
			}
			if (Declaration != nullptr && GetUnionMacroCall(Context, *Declaration) == &MacroCall)
			{
				VisitUnionVariants(MacroCall);
				return;
			}
		}
		else if (Value.GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			const VerseInc::CExpressionBase* Callee = static_cast<const VerseInc::CExprInvocation&>(Value).GetCallee().Get();
			if (Callee != nullptr && VerseInc::IsPlainIdentifier(*Callee, Words.ImportCall))
			{
				return;
			}
		}

		// A type alias, as DeclaredTypeQuery asks the type of what it names, or a `union` that makes no union
		if (!bFunction || !IsBodyValue(Value))
		{
			const bool bAnalyzed = Declaration != nullptr && GetAliasedExpression(Context, *Declaration) == &Value;
			TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(bAnalyzed, EIdentifierNotHandled::DefinitionForm));
			VisitType(Value, nullptr, bAnalyzed);
		}
		else
		{
			// The body of a function with no return type
			check(IsBodyValue(Value));
			VisitFunctionBody(Definition, Declaration);
		}
	}

	// The specifiers on a definition, on its `var` and on its name. As DefinitionAccessLevelQuery, which reads the access
	// attributes of the name and of the definition. Declaration: what the definition declares, null of one no query analyzes.
	// Returns what its specifiers are attributes of, "class". Handle: the handle of Declaration, null where it has none.
	const char* VisitDefinitionSpecifiers(const VerseInc::CExprDefinition& Definition, const FDefinition* Declaration, const TQueryHandle<FDefinition>* Handle)
	{
		EDefinitionKind Kind = EDefinitionKind::Data;
		const bool bHasKind = Declaration != nullptr && GetDefinitionKind(Context, *Declaration, Kind);
		const char* KindText = bHasKind ? ToString(Kind) : "definition";
		const FDefinitionAttributes* Analyzed = GetAnalyzedAttributes(Declaration, RootDefinition);
		const EAttributesKept Kept = GetAttributesKept(Declaration);
		VisitSpecifiers(Definition, Analyzed, KindText, Handle, Kept);
		for (const VerseInc::CExpressionBase* Element = Definition.Element().Get(); Element != nullptr; Element = static_cast<const VerseInc::CExprUnaryOp&>(*Element).Operand().Get())
		{
			if (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var)
			{
				VisitSpecifiers(*Element, Analyzed, "var", Handle);
			}
			else if (Element->GetNodeType() != VerseInc::EAstNodeType::Definition_Live)
			{
				break;
			}
		}
		if (const VerseInc::CExprIdentifierUnresolved* Name = GetDefinedName(Definition))
		{
			VisitSpecifiers(*Name, Analyzed, KindText, Handle, Kept);
		}
		return KindText;
	}

	// Declaration: what the member declares, null of a member of a `module{..}` that gives its module no part
	void VisitDefinition(const VerseInc::CExprDefinition& Definition, const FDefinition* Declaration)
	{
		// The specifiers: on the definition, on its `var`, on its name, and on the macro that is its value
		const TQueryHandle<FDefinition>* Handle = Declaration != nullptr && Declaration == RootDefinition.Get() ? &RootDefinition : nullptr;
		const char* KindText = VisitDefinitionSpecifiers(Definition, Declaration, Handle);
		const bool bDataSpecifiers = Declaration != nullptr && GetDataMemberName(*Declaration) != nullptr;

		const VerseInc::CExpressionBase* Element = Definition.Element().Get();
		while (Element != nullptr && (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var || Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Live))
		{
			Element = static_cast<const VerseInc::CExprUnaryOp&>(*Element).Operand().Get();
		}
		if (Definition.Value() && Definition.Value()->GetNodeType() == VerseInc::EAstNodeType::MacroCall)
		{
			const VerseInc::CExpressionBase& MacroName = *static_cast<const VerseInc::CExprMacroCall&>(*Definition.Value()).Name();
			bool bSpecified = VerseInc::IsPlainIdentifier(MacroName, Words.StructMacro) || VerseInc::IsPlainIdentifier(MacroName, Words.EnumMacro)
				|| VerseInc::IsPlainIdentifier(MacroName, Words.UnionMacro) || VerseInc::IsPlainIdentifier(MacroName, Words.ModuleMacro);
			for (const uLang::CUTF8String& ClassMacro : Words.SuperTypeMacros)
			{
				bSpecified |= VerseInc::IsPlainIdentifier(MacroName, ClassMacro);
			}
			if (bSpecified)
			{
				VisitSpecifiers(MacroName, GetAnalyzedAttributes(Declaration, RootDefinition), KindText, Handle);
			}
		}

		const bool bFunction = Element != nullptr && Element->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation;
		if (bFunction)
		{
			// As FunctionSignatureQuery
			VisitSignature(Definition, static_cast<const VerseInc::CExprInvocation&>(*Element), nullptr, Declaration != nullptr && Declaration->Kind == EDeclarationKind::Function);
		}
		else if (Definition.ValueDomain())
		{
			// As DataDefinitionTypeQuery, which is of a data definition that is no extension field
			TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(bDataSpecifiers, EIdentifierNotHandled::DefinitionForm));
			VisitType(*Definition.ValueDomain(), nullptr, bDataSpecifiers);
		}

		if (!Definition.ValueDomain() && Definition.Value())
		{
			VisitValue(Definition, Declaration, bFunction);
		}
		else if (!bFunction && Definition.Value())
		{
			// The value of a data definition
			VisitDataValue(Definition, Declaration);
		}
		else if (Definition.Value())
		{
			VisitFunctionBody(Definition, Declaration);
		}
	}

	// A top-level member of a snippet, or a member of the body of a `module{..}`
	void VisitMember(const VerseInc::CExpressionBase& Member, const FDefinition* Declaration)
	{
		if (Member.GetNodeType() == VerseInc::EAstNodeType::MacroCall)
		{
			const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(Member);
			// A `using` is what DefinitionQuery says is one. A member of a body no query analyzes has no declaration, and no
			// line that is looked up: there, the test of the name that GetMacroKind makes.
			const bool bUsing = Declaration != nullptr ? Declaration->Kind == EDeclarationKind::Using : VerseInc::IsPlainIdentifier(*MacroCall.Name(), Words.UsingMacro);
			if (bUsing)
			{
				// As UsingQuery: an operand that is a name is looked up from the scope as the operand sees it
				EModuleReferenceKind Kind = EModuleReferenceKind::NotHandled;
				const VerseInc::CExpressionBase* Operand = Forced == EIdentifierNotHandled::None ? GetUsingOperand(MacroCall, Kind) : nullptr;
				if (Operand != nullptr && Operand->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
				{
					VisitUsingOperandName(static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Operand), Context.Execute(ScopeQuery, MakeScopeSeenFromKey(Scope, Root)));
				}
				else
				{
					// What UsingQuery looks up no name of
					TGuardValue<EIdentifierNotHandled> ForcedGuard(Forced, GetForced(false, EIdentifierNotHandled::UsingOperand));
					for (const VerseInc::CExprMacroCall::CClause& Clause : MacroCall.Clauses())
					{
						for (const uLang::TSRef<VerseInc::CExpressionBase>& Expr : Clause.Exprs())
						{
							VisitType(*Expr, nullptr, false);
						}
					}
				}
			}
		}
		else if (Member.GetNodeType() == VerseInc::EAstNodeType::Definition)
		{
			VisitDefinition(static_cast<const VerseInc::CExprDefinition&>(Member), Declaration);
		}
	}
};
} // namespace

void IdentifierDumpQuery(IQueryContext& Context, TOutputHandle<FIdentifierDump> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Member)
{
	const FIdentifierDumpWords& Words = *Context.GetQueryData<FIdentifierDumpWords>();
	const FDefinition& Declaration = *Member.Get();

	FIdentifierDump Result;
	FIdentifierWalk Walk{Context, Project, Declaration.Scope, Words, Declaration.Node, Member, !GetDefinedModule(Context, Member).Identity.IsZero(), Result.Lines};
	Walk.VisitMember(*Declaration.Node.Get(), &Declaration);

	Algo::StableSort(Result.Lines, [](const FIdentifierLine& A, const FIdentifierLine& B)
	{
		if (A.Row != B.Row)
		{
			return A.Row < B.Row;
		}
		return A.Column < B.Column;
	});

	OutHandle.Finalize(MoveTemp(Result));
}
