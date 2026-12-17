// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryContext.h"

class FQueryRegistration;

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// The checks of Definition, a definition of Project that is a member of the source, against what it overrides. Adds what
// it reports to Glitches, and is false where a check is not handled. No type or lookup reads it. Each is a check of the legacy compiler:
// - a function: `override` with no link, by nothing inherited (3523) or by one it cannot access (3593), and a link with no
//   `override` (3523), as DetectIncorrectOverrideAttribute. Of a function of a module and of a method whose name no class
//   its class inherits from has, no link is asked for.
// - a function with `predicts` in a package that cannot access `epic_internal`: no definition up its chain of overrides is
//   a member of the class of a parametric type or has a type variable (3502), which reads the signature of each
// - a member whose link is made: no level of its own (3650, DeferredRequireOverrideDoesntChangeAccessLevel), no
//   `deprecated` in a package that is not external (3706, DeferredRequireOverrideDoesntChangeDeprecation), no `experimental`
//   (3553, ValidateExperimentalAttribute); and, of a member with no `@available` of its own that a digest that is not
//   internal has, in a class such a digest has of a package with a Verse scope of PublicAPI or InternalAPI: what it overrides
//   is not available from a later version than it is (3703, DetectAvailableOverrides), each by the version a lookup compares
//   (DefinitionAvailableVersionQuery)
// - a member whose link is made, as a use of what it overrides (DefinitionUseChecks.h): the method a method overrides is
//   accessible and of a package its package depends on (3593, 3507, RequireAccessible), and the first definition of the
//   chain is not deprecated, discontinued or experimental (2009, 3695, 2304, ValidateDefinitionUseOrOverride)
// - data whose link is made: no level on its `var` (3650), no `predicts` and no `predicts_extern` (3523), as
//   AnalyzeDataDefinition
// - a data member of a class: `override` where the class inherits nothing of the name that it can access (3523, or 3593
//   where it inherits one it cannot access), and no `override` where it inherits one it can access (3532); a data member
//   of an interface: `override` (3523), and a link (3532). As the loops of AnalyzeClass over the data members (LSA:6435-6493,
//   6668-6691), which read what the class inherits of the name and not the member's link. A struct's has no check.
// Whether the member states a level is DefinitionAccessLevelQuery's, of the access attributes of the member alone; the level
// of a `var` is of every attribute of the `var`, by its class (GetAttributesAccessLevel); the other attributes are
// DefinitionAttributesQuery's.
// Any other definition overrides none and has nothing reported. Not asked of a definition in a body.
// A check that reads something that is not handled reports nothing and the output says not handled; the glitches are those
// of the other checks. Not handled: a link that is not handled, as that of a method with type variables whose name is
// inherited, which no check but that of a class over its data member is made of; the level of the member or of the first
// definition of its chain; the name of a built-in level that does not mean that class where it is written, as with a
// definition of the source of that name in reach; an attribute that may be the one a check reads; a version read by the
// name `available` that may not be the legacy compiler's (IsAvailableVersionByName), and the 3703 of a member whose first
// definition by its links is not the one by its candidates (IsAccessibilityRootLinked), as a method linked with no
// `override`; `override` with no link where such a member is inherited and its access test is not one answer
// (IsInheritedAccessibleFrom), and the checks of the use of what such a member overrides; of
// a data member of a class, what the class inherits of the name where the walk is not handled, and whether the data member
// it overrides has accessors, where that member has an attribute that is a call.
bool CheckDefinitionOverrides(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FGlitchList& Glitches);

// The version of CheckDefinitionOverrides. A query that calls it registers with it, AddAccessLevelAnalysis,
// AddIdentifierLookup, AddDefinitionUseChecks, AddAvailableWords and AddFunctionSignatureAnalysis.
void AddDefinitionOverridesCheck(FQueryRegistration& Registration);
