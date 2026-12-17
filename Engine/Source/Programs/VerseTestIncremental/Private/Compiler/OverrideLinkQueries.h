// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

struct FType;
struct FTypeRelationContext;

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// What a member of a class, struct or interface overrides: as CDefinition::_OverriddenDefinition of the legacy compiler, which
// LinkOverrides sets (LSA:2204-2534), and the functions that walk the chain of them.
//
// A link reads the type of its member, so nothing a member's type or signature asks reads a link: a name in a type position
// that means members of which one may override another is answered by their kinds and not looked up (GetOverriddenMembers).
// Nor does an access level or an attribute read one: a name in a type that two or more definitions have asks for levels,
// and the link of a method reads the attributes of the method.
// What needs no type of a link is the candidate (OverrideCandidatesQuery): whether a class is concrete and whether a
// definition is accessible read that, and no link.
// The glitches of the links of a name are the metadata of OverrideLinksQuery's output (FGlitchList).

enum class EOverrideLinkKind : uint8
{
	// The member overrides nothing
	None,

	Overrides,

	// Whether it overrides one is not known
	NotHandled,
};
NESS_REFLECT_ENUM(, EOverrideLinkKind, None, Overrides, NotHandled);

struct FOverrideLink
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FDefinition> Member;

	EOverrideLinkKind Kind = EOverrideLinkKind::None;

	// The member of a class its class inherits from that it overrides. Null unless Overrides.
	TQueryHandle<FDefinition> Overridden;
};
NESS_REFLECT_STRUCT(, FOverrideLink, void, Member, Kind, Overridden);

struct FOverrideLinks
{
	static constexpr bool bUsesPackedSerializer = true;

	// Of each definition the class has of the name, in the order of the source
	TOffsetArray<FOverrideLink> Links;
};
NESS_REFLECT_STRUCT(, FOverrideLinks, void, Links);

enum class EOverrideCandidateKind : uint8
{
	// The member overrides nothing, unless its link reports a glitch or it is a function with no `override` whose link is made
	None,

	// The member overrides Overridden, unless its link reports a glitch or it is a function whose type makes it a new overload
	Overrides,

	// Which of those it can access it overrides, or whether one, takes the types of the two: the link says
	NeedsTypes,

	// What the class inherits of the name takes the link of a member of a class the class inherits from: the link says
	InheritedNeedsTypes,

	NotHandled,
};
NESS_REFLECT_ENUM(, EOverrideCandidateKind, None, Overrides, NeedsTypes, InheritedNeedsTypes, NotHandled);

struct FOverrideCandidate
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FDefinition> Member;

	EOverrideCandidateKind Kind = EOverrideCandidateKind::None;

	// Null unless Overrides
	TQueryHandle<FDefinition> Overridden;

	// Of what the class inherits of the name, those the member can access, in the order of the walk. None where that is
	// not known: InheritedNeedsTypes and NotHandled.
	TOffsetArray<TQueryHandle<FDefinition>> Accessible;
};
NESS_REFLECT_STRUCT(, FOverrideCandidate, void, Member, Kind, Overridden, Accessible);

struct FOverrideCandidates
{
	static constexpr bool bUsesPackedSerializer = true;

	// Of each definition the class has of the name, in the order of the source
	TOffsetArray<FOverrideCandidate> Candidates;

	// What the classes the class inherits from have of the name that its package sees, in the order of the walk, with none
	// hidden. None where the walk is not handled.
	TOffsetArray<TQueryHandle<FDefinition>> Visible;

	// The walk is not handled: what the class inherits of the name is not known
	bool bWalkNotHandled = false;
};
NESS_REFLECT_STRUCT(, FOverrideCandidates, void, Candidates, Visible, bWalkNotHandled);

// What each member of the name Name of Class overrides as far as no type says, Class as of OverrideLinksQuery: the walk
// LinkFunctionOverride and LinkDataDefinitionOverride of the legacy compiler make before their type tests. Of what the class
// inherits of the name for its own package, with what the candidate of a definition found before hides dropped, those the
// member can access. A data member overrides the one data definition among them. A method with `override` overrides the one
// function among them, and one without overrides none; of two or more functions the types choose, and so does what a class
// inherits below such a choice. A link that is made of the same definitions and reports no glitch is that definition or
// none, which OverrideLinksQuery checks; one that reports a glitch (3602, 3523, 3532, 3609) may be another, and so may that
// of a function whose `override` is ErrSemantic_IncorrectOverride (DetectIncorrectOverrideAttribute, CheckDefinitionOverrides).
// It reads no type of a member, no signature, no relation and no link. It reads the candidates of the classes the class
// inherits from, for what a definition found before hides and for the first definition of a chain, and of a method with a
// qualifier on its name the lookup of the qualifier (AnalyzeDefinitionQualifier). Of a method that can access an inherited
// function it reads the attributes (DefinitionAttributesQuery), and so the declared type of a type alias one of them names.
// A method with a qualifier on its name is as of OverrideLinksQuery, the first definition of each chain by the candidates.
// Not handled: as OverrideLinksQuery, but for the types.
void OverrideCandidatesQuery(IQueryContext& Context, TOutputHandle<FOverrideCandidates> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class, uLang::CUTF8String Name);

// Whether Member is a member of the class of a parametric type
bool IsMemberOfParametricClass(const FDefinition& Member);

// The type Inherited, a member of a parametric class that Class inherits as an instance, has as the definition
// CClass::FindInstanceMember gives from Class: with the instance's arguments for the type variables. Class: the definition
// of a class or an interface, or the function's of a parametric type. False if not handled: also a member of a class
// that Class inherits as two instances.
[[nodiscard]] bool GetInheritedInstanceMemberType(FTypeRelationContext& Relation, const TQueryHandle<FDefinition>& Class, const TQueryHandle<FDefinition>& Inherited, TQueryHandle<FType>& OutType);

// The candidate of Member, a definition of Project, in OutOverridden. None, with no query asked, of a definition that is no
// member of a class and of a member whose name no class its class inherits from has.
EOverrideCandidateKind GetOverrideCandidate(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member, TQueryHandle<FDefinition>& OutOverridden);

// The first definition of the chain of candidates from Member, with no type read. False where a candidate of the chain is
// not handled or needs types: OutNeedsTypes says which, and OutBase is then the definition whose candidate does.
bool GetBaseOverrideCandidate(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member, TQueryHandle<FDefinition>& OutBase, bool& OutNeedsTypes);

// As CDefinition::GetDefinitionAccessibilityRoot: the first definition of the chain Member overrides, by the candidates, and
// by the links from a definition whose candidate needs types. False where it is not handled.
bool GetAccessibilityRoot(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member, TQueryHandle<FDefinition>& OutRoot);

// What each member of the name Name of Class overrides, Class the definition of a class, struct or interface of Project, or the
// function's of a parametric type. As LinkFunctionOverride and LinkDataDefinitionOverride of the legacy compiler: of what the
// class inherits of the name for its own package, with what a definition found before overrides dropped, the one the member
// can access and whose type its own is a subtype of. The types are related for the class's own package. A member of a
// class the class inherits as an instance of a parametric class has its type with the instance's arguments.
// What the class inherits of the name is OverrideCandidatesQuery's. What a definition of it hides is of that definition's
// link, as the legacy compiler's, not of its candidate.
// Its glitch list has what LinkFunctionOverride and LinkDataDefinitionOverride report of each member: a link that reports
// one is none. What DetectIncorrectOverrideAttribute reports of a method (LSA:1642-1676) is CheckDefinitionOverrides's.
// A method with a qualifier on its name, `(q:)F`: where the qualifier is its class it overrides none, and else it is linked
// of what the class inherits of the name whose first definition, by the links, is of what the qualifier names
// (CLogicalScope::FindDefinitions). The qualifier is a use in the class's scope (AnalyzeDefinitionQualifier); one the legacy
// compiler makes an error of filters nothing.
// Not handled: a method with type variables; a method with a qualifier that has attributes, that is neither a name nor a
// path, that has a name which means members of a class of which one may override another, that is the method's own name,
// `(F:)F()`, or that names a parametric type,
// and one in the class of a parametric type; a class in a ring of classes; a candidate that is a member of a parametric
// class the class inherits as two instances with other arguments; a type, a level or a relation that is not handled; a member
// that inherits a definition whose first definition by the links is not the one by the candidates, where the access test
// of the two is not one answer (IsInheritedAccessibleFrom): a method that is linked with no `override` and has another
// level than what it is linked to, and a definition whose link is an error.
void OverrideLinksQuery(IQueryContext& Context, TOutputHandle<FOverrideLinks> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Class, uLang::CUTF8String Name);

// OverrideLinksQuery of the name of Member in its class, for its glitch list. Null, with no link read, where no class the
// member's class inherits from has the name.
TQueryHandle<FOverrideLinks> GetOverrideLinksOfName(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member);

// What the class of Member, a definition of Project, inherits of Member's name for its own package, with what the link of a
// definition found before overrides dropped: as FindInstanceMember with the origin Inherited once the links are made
// (LSA:1650), of a method with a qualifier on its name those whose first definition is of what the qualifier names. None,
// with no query asked, of a definition that is no member of a class and of a member whose name no class its class inherits
// from has. False where it is not handled.
bool GetInheritedDefinitionsOfName(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member, TArray<TQueryHandle<FDefinition>>& OutInherited);

// What Member, a definition of Project, overrides, in OutOverridden: as CDefinition::GetOverriddenDefinition. None, with no
// link read, of a definition that is no member of a class and of a member whose name no class its class inherits from has.
EOverrideLinkKind GetOverriddenDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member, TQueryHandle<FDefinition>& OutOverridden);

// The first definition of the chain Member overrides, Member itself if it overrides nothing: as
// CDefinition::GetBaseOverriddenDefinition. False where a link of the chain is not handled.
bool GetBaseOverriddenDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member, TQueryHandle<FDefinition>& OutBase);

// Whether the first definition of the chain Member overrides is the same by the candidates (GetAccessibilityRoot), whose
// level DefinitionAccessLevelQuery and GetAccessibilityScope give Member, as by the links, whose level the legacy compiler
// gives it. They differ of a method that is linked with no `override` and of a member whose link is an error. False too where
// either is not handled.
bool IsAccessibilityRootLinked(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Member);

// As CDefinition::IsAccessibleFrom of Inherited, a definition a class inherits, from Scope, for what reads the links of the
// classes the class inherits from. The legacy compiler tests the first definition of the chain by the links
// (LegacyDefinition.cpp:243-247), and IsAccessibleFrom the first by the candidates: where the two are not one definition the
// answer is given only if both tests give it, and is else not handled.
EAccessible IsInheritedAccessibleFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Inherited, const TQueryHandle<FScope>& Scope);

// As CDataDefinition::HasPredictsAttribute (LegacyDataDefinition.cpp:152-165): `predicts` on the first definition of the
// chain Data overrides
ESpecifier HasPredictsAttribute(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Data);

// As CDefinition::TryMarkOverriddenAndConstrainedDefinitionsVisited: false if Definition is in Visited, else adds it and every
// definition down the chain it overrides. OutNotHandled is set, and never reset, where a link of the chain is not handled.
bool TryMarkOverriddenDefinitionsVisited(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, TArray<TQueryHandle<FDefinition>>& Visited,
	bool& OutNotHandled);
