// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/Expression.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/ScopeQueries.h"
#include "QueryEngine/QueryContext.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

class FQueryRegistration;
struct FType;
struct FTypeExpression;
struct FTypeExpressionScope;

// A value, or a form that is not supported there, written where a declaration expects a type, as the analysis of the type
// came to it
struct FTypePositionValue
{
	const VerseInc::CExpressionBase* Node = nullptr;

	// The scope its names are looked up from: of a function for a value in its signature
	TQueryHandle<FScope> Scope;

	// The node the type expression is analyzed under
	SAstNodeRef Root;

	// A call whose result may be a type, which the analysis of the type does not answer
	bool bTypeNotHandled = false;

	// Data with a value domain and no value that is the expression of a `type{..}`
	bool bTypeMacroData = false;

	// The types the analysis of the type said a call denotes. Null: the unknown type, or not handled.
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;
};

// Whether Node, an expression where Scope expects a type, is a value that denotes no type whatever its analysis finds: a
// tuple, `array{..}`, `map{..}`, `option{..}`, the negation of a number, arithmetic where each function with the
// operator's name is built-in or a function of a module that returns what is no type and is in no ring with the
// definition the type is of, and in a signature a `block{..}` that ends in such a value or in a literal. The legacy analyzer
// analyzes it as any expression and makes the unknown type of it, of an error as of what is no type (MaybeFunctionTypes,
// LSA:23597-23612).
// And `loop`, `sync`, `race`, `rush`, `branch` and `defer`, which are no type or are reported where a type is written: a
// `race` or `rush` of types, which the legacy analyzer reports and reads as a type, is of the unknown type here. And
// `c(..)` where `c` names a class, struct, interface, enumeration or union of the source that is no parametric type, and
// `u.V(..)` where `u` names such a union, the construction of a variant.
// False of an attribute and of a super type, and of a value with a definition in it, which is one of the scope.
bool IsValueInTypePosition(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node);

// Of Node, which AnalyzeTypeExpression does not handle, where GetTypeTypes or GetFunctionTypes reads it: Result is the
// unknown type if it is such a value, and Scope.Values has it. No type query analyzes the value: what it names may be typed
// by the definition the type is of. TypePositionValuesQuery reports of it.
void AnalyzeValueInTypePosition(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node, FTypeExpression& Result);

// Of Invocation where Scope expects a type, a call of Function, a function of a module with a return type that is in no
// ring with the definition the type is of. The legacy analyzer analyzes the call as any expression and reads what its
// result denotes (MaybeFunctionTypes, LSA:23539-23615): Scope.Values has the call, of which TypePositionValuesQuery
// reports. Result is the unknown type where no value of the return type is a type, and the two types of the return type
// where that is a type of types and the function has no type variable: `false` and `any` of `type`.
// Not handled: the type of any other result, an attribute, a super type, and a call with a definition in it.
void AnalyzeFunctionCallInTypePosition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation,
	const TQueryHandle<FDefinition>& Function, FTypeExpression& Result);

// The same of a call of Data, data of a module that has its type where the call is and is a function with no type variable
// whose result is no type: Result is the unknown type. Not handled: any other data.
void AnalyzeDataCallInTypePosition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation,
	const TQueryHandle<FDefinition>& Data, FTypeExpression& Result);

// Whether Identifier, with no qualifier and no context, is the word of a built-in macro in the package of Scope that is an
// error where it is not called (AnalyzeIdentifier, LSA:14698-14741): any but `type`. A query that calls it registers with
// AddTypeExpressionAnalysis.
bool IsMacroWordNotCalled(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier);

// Of Node, which AnalyzeTypeExpression has no case of: if it is `if`, `X^`, a `for` or a `case` macro, reports what the
// legacy analyzer does where it analyzes the type of a declaration, that the form is not implemented there
// (ErrSemantic_Unimplemented) or what is wrong with the form of a `for`, and Result is the unknown type, as of an error.
// The form is not analyzed. Scope.Values has it.
// Not handled: an attribute, and a form with attributes.
void AnalyzeUnsupportedInTypePosition(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node, FTypeExpression& Result);

// Of MacroCall, a `type{..}` where Scope expects a type, whose expression Value is no definition, no `where`, no name and
// no literal. The legacy analyzer analyzes the expression and makes an error of the macro, with ErrSemantic_Unsupported
// of an expression that is no error (AnalyzeMacroCall_Type, LSA:8177-8229): Result is the unknown type, and Scope.Values
// has the macro call, of which TypePositionValuesQuery analyzes the expression and reports.
// Not handled: an attribute and a super type.
void AnalyzeValueInTypeMacro(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprMacroCall& MacroCall, const VerseInc::CExpressionBase& Value, FTypeExpression& Result);

// Of Definition, the expression of a `type{..}` where Scope expects a type, which is data with a name, no value and a value
// domain that is the name of a built-in type whose values are no types, in a module or in a class of a module. The legacy
// analyzer makes it a definition of a scope of the `type`, which no name outside the macro finds, and makes an error of
// the macro, with ErrSemantic_Unsupported unless the type of the data is an error (AnalyzeMacroCall_Type, LSA:8177-8229):
// Result is the unknown type, and Scope.Values has the definition, of which TypePositionValuesQuery reports.
// Not handled: every other definition that is no function, every other value domain, an attribute, a super type, a
// signature and a body.
void AnalyzeDataInTypeMacro(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition, FTypeExpression& Result);

// Of Definition, the expression of a `type{..}` where Scope expects a type, whose left side cannot be defined, as
// `X:int<3 := 1`, whose value domain is `type{:int<3 := 1}`: reports it (ErrSemantic_LhsNotDefineable) and Result is the
// unknown type. The definition is an error (AnalyzeDefinition, LSA:20914-20938), of which the macro reports nothing more
// (AnalyzeMacroCall_Type, LSA:8217-8228). Of one with no left side, as `type{:int := 1}`, it reports that a definition is
// expected too (ErrSemantic_ExpectedDefinition). Not handled: a left side that is a name or a call, an attribute and a
// super type.
void AnalyzeLhsNotDefineableInTypeMacro(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition, FTypeExpression& Result);

// Of Identifier where Scope expects a type: if it is the word of a built-in macro, with no qualifier and no context, reports
// that the macro can only be invoked (ErrSemantic_Unimplemented) and Result is the unknown type, as of an error: the legacy
// analyzer takes the word before any lookup (AnalyzeIdentifier, LSA:14698-14735). `type` is a name where it is not called.
// Not handled: a word with a qualifier or with attributes.
void AnalyzeMacroWordInTypePosition(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier, FTypeExpression& Result);

// Of Invocation where Scope expects a type: if what it calls is such a word, `class(int)`, the same is reported of the word
// and Result is the unknown type. The call of an error is an error, and its arguments are not analyzed (AnalyzeInvocation,
// LSA:16552-16580).
void AnalyzeMacroWordCallInTypePosition(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprInvocation& Invocation, FTypeExpression& Result);

// Of Definition where Scope expects a type. The legacy analyzer makes it a definition of that scope and reads it as a value
// of the data's type, or of the function's (AnalyzeDefinition, LSA:21278; MaybeFunctionTypes, LSA:23539-23612): Result is
// no type of data whose value domain denotes a type that is no type of types, and of a function with no parameters and no
// specifiers whose return type is a type; of data whose type has the unknown type it is that type. Scope.Values has the
// definition: no query lists it as one of its scope.
// Not handled: data with no value domain, data whose type is a type of types, `var`, an extension, a function with
// parameters, with specifiers, with no return type or with one that is reported, a definition with attributes, an attribute
// and a super type.
void AnalyzeDefinitionInTypePosition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition,
	FTypeExpression& Result);

// As ValidateMacroForm of the legacy analyzer (LSA:4553-4622) of MacroCall where Scope expects a type: reports what it does
// of a macro with clauses it does not take. False if the form is one of AllowedForms, with no tag.
bool ReportMacroFormInTypePosition(const FTypeExpressionScope& Scope, const VerseInc::CExprMacroCall& MacroCall, VerseInc::ESimpleMacroForm AllowedForms);

// Whether Node is a `block{..}` in a signature, which the legacy analyzer makes a code block of there (AnalyzeMacroCall_Block,
// LSA:20609-20646). False of a block with attributes or of another form.
bool IsCodeBlockInTypePosition(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExpressionBase& Node);

// The expression a `block{..}` in a signature denotes a type by, the last expression of its clause: the legacy analyzer
// makes a code block of the macro in the scope of a function and analyzes its last expression as the block is analyzed,
// as a type (AnalyzeMacroCall_Block, LSA:20609-20646; AnalyzeCodeBlock, LSA:11755-11775). Null of any other macro, of a
// block of another scope or form, of an empty clause and one with commas, and of a last expression that names what a
// statement before it defines or that is looked up through a `using` of the block.
const VerseInc::CExpressionBase* GetSignatureBlockValue(IQueryContext& Context, const FTypeExpressionScope& Scope, const VerseInc::CExprMacroCall& MacroCall);

// Of `block{..}` where Scope expects a type. In a signature: Result is what its last expression denotes, a type or what
// is no type, and an empty block is no type; a block with statements before the last expression is a value of
// Scope.Values too. In a module the macro is ErrSemantic_InvalidContextForBlock and the unknown type.
// Not handled: a block of a class, one GetSignatureBlockValue has no expression of, and one with attributes or of
// another form.
void AnalyzeBlockInTypePosition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprMacroCall& MacroCall,
	FTypeExpression& Result);

// Adds the data of the functions above. AddTypeExpressionAnalysis adds it.
void AddTypePositionValues(FQueryRegistration& Registration);

// What the legacy analyzer reports where Definition expects a type, of five things: values written there, the keys of map
// types, calls of functions, any other expression of a `type{..}`, and data that is the expression of a `type{..}`.
// Definition: a definition of Project that is no local: data, a function, a type alias, a variant of a union, or a class,
// struct or interface, of which the super types alone are looked at.
// The types are the value domain of data and of a variant, the types of the parameters and the return type of a function,
// what a type alias names, and the operands of the type formers in them. A value or call is analyzed as an expression
// whose result is used as a type, in the context the legacy analyzer analyzes that type in (LSA:21783, 9423, 10036, 22754),
// and what is no type is ErrSemantic_ExpectedType (GetTypeTypes, GetFunctionTypes). The expression of a `type{..}` is
// analyzed in a context of its own (AnalyzeMacroCall_Type). The key of a map type is checked once every type exists, where
// the analysis of the type does not ask whether the key is comparable (FTypeExpressionScope::MapKeys, ValidateMapKeyUse).
// A type alias named in the arguments of a call that closes a ring of types is reported as where a type names it.
// The glitches are the metadata of the output, and no type or lookup reads it. A part that is not handled reports nothing
// and the output says not handled; the glitches are those of the others.
// Not handled: a value the analysis of expressions does not handle; one under the expression of a `type{..}`; one in a
// member of the class of a parametric type; one in a signature that names a parameter or type variable of the function;
// one with a name or a call in it whose type has the unknown type; a call whose result is a type that the analysis of the
// type does not answer, as of a function with type variables; a name in the arguments of a call that is in a ring of types
// in another way than a type alias that closes it; a call in a type that the analysis of the type does not handle; a call
// in a super type that is not handled; and a definition that is no data with a value domain of a built-in type in a
// `type{..}` of a module or of a class of a module.
void TypePositionValuesQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);
