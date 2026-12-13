// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ShaderRuntimeCommon.h"
#include "HAL/IConsoleManager.h"

DEFINE_LOG_CATEGORY(LogShaderRuntime);

static TAutoConsoleVariable<bool> CVarShaderRuntimeBitExactEnabled(
	TEXT("r.ShaderRuntime.BitExact.Enabled"),
	true,
	TEXT("If true, materialization reproduces the compiler's bitcode layout byte for byte, this requires Materialization."),
	ECVF_ReadOnly
);

static TAutoConsoleVariable<bool> CVarShaderRuntimeByteAlignmentEnabled(
	TEXT("r.ShaderRuntime.ByteAlignment.Enabled"),
	true,
	TEXT("If true, attempts to align shader instructions/records to bytes for improved Oodle compression, this requires Materialization.")
);

bool IsShaderRuntimeByteAlignmentEnabled()
{
	return CVarShaderRuntimeByteAlignmentEnabled->GetBool();
}

bool IsShaderRuntimeBitExactEnabled()
{
	return CVarShaderRuntimeBitExactEnabled->GetBool();
}
