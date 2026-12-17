// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// Why a line of the query side has no resolution
enum class EIdentifierNotHandled : uint8
{
	None,

	// `(Qualifier:)Name`
	Qualifier,

	// `Context.Name`, and what is on the left of its dot
	DottedName,

	// A name whose definition under a compat constraint root may constrain one of several, or has a qualifier
	CompatConstraint,

	// A parameter the lookup found that the signature's analysis has no type of, or one that is the callee of a call
	FunctionScope,

	// The operand of a `using` that UsingQuery does not look up: one of another form, or no name
	UsingOperand,

	// A name used where the scope, or one around it, has a `using` that is not handled: what that adds to the scope is not known
	UsingScope,

	// A name used in a class whose walk over what it inherits comes to a super type list that is not handled
	SuperTypeScope,

	// A name used in a class that has a member of the name whose form no query handles
	ClassMember,

	// A name a module the lookup comes to has a declaration of that may be no definition
	ModuleMember,

	// A name used in a class that has the name, as has a class it inherits from, where an override link is not handled
	Override,

	// A name that means members of a class of which one may override another, where no override link is read for it
	OverriddenMember,

	// A name used inside a class where an extension method of the name is found
	ExtensionMethod,

	// `super` where the super class is an instance of a parametric type
	Super,

	// A super type of a class or interface that SuperTypesQuery does not analyze
	SuperType,

	// A specifier no query looks up. Of a data definition those on the name and the definition are looked up.
	Attribute,

	// More than one definition has the name, and the lookup chooses none
	MoreThanOne,

	// Whether a definition of the name is accessible from the scope is not handled: its level, or a link of it
	Access,

	// The same of a parameter or type variable of a method that may override one: the method's level is not asked for
	AccessOfEnclosingMethod,

	// A name of a specifier of a data definition that data may have too, whose level is not asked for
	AccessInDataSpecifier,

	// A name of the operand of a `using` that two or more definitions have, one with a level that takes a lookup
	AccessInUsingOperand,

	// No scope the lookup searches has the name
	NothingFound,

	// The signature of a function that FunctionSignatureQuery does not handle
	Signature,

	// The callee of a call in type position that is a method, whose signature is not asked for, and the call's arguments
	MethodCallee,

	// A parametric type that may be used in its own body: the arguments of its call
	UsedInBody,

	// A definition in a ring of types through the body of a function with no return type, and the arguments of its call
	BodyRing,

	// A definition whose types no query analyzes, and the body of a `module{..}` that makes no part
	DefinitionForm,

	// Data in type position whose use the type analysis does not handle, and a definition in a ring of types that has data
	DataUse,

	// Under an expression that no query analyzes as a type
	Expression,

	// Under the value of a data definition, which no query analyzes: an identifier, and a place of an expression
	Value,

	// The same under the body of a function
	Body,

	// A place of an expression under a value or a body that a query analyzed and reported an error of
	InvalidExpression,

	// An identifier or a place of an expression under an attribute with arguments that no query analyzes
	AttributeArguments,
};
NESS_REFLECT_ENUM(, EIdentifierNotHandled, None, Qualifier, DottedName, CompatConstraint, FunctionScope, UsingOperand, UsingScope, SuperTypeScope, ClassMember, ModuleMember, Override, OverriddenMember, ExtensionMethod, Super, SuperType,
	Attribute, MoreThanOne, Access, AccessOfEnclosingMethod, AccessInDataSpecifier, AccessInUsingOperand, NothingFound, Signature, MethodCallee, UsedInBody, BodyRing, DefinitionForm, DataUse, Expression, Value, Body, InvalidExpression, AttributeArguments);

// "qualifier", "attribute of": the reason as a line prints it
const char* ToString(EIdentifierNotHandled Reason);

// What a line of the identifier dump is of
enum class EIdentifierLineKind : uint8
{
	// An identifier in a position name lookup is asked about: `ident`
	Identifier,

	// A Vst node that a node of an expression is mapped to: `expr`
	Expression,
};
NESS_REFLECT_ENUM(, EIdentifierLineKind, Identifier, Expression);

// "ident", "expr": the kind as a line prints it
const char* ToString(EIdentifierLineKind Kind);

// One line of the identifier dump: an identifier in a position name lookup is asked about, and what it means, or a place of
// an expression, and the analyzed nodes at it.
// Both compilers print it, and the lines of one snippet are compared by their place.
struct FIdentifierLine
{
	static constexpr bool bUsesPackedSerializer = true;

	// Where the Vst node starts, 1-based
	int32 Row = 0;
	int32 Column = 0;

	EIdentifierLineKind Kind = EIdentifierLineKind::Identifier;

	// The identifier's symbol, with no qualifier. Of an expression "(<Vst element> <end row>:<end column>)".
	FOffsetString Text;

	// "class (/p:)c@File.verse:3:1", "type alias (/Verse.org/Verse:)int", and of the Legacy side "error", "unresolved".
	// Of an expression the analyzed nodes at the place, in pre-order, with how each is under the one before:
	// "CExprInvokeType type Int(-inf..inf) NegativeType Int(-inf..inf) bIsFallible false > CExprNumber type Int(5..5) IntValue 5".
	// Of the query side "not accessible" where two or more definitions have the name and none is accessible from the scope.
	// Of a line not handled as an attribute what it is an attribute of: "class", "var".
	FOffsetString Resolution;

	// Query side: the lookup chose the definition and the caller makes the identifier an error
	bool bRejected = false;

	// Query side: no definition of the name is accessible from the scope, which the legacy compiler makes an error of
	bool bNotAccessible = false;

	// Query side: an error, of a use that found beside another definition a local written after it (FUseBeforeLocal)
	bool bBeforeLocal = false;

	// Query side: the kind is printed as "definition", as no query states the kind of the definition yet. It is not compared.
	bool bKindNotStated = false;

	// Query side
	EIdentifierNotHandled NotHandled = EIdentifierNotHandled::None;

	// Query side: a word of a type former that may be a use of a name, by a lookup that is not handled, and a line of an
	// attribute the legacy compiler may keep no node of. The legacy side has a line only if it is a use, or kept.
	// Legacy side: a place of the value domain of a data definition that evaluates to no type. The query side has a line
	// only where its analysis kept the nodes of the value domain.
	bool bMayBeNoUse = false;

	// Legacy side: a type of a node at the place is an instantiated type, printed as the type it stands for
	bool bInstantiatedType = false;

	// Query side: an identifier of the value domain of a variant of a union, which the legacy compiler keeps no analyzed
	// node of: its side has "unresolved", and there is nothing to compare with
	bool bVariantValueDomain = false;

	// Query side: an expression whose type may hold what a call of a method that has type variables of its own, on an
	// instance of a parametric class, returns, where the type of the method holds an instance of that class: the name of
	// the method, what it is under, and a use of a local defined of it. The legacy compiler makes that instance anew with
	// the type variables of the method in its members and relates the two by their members: it has `any` where the type
	// variables of the method are instantiated.
	bool bInstanceOfMethodClass = false;

	// Query side, of such a line: the types the type variables of those methods are instantiated with, as the line prints them
	TOffsetArray<FOffsetString> MethodVariableTypes;

	// Query side: a variant of an instance of a parametric union is at the place, whose parameter the two sides may type apart
	bool bInstanceVariant = false;

	// Query side: an expression whose type comes from a binding of a pattern of `case` with no annotation, which the legacy
	// compiler types after the result, or the identifier written at it
	bool bUntypedBinding = false;

	// Query side, of such an expression: the types of those bindings, as the line prints them
	TOffsetArray<FOffsetString> UntypedBindingTypes;

	// Query side: of an expression whose type may come from a use of a `var` whose type is a weak map, the types of those
	// `var`s, as the line prints them. The legacy compiler has the type of a type alias the weak map names where another
	// type has flowed into it.
	TOffsetArray<FOffsetString> WeakMapTypes;

	// Query side: the callee's type arguments in the call that is the body of a function with no return type and no
	// parameter. The legacy compiler has what the uses of the function flowed into them.
	TOffsetArray<FOffsetString> InstanceBodyTypes;

	// Query side: the archetype of a call, `c(int){..}`, that is the body of a constructor function with no return
	// type. The legacy compiler has what the uses of the function's result flowed into the callee's type variables.
	bool bConstructedInstanceBody = false;
};
NESS_REFLECT_STRUCT(, FIdentifierLine, void, Row, Column, Kind, Text, Resolution, bRejected, bNotAccessible, bBeforeLocal, bKindNotStated, NotHandled, bMayBeNoUse, bInstantiatedType, bVariantValueDomain, bInstanceOfMethodClass, MethodVariableTypes,
	bInstanceVariant, bUntypedBinding, UntypedBindingTypes, WeakMapTypes, InstanceBodyTypes, bConstructedInstanceBody);

// The file name of a snippet's path, with no directories: what a definition's place is printed with
uLang::CUTF8String GetSnippetFileName(const uLang::CUTF8String& SnippetPath);
