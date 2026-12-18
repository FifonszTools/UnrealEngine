// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Api/VerseCodeModelProgram.h"

#include "Compiler/VerseCodeModelProgramReader.h"
#include "VerseCodeModel.h"

bool FVerseCodeModelProgram::HasVersePath(const UE::Core::FVersePath& VersePath) const
{
	return CodeModel.Reader->ResolveDefinition(VersePath) != nullptr;
}
