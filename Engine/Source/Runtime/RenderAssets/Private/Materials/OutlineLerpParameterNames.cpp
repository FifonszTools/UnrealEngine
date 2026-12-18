// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/OutlineLerpParameterNames.h"

namespace UE::Materials::OutlineLerp
{
	FName GetLuminanceFactorsParameterName()
	{
		static const FName Name(TEXT("OutlineLerp.LuminanceFactors"));
		return Name;
	}

	FName GetDesaturationFractionParameterName()
	{
		static const FName Name(TEXT("OutlineLerp.DesaturationFraction"));
		return Name;
	}

	FName GetLineScaleMaxParameterName()
	{
		static const FName Name(TEXT("OutlineLerp.LineScaleMax"));
		return Name;
	}

	FName GetFocusFadeRadiusParameterName()
	{
		static const FName Name(TEXT("OutlineLerp.FocusFadeRadius"));
		return Name;
	}
}
