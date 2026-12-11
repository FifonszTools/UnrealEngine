// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/*=============================================================================
	MaterialExpressionCompile.cpp: FMaterialCompiler helpers.
=============================================================================*/

#include "Misc/CoreMiscDefines.h"

// Only material compilation calls these: the translators, built with editor-only data, and the expressions' Compile functions, built in the editor.
#if WITH_EDITORONLY_DATA
#include "MaterialCompiler.h"

int32 FMaterialCompiler::Errorf(const TCHAR* Format, ...)
{
	TCHAR ErrorText[2048];
	GET_TYPED_VARARGS(TCHAR, ErrorText, UE_ARRAY_COUNT(ErrorText), UE_ARRAY_COUNT(ErrorText) - 1, Format, Format);
	return Error(ErrorText);
}

int32 FMaterialCompiler::ScalarParameter(FName ParameterName, float DefaultValue)
{
	return NumericParameter(EMaterialParameterType::Scalar, ParameterName, DefaultValue);
}

int32 FMaterialCompiler::VectorParameter(FName ParameterName, const FLinearColor& DefaultValue)
{
	return NumericParameter(EMaterialParameterType::Vector, ParameterName, DefaultValue);
}
#endif // WITH_EDITORONLY_DATA
