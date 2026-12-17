// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryContext.h"

class FQueryRegistration;

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The checks of Class over its members and those of the classes it inherits from, Class the definition of a class, struct or
// interface of Project, or the function's of a parametric type. Adds what it reports to Glitches, and nothing a
// class is reads it: SnippetGlitchesQuery alone asks.
// As the parts of AnalyzeClass of the legacy compiler that read the members:
// - a class or interface: no member overrides one that is `final` (3568)
// - a class: not both `abstract` and `concrete` (3632); one that is not abstract has no function without an implementation,
//   its own or inherited (3591); one with `concrete` has a value for each data member, its own or inherited (3519,
//   ValidateConcreteClassDataMemberValues)
// - a struct: no function (3603), no `var` (3607), a value for each data member if it has `concrete` (3519), and no data
//   member that contains the struct (3583)
// - a class or interface that user packages can inherit from: each function with no body that they are left to implement
//   and cannot see when they can, one of the class available from a later version than the class (3700), and one of a class
//   it inherits from available from a later version than the class and the path it inherits it by (3702), unless that class
//   reports it of itself (DetectAvailableAbstractFunctions). Such a class is an interface or an abstract class that is not
//   final, in a package with a Verse scope of PublicAPI or InternalAPI, accessible universally, and with a public or
//   protected constructor.
// and of AnalyzeDataDefinition: a data member that is `final` has a value (3673). That a final function has a body is
// CheckFunctionDefinition's.
// It reads the members of each class (TypeMembersQuery), the super types, the specifiers and attributes, what each member
// overrides (OverrideLinksQuery), of a struct the types of the data members, and for the functions with no body the
// accessibility scope of the class and the versions `@available` says.
// Each of these is a part. A part that reads something that is not handled reports nothing and it is false;
// the glitches are those of the other parts. Not handled: a member TypeMembersQuery does not handle; a data member whose
// default value holds a definition, in a package uploaded before such a definition is the value's own
// (ScopeDefinitionsToDefaultInitializers); for what a part reads of an inherited class, a ring of classes and a
// parametric class that is inherited more than once; a super type list, an attribute, an override link or a member's type
// that is not handled; an abstract function with a qualifier on its name; the final data members of a class that is the
// body of a function marked `constructor`; for the functions with no body under `@available`, a specifier, an accessibility
// scope or a constructor level of the class or of one it inherits from that is not handled, and a version read by the name
// `available` that may not be the legacy compiler's (IsAvailableVersionByName).
bool CheckClassMembers(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, FGlitchList& Glitches);

// The message of RequireConstructorAccessible (LSA:2018-2029): the constructor of Class, a class or interface as Kind says,
// of the level Level cannot be used from the scope of the kind ScopeKind at ScopePath. False if not handled: the name of a
// parametric type whose signature is not handled.
bool GetConstructorInaccessibleMessage(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const FDefinitionAccessLevel& Level,
	const char* Kind, const char* ScopeKind, const uLang::CUTF8String& ScopePath, uLang::CUTF8String& OutMessage);

// As CClass::IsParametric of Class, the definition of a class, struct or interface or the function's of a parametric type:
// the class of a function with a type variable. False if not handled: a function whose signature is not.
bool IsParametricClass(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, bool& bOutParametric);

// As IsDirectMemberOfParametricClass of the legacy analyzer, of the scope Member is written in. False if not handled.
bool IsDirectMemberOfParametricClass(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Member, bool& bOutParametric);

// As AsNameCString of SuperClass, a class another inherits from: a built-in class has the name the built-in table says.
// False of a parametric type whose signature is not handled.
bool GetSuperClassName(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& SuperClass, uLang::CUTF8String& OutName);

// As CDataDefinition::HasInitializer of Definition, a data definition of the source: it has a value
bool HasValue(const FDefinition& Definition);

// As CFunction::HasImplementation of Function, a function of the source: native, or with a body. False if not handled.
bool HasImplementation(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FBuiltInTable& Table, const TQueryHandle<FDefinition>& Function, bool& bOutHasImplementation);

// The checks of Class against its super types, Class the definition of a class, struct or interface of Project, or the
// function's of a parametric type. Adds what it reports to Glitches, and nothing a class is reads it:
// SnippetGlitchesQuery alone asks.
// As the parts of AnalyzeClass of the legacy compiler that read a fact of a super type, and no member:
// - a class, struct or interface: that of a parametric type has `dictates` among its constructor effects, or its package
//   can access `epic_internal` (3502). A struct has no other part.
// - a class or interface: the constructor of each super interface can be used from it (3593), and its effects are allowed
//   by the effects of the class (3512)
// - a class: the constructor of its super class can be used from it (3593); the super class is not `final` (3569); the
//   super class of a `native` class is `native` (3562); the effects of the super class are allowed by its own (3512);
//   a `final_super` class has a super type (3679), and a class over a `final_super_base` type is `final_super` (3680);
//   a class below a persistable class is persistable (3709)
// - a class or interface that is `unique`, its own or inherited: its effects have `allocates` (3512, for a class of a package
//   below the Verse version of that rule the warning 2018)
// It reads the super types, whether the class inherits from itself (InheritanceClosureQuery), and the specifiers and
// attributes of the class and of each super type. It reads no member of a class.
// Each of these is a part. A part that reads something that is not handled reports nothing and it is false;
// the glitches are those of the other parts. Not handled: the super types of a class that inherits from itself, or through a
// super type list that is not handled; a constructor level, an access level, an attribute or effects that are not handled.
bool CheckClassSuperTypes(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, FGlitchList& Glitches);

// The version of CheckClassMembers and CheckClassSuperTypes, and what they read alone. A query that calls them registers with it and
// AddExpressionAnalysis.
void AddClassChecks(FQueryRegistration& Registration);
