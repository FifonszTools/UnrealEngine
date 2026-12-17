// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GaussianSplatImportOptions.h"
#include "GaussianSplatCommon.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(GaussianSplatImportOptions)

static_assert(int32(EGaussianSplatSHDegree::Three) == GaussianSplatCommon::MaxSupportedSHDegree, "EGaussianSplatSHDegree must cover every supported SH degree");

TOptional<int32> UE::GaussianSplatImport::GetSHDegree(EGaussianSplatSHDegree SHDegree)
{
	if (SHDegree == EGaussianSplatSHDegree::Unlimited)
	{
		return {};
	}
	return int32(SHDegree);
}
