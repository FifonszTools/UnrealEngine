// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"

// Which native packages a EVerseCodeModelPackageMode::NamedNativePackagesWithSnippets compile is rooted at. A package
// is known here by the Verse path of its root module alone; the packages a root depends on are Solaris's to add.
namespace UE::VerseCodeModel::Private
{

/**
 * Adds to InOutVersePaths the Verse paths Text spells out, as `/Verse.org/Simulation` in a using or
 * `/Verse.org/Simulation/agent` in a qualifier, each once. Read from the characters alone: a path in a comment or a
 * string is gathered too, and a path that holds a qualifier, as `/a/(/b:)c`, is gathered up to it.
 */
void GatherNamedVersePaths(FStringView Text, TArray<FString>& InOutVersePaths);

/**
 * Whether a native package rooted at PackageVersePath is named by one of NamedVersePaths: a path at or under the
 * package's root, or a module that holds the root. Case-sensitive, as Verse paths are. A package with no root path
 * is named by any path, as nothing says what it holds.
 */
bool IsNativePackageNamed(FStringView PackageVersePath, TConstArrayView<FString> NamedVersePaths);

} // namespace UE::VerseCodeModel::Private
