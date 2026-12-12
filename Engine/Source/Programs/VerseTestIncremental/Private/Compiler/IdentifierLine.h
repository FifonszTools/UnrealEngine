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

	// A name used in a class that has the name, as has a class it inherits from: what is hidden takes override links
	Override,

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

	// Whether a definition of the name is accessible from the scope is not handled
	Access,

	// No scope the lookup searches has the name
	NothingFound,

	// The signature of a function that FunctionSignatureQuery does not handle
	Signature,

	// A definition whose types no query analyzes, and the body of a `module{..}` that makes no part
	DefinitionForm,

	// Under an expression that no query analyzes as a type
	Expression,
};
NESS_REFLECT_ENUM(, EIdentifierNotHandled, None, Qualifier, DottedName, CompatConstraint, FunctionScope, UsingOperand, UsingScope, SuperTypeScope, ClassMember, Override, ExtensionMethod, Super, SuperType, Attribute, MoreThanOne,
	Access, NothingFound, Signature, DefinitionForm, Expression);

// "qualifier", "attribute of": the reason as a line prints it
const char* ToString(EIdentifierNotHandled Reason);

// One line of the identifier dump: an identifier in a position name lookup is asked about, and what it means.
// Both compilers print it, and the lines of one snippet are compared by their place.
struct FIdentifierLine
{
	// Where the identifier's Vst node starts, 1-based
	int32 Row = 0;
	int32 Column = 0;

	// The identifier's symbol, with no qualifier
	uLang::CUTF8String Text;

	// "class (/p:)c@File.verse:3:1", "type alias (/Verse.org/Verse:)int", and of the Legacy side "error", "unresolved".
	// Of the query side "not accessible" where two or more definitions have the name and none is accessible from the scope.
	// Of a line not handled as an attribute what it is an attribute of: "class", "var".
	uLang::CUTF8String Resolution;

	// Query side: the lookup chose the definition and the caller makes the identifier an error
	bool bRejected = false;

	// Query side: no definition of the name is accessible from the scope, which the legacy compiler makes an error of
	bool bNotAccessible = false;

	// Query side: the kind is printed as "definition", as no query states the kind of the definition yet. It is not compared.
	bool bKindNotStated = false;

	// Query side
	EIdentifierNotHandled NotHandled = EIdentifierNotHandled::None;

	// Query side: a word of a type former that may be a use of a name, by a lookup that is not handled. The legacy side has a line only if it is a use.
	bool bMayBeNoUse = false;
};
NESS_REFLECT_STRUCT(, FIdentifierLine, void, Row, Column, Text, Resolution, bRejected, bNotAccessible, bKindNotStated, NotHandled, bMayBeNoUse);

// The file name of a snippet's path, with no directories: what a definition's place is printed with
uLang::CUTF8String GetSnippetFileName(const uLang::CUTF8String& SnippetPath);
