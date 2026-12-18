// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/VersePath.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Types/VerseCodeModelAccess.h"

/**
 * What the declaration of a class, interface or struct states, without its members: a plain value that points at
 * nothing in the model, so it may be kept and read on any thread. Read with no class extracted: see
 * FVerseCodeModelQuery::GatherClassHeaders.
 */
struct FVerseCodeModelClassHeader
{
	UE::Core::FVersePath VersePath;

	EVerseCodeModelClassKind Kind = EVerseCodeModelClassKind::Class;

	FVerseCodeModelAccessSpecifier Access;

	/** In enumerator order. */
	TArray<EVerseCodeModelClassSpecifier> Specifiers;

	/** The supertypes the declaration names itself, the superclass first, without what they inherit. */
	TArray<UE::Core::FVersePath> Supertypes;

	EVerseCodeModelClassAuthorship Authorship = EVerseCodeModelClassAuthorship::Authored;
};
