// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/VersePath.h"
#include "Misc/CoreMiscDefines.h"

#define UE_API VERSECODEMODEL_API

class FVerseCodeModel;

/**
 * What the last build compiled, without the model's edits: a class added and not built yet is not in it, and one
 * RemoveClass took out still is until a build no longer has it. Query answers as the model has it; ask here only when
 * the answer has to be what a build has seen.
 *
 * Reached through FVerseCodeModel::Program().
 */
class FVerseCodeModelProgram
{
public:
	UE_NONCOPYABLE(FVerseCodeModelProgram);

	/** Whether the compiled program declares VersePath. */
	UE_API bool HasVersePath(const UE::Core::FVersePath& VersePath) const;

private:
	friend class FVerseCodeModel;

	explicit FVerseCodeModelProgram(FVerseCodeModel& InCodeModel)
		: CodeModel(InCodeModel)
	{
	}

	FVerseCodeModel& CodeModel;
};

#undef UE_API
