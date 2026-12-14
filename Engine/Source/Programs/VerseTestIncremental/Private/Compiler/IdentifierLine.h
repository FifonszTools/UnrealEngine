// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "NessCtti.h"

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

	// A name used in a package whose role gives a compat constraint root, from which no query looks up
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
	// Where the Vst node starts, 1-based
	int32 Row = 0;
	int32 Column = 0;

	EIdentifierLineKind Kind = EIdentifierLineKind::Identifier;

	// The identifier's symbol, with no qualifier. Of an expression "(<Vst element> <end row>:<end column>)".
	uLang::CUTF8String Text;

	// "class (/p:)c@File.verse:3:1", "type alias (/Verse.org/Verse:)int", and of the Legacy side "error", "unresolved".
	// Of an expression the analyzed nodes at the place, in pre-order, with how each is under the one before:
	// "CExprInvokeType type Int(-inf..inf) NegativeType Int(-inf..inf) bIsFallible false > CExprNumber type Int(5..5) IntValue 5".
	// Of the query side "not accessible" where two or more definitions have the name and none is accessible from the scope.
	// Of a line not handled as an attribute what it is an attribute of: "class", "var".
	uLang::CUTF8String Resolution;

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
	bool bMayBeNoUse = false;

	// Legacy side: a type of a node at the place is an instantiated type, printed as the type it stands for
	bool bInstantiatedType = false;
};
NESS_REFLECT_STRUCT(, FIdentifierLine, void, Row, Column, Kind, Text, Resolution, bRejected, bNotAccessible, bBeforeLocal, bKindNotStated, NotHandled, bMayBeNoUse, bInstantiatedType);

// The file name of a snippet's path, with no directories: what a definition's place is printed with
uLang::CUTF8String GetSnippetFileName(const uLang::CUTF8String& SnippetPath);
