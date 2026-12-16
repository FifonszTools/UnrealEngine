// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// HEADER_UNIT_SKIP - Deprecated

UE_DEPRECATED_HEADER(6.0, "Steering is now Rotation Warping. Use #include \"UAF/AnimOps/UAFRotationWarpingAnimOp.h\" instead of \"UAF/AnimOps/UAFSteeringAnimOp.h\".")

#include "UAF/AnimOps/UAFRotationWarpingAnimOp.h"

namespace UE::UAF
{
using FUAFSteeringAnimOp UE_DEPRECATED(6.0, "Steering is now Rotation Warping. Use FUAFRotationWarpingAnimOp instead.") = ::FUAFRotationWarpingAnimOp;
}
