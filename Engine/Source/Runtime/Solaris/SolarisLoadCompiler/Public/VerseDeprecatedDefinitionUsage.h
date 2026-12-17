// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Set.h"
#include "Containers/Utf8String.h"

/** Cook-wide @deprecated/@discontinued Verse usage, as written to CompileDiagnostics.json. */
struct FVerseDeprecatedDefinitionUsage
{
	/** From compiling Verse source, unioned across the cook. */
	const TSet<FUtf8String>& VerseDeprecated;
	const TSet<FUtf8String>& VerseDiscontinued;
	/** From serialized data - a placed asset or an @editable-picked type. */
	const TSet<FUtf8String>& SerializedDeprecated;
	const TSet<FUtf8String>& SerializedDiscontinued;
};
