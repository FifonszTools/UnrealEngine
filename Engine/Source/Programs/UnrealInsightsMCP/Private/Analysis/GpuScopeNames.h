// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"

namespace TraceAnalysisCore
{

/** The display name of a scope, and the material and mesh of a draw, when the trace does not give them. */
inline constexpr const TCHAR* GpuUnknownName = TEXT("(unknown)");

/** The timer of the frame breadcrumb. Its children are the passes of a queue with no scene scope. */
inline constexpr const TCHAR* GpuFrameTimerName = TEXT("Frame");

/**
 * The name of a GPU scope in the tools: the timer name, then " - " and the payload values joined by ", ",
 * then the format in square brackets, unless the format is only one specifier.
 * A scope with no values and a format: the timer name, then " - " and the format. A timer name that holds a '%': the
 * values alone. A timer whose payload changes almost every frame gives its timer name alone, and its payload is not read.
 *
 * @param TimerName  The timer name as the GPU analyzer stores it.
 * @param Format     The metadata spec format as the analyzer stores it, or nullptr.
 * @param Payload    The CBOR values of the scope, or empty.
 * @return false when a payload value cannot be read; OutName is then the timer name.
 */
bool MakeGpuScopeDisplayName(const TCHAR* TimerName, const TCHAR* Format, TConstArrayView<uint8> Payload, FString& OutName);

/**
 * The material, mesh and instance count of a draw, read by position. bHasLod: the LOD is between the mesh and the
 * instance count, as in the format "%s %s LOD%d (%u instances)"; else the format is "%s %s (%u instances)".
 * False when a value is missing, has another type, or is followed by more bytes.
 */
bool ReadGpuDrawValues(TConstArrayView<uint8> Payload, bool bHasLod, FString& OutMaterial, FString& OutMesh, uint32& OutInstances);

} // namespace TraceAnalysisCore
