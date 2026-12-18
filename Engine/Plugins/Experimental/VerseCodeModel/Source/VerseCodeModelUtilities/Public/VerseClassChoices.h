// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"

#define UE_API VERSECODEMODELUTILITIES_API

class FVerseCodeModel;

/** A class a picker offers, spelled as the code of the scope it is picked for reaches it. */
struct FVerseClassChoice
{
	UE::Core::FVersePath VersePath;

	/** `threat_lost_event`, or `other_module.its_event` from a scope that reaches it through its module. */
	FString SpellingText;

	/** Whether the class is declared in the local module the list was asked for. */
	bool bIsModuleLocal = false;
};

struct FVerseClassChoiceOptions
{
	/** The module whose classes are listed first. Empty for the module of the spelling scope. */
	UE::Core::FVersePath LocalModuleVersePath;

	/** Whether the base class itself is offered, after every class deriving from it. */
	bool bIncludeBaseClass = true;
};

/** The class lists of the pickers bound to a base class and a spelling scope: what an event or a component slot offers. */
class FVerseClassChoices
{
public:
	/**
	 * Every class deriving from BaseClassVersePath that the program declares: the local module's first, then the rest, each
	 * group by name, the base class last. Each is spelled as code in SpellingScopeVersePath reaches it, by name when the
	 * scope gives no spelling.
	 */
	UE_API static TArray<FVerseClassChoice> List(
		const FVerseCodeModel& CodeModel,
		const UE::Core::FVersePath& BaseClassVersePath,
		const UE::Core::FVersePath& SpellingScopeVersePath,
		const FVerseClassChoiceOptions& Options = FVerseClassChoiceOptions());
};

#undef UE_API
