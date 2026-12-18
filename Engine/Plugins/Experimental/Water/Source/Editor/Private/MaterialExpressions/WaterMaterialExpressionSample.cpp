// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WaterMaterialExpressionSample.h"

namespace UE::Water
{
	static MIR::FValueRef DefaultSamplePosition(FMaterialEmitter& Em)
	{
		// The water vertex factory applies waves before material WPO. Only the pixel stage gets the pre-wave position through World Position.
		MIR::FFunctionHLSLDesc Vertex;
		Vertex.Name = TEXTVIEW("WaterVertexPosition");
		Vertex.ReturnType = MIR::FType::MakeFloatVector(2);
		Vertex.Code = TEXTVIEW(
			"#if WATER_MESH_FACTORY\n"
			"return GetWaterUndisplacedWorldPosition(Parameters).xy;\n"
			"#else\n"
			"return GetTranslatedWorldPosition(Parameters).xy;\n"
			"#endif\n");
		Vertex.bPure = true;

		const MIR::FValueRef PixelPosition = Em.WorldPosition(WPT_CameraRelativeNoOffsets);
		return Em.StageSwitch(Em.Call(Em.FunctionHLSL(Vertex), {}), Em.Swizzle(PixelPosition, MIR::FSwizzleMask::XY()));
	}

	MIR::FValueRef EmitWaterSample(FMaterialEmitter& Em, const FExpressionInput& Position, FStringView Name, MIR::FType ReturnType, const TCHAR* Code)
	{
		const MIR::FValueRef Value = Em.InputDefault(&Position, [&Em] { return DefaultSamplePosition(Em); });
		if (!Value)
		{
			return Value;
		}

		// Zone indices change with streaming. Resolve the body's zone at the point of use, falling back to the view zone for other meshes.
		const FString Body = FString(TEXT(
			"#if WATER_MESH_FACTORY\n"
			"const int WaterZoneIndex = WaterResolveZoneIndex((int)Parameters.WaterWaveParamIndex);\n"
			"#else\n"
			"const int WaterZoneIndex = WaterViewDefaultZoneIndex();\n"
			"#endif\n")) + Code;

		const FStringView Includes[] = { TEXTVIEW("/Plugin/Water/Private/WaterDataFunctions.ush") };
		MIR::FFunctionHLSLDesc Function;
		Function.Name = Name;
		Function.ReturnType = ReturnType;
		Function.Code = Body;
		Function.Includes = Includes;
		Function.bPure = true;
		Function.PushInputOnlyParameter("SamplePositionXY", MIR::FType::MakeFloatVector(2));
		return Em.Call(Em.FunctionHLSL(Function), { Em.CastToFloat(Value, 2) });
	}
}
