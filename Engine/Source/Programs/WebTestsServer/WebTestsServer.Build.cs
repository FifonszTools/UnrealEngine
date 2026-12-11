// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class WebTestsServer : ModuleRules
{
	public WebTestsServer(ReadOnlyTargetRules Target) : base(Target)
	{
		bUseUnity = false;

		PrivateDependencyModuleNames.AddRange(
			new string[] {
				"Core",
				"ApplicationCore",
				"MainLoop",
				"Projects",
				"HTTPServer",
				"WebSocketServer",
				"Sockets",
				"SSL",
				"Json",
			});

		// The TLS test ports run on the engine-internal TLS sessions of the SSL module.
		PrivateIncludePaths.Add("Runtime/Online/SSL/Internal");

		// The certificate generation of the TLS test ports (WebTestsTlsCerts.cpp) calls OpenSSL directly. The TLS
		// sessions themselves (WebTestsTlsProxy.cpp) come from the SSL module.
		AddEngineThirdPartyPrivateStaticDependencies(Target, "OpenSSL");
	}
}
