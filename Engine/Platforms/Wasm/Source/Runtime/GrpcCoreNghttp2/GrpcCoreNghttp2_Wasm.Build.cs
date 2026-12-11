// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class GrpcCoreNghttp2_Wasm : GrpcCoreNghttp2
{
	public GrpcCoreNghttp2_Wasm(ReadOnlyTargetRules Target) : base(Target)
	{
		// nghttp2 over FSocket and OpenSSL has no browser equivalent, so -allmodules leaves this backend out
		PrecompileForTargets = PrecompileTargetsType.None;
	}
}
