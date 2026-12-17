// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/LookupQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"

#include "uLang/Common/Text/UTF8String.h"

// The digest of a package: as DigestGenerator::Generate of the legacy compiler (LegacyDigestGenerator.cpp), unfiltered.

// What starts a line that stands for what the digest does not print yet: "# not handled: <reason>" before the line of a
// definition says the lines of that definition itself are not known. What is in it is printed, unless the line after is
// its name alone.
inline constexpr char GDigestNotHandledPrefix[] = "# not handled: ";

// As GDigestNotHandledPrefix, of a definition the legacy compiler may not print at all
inline constexpr char GDigestNotHandledIfAnyPrefix[] = "# not handled if any: ";

struct FGlobalQualifiers
{
	static constexpr bool bUsesPackedSerializer = true;

	// The implicit qualifier of each definition of the name that is in a module, each once: the module's
	TOffsetArray<FQualifier> Qualifiers;
};
NESS_REFLECT_STRUCT(, FGlobalQualifiers, void, Qualifiers);

// What every module of Project has of Name, as CSemanticProgram::GetGlobalDefinitionsBySymbol of the legacy compiler: the
// definitions whose scope is a module or a snippet, in every package, the built-in ones and the modules in a module too.
// Of each its implicit qualifier, which is all the digest reads of them. Changes only when a module gains or loses the name.
void GlobalQualifiersQuery(IQueryContext& Context, TOutputHandle<FGlobalQualifiers> OutHandle, TQueryHandle<FDesugaredProject> Project, uLang::CUTF8String Name);

struct FPackageDigest
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Text;
};
NESS_REFLECT_STRUCT(, FPackageDigest, void, Text);

// The unfiltered digest of Package, a package of Project: the text CDigestGeneratorImpl::Generate makes of it, from the
// definitions of the package's modules in the order of ModuleMembersQuery and TypeMembersQuery, which is not the legacy
// compiler's order.
// Not handled, each a line of GDigestNotHandledPrefix: an attribute whose class is not known, the arguments of `available{..}`,
// a definition whose type, signature, super types, access level or override link is not handled, a `union`, the variance
// members of a parametric class.
// A package with errors has a text too, as the query asks for no error: whether to use it is the caller's to decide. The
// legacy toolchain calls the generator only on a build with no error.
// TODO: the filtered modes (IsAccessibleFromFilterScope and PublifyType of LegacyDigestGenerator.cpp), `@deprecated` on a
// `using` (DeclareDependencyOnScope), the packages the digest depends on, and the glitches.
void PackageDigestQuery(IQueryContext& Context, TOutputHandle<FPackageDigest> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDesugaredPackage> Package);
