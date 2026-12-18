// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Containers/ArrayView.h"

/**
 * One compile's output, as FVerseCodeModelCompiler::Compile and GetProgram hand it out.
 *
 * The editor's program is replaced by every editor build: hold it weakly, as GetProgram does, since reading it once the
 * next build has started reads whatever that build left. A local program owns everything it was compiled into, so it
 * stays readable for as long as it is held.
 */
class IVerseCodeModelProgram
{
public:
	virtual ~IVerseCodeModelProgram() = default;

	/** False when the compile reported an error. The program then holds what the compiler made of the source anyway. */
	virtual bool Succeeded() const = 0;

	virtual TConstArrayView<FVerseCodeModelDiagnostic> GetDiagnostics() const = 0;
};
