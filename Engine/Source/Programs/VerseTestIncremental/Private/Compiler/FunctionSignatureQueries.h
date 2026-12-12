// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

enum class EFunctionSignatureKind : uint8
{
	// A form that is not analyzed yet, or a function whose signature is an error. Nothing is reported for either.
	NotHandled,

	HasSignature,
};
NESS_REFLECT_ENUM(, EFunctionSignatureKind, NotHandled, HasSignature);

// A data definition of a function that is a parameter of it
struct FFunctionParam
{
	// One with no name, and an explicit type parameter, has a generated name
	uLang::CUTF8String Name;

	// As _NegativeType and GetType. Not the named type a `?Name` parameter is in the function's type.
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;

	// As _bNamed: `?Name`
	bool bNamed = false;

	// As GetAstNode: the parameter's definition. Null of a parameter with no name.
	SAstNodeRef Node;

	// Of an explicit type parameter (`t:type`): the type variable that uses of it are (_ImplicitParam)
	TQueryHandle<FTypeVariableType> ImplicitParam;
};
NESS_REFLECT_STRUCT(, FFunctionParam, void, Name, NegativeType, PositiveType, bNamed, Node, ImplicitParam);

// The signature of a function, as CFunction of the legacy compiler has it
struct FFunctionSignature
{
	EFunctionSignatureKind Kind = EFunctionSignatureKind::NotHandled;

	// As _NegativeType and _Signature.GetFunctionType(). Null unless HasSignature.
	TQueryHandle<FFunctionType> NegativeType;
	TQueryHandle<FFunctionType> PositiveType;

	// As _Signature.GetParams(): the data definitions of the function, in the order they are made
	TArray<FFunctionParam> Params;

	// ExtensionMethod of `(Lhs).Name(Rhs)`
	EExtensionFieldAccessorKind ExtensionFieldAccessorKind = EExtensionFieldAccessorKind::Function;

	// Its body is the class of a parametric type (_bIsParametricTypeScope)
	bool bParametricTypeScope = false;
};
NESS_REFLECT_STRUCT(, FFunctionSignature, void, Kind, NegativeType, PositiveType, Params, ExtensionFieldAccessorKind, bParametricTypeScope);

struct FFunctionSignatureWords
{
	// Names of the classes of `<closed>` and `<constructor>`
	uLang::CUTF8String ClosedClass;
	uLang::CUTF8String ConstructorClass;

	// `type`
	uLang::CUTF8String TypeMacro;

	// `class`, `struct`, `interface`
	TArray<uLang::CUTF8String> ClassMacros;

	// What the name of a parameter with no name is made from
	uLang::CUTF8String UnnamedParameter;

	// The functions the legacy compiler calls with no identifier of their name (_OpNameCall, _OpNameQuery, _OpNameNegate)
	TArray<uLang::CUTF8String> ImplicitOperators;

	// What is around a field's name in the name of a function it may mean: `operator'.Name'`, `operator'array.Name'`, `operator'map.Name'`
	TArray<uLang::CUTF8String> FieldOperatorPrefixes;
	uLang::CUTF8String FieldOperatorSuffix;
};
NESS_REFLECT_STRUCT(, FFunctionSignatureWords, void, ClosedClass, ConstructorClass, TypeMacro, ClassMacros, UnnamedParameter, ImplicitOperators,
	FieldOperatorPrefixes, FieldOperatorSuffix);

// Adds the version and the data of AnalyzeFunctionSignature alone. A query that calls it registers with AddTypeExpressionAnalysis.
void AddFunctionSignatureAnalysis(FQueryRegistration& Registration);

// As AnalyzeFunctionDefinition of the legacy compiler and the type task it queues: the signature of the function Definition defines in Scope,
// a function declaration or the function of `type{_(:t):u}`. Its type variables are handles of the running query.
// Declaration: of a function declaration, null of the function of a `type{..}`.
// As GetFunctionBodyMacroName of the legacy compiler: the name of the class of a parametric type, "c(t)"
uLang::CUTF8String GetFunctionBodyMacroName(const uLang::CUTF8String& FunctionName, const TArray<FFunctionParam>& Params);

void AnalyzeFunctionSignature(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition, const TQueryHandle<FDefinition>& Declaration, FFunctionSignature& Result);

// What AnalyzeFunctionSignature knows of the function Definition defines in Scope when it has analyzed the parameters, as far
// as it handles them: OutState, which is not moved afterwards. False if the function and its definitions are not made.
bool MakeFunctionState(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FTypeExpressionScope& Scope, const VerseInc::CExprDefinition& Definition, FFunctionState& OutState);

// As JoinImpl and MeetImpl of the legacy compiler, for what flows into a flow type, with their cases in their order. So far two types
// that are one, `false` in a join, `void` and `any` in a meet, and the meet of two type types. Null if not handled.
// Function: of the function the types are analyzed in, whose type variables with no known bound are not read.
// TODO: every other case; they go with the relations between types
TQueryHandle<FType> JoinImpl(FFunctionState* Function, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2);
TQueryHandle<FType> MeetImpl(IQueryContext& Context, FFunctionState* Function, const TQueryHandle<FType>& Type1, const TQueryHandle<FType>& Type2);

// The signature of Definition, a function declaration of a module of Project. A method of a class is not handled.
// So far one with a return type: parameters with and without a name, named ones, tuples of them, ones that are functions,
// explicit type parameters, the type variables of a `where`, an extension method, and its effects. And one with no return type
// whose body is a class, struct or interface: a parametric type. The type variables of the function are handles this query makes.
// The member is one handle, so the query runs again when the body changes. Its output changes with the body only of a parametric
// type: a use of the function in what the body's analysis runs changes its return type (MayBeUsedInBody).
void FunctionSignatureQuery(IQueryContext& Context, TOutputHandle<FFunctionSignature> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);
