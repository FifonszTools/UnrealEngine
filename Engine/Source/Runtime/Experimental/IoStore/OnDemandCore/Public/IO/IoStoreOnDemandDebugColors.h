// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Math/Color.h"

/**
 * Colours of on-demand streaming states in the debug visualizers (ias.StreamingVisualizer and game-side views),
 * so that a colour means the same state in each.
 */
namespace UE::IoStore::OnDemandDebugColors
{

inline constexpr FLinearColor Resident(0.35f, 0.35f, 0.35f);	// Nothing is waiting on on-demand data
inline constexpr FLinearColor Queued(0.85f, 0.4f, 0.4f);		// Requested, no data received yet
inline constexpr FLinearColor Downloading(1.0f, 0.9f, 0.0f);	// Data is arriving
inline constexpr FLinearColor CacheHit(0.25f, 0.5f, 1.0f);		// Arrived from the local cache
inline constexpr FLinearColor Downloaded(0.0f, 1.0f, 0.2f);	// Arrived over HTTP
inline constexpr FLinearColor Canceled(0.75f, 0.75f, 0.75f);	// Canceled before it arrived

} // namespace UE::IoStore::OnDemandDebugColors
