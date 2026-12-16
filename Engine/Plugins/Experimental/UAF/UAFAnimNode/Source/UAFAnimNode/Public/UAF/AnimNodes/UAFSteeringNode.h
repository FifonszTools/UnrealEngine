// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// HEADER_UNIT_SKIP - Deprecated

UE_DEPRECATED_HEADER(6.0, "Steering is now Rotation Warping. Use #include \"UAF/AnimNodes/UAFRotationWarpingNode.h\" instead of \"UAF/AnimNodes/UAFSteeringNode.h\".")

#include "UAF/AnimNodes/UAFRotationWarpingNode.h"

namespace UE::UAF
{
using FUAFSteeringNodeDesc UE_DEPRECATED(6.0, "Steering is now Rotation Warping. Use FUAFRotationWarpingNodeDesc instead.") = ::FUAFRotationWarpingNodeDesc;
using FUAFSteeringNode UE_DEPRECATED(6.0, "Steering is now Rotation Warping. Use UE::UAF::FRotationWarpingNode instead.") = FRotationWarpingNode;
}
