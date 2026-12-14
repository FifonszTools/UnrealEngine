// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class WebTests : TestModuleRules
{
	static WebTests()
	{
		if (InTestMode)
		{
			TestMetadata = new Metadata();
			TestMetadata.TestName = "Web";
			TestMetadata.TestShortName = "Web";
			TestMetadata.ReportType = "testdata";
			TestMetadata.SupportedPlatforms.Add(UnrealTargetPlatform.Linux);
			TestMetadata.SupportedPlatforms.Add(UnrealTargetPlatform.Mac);
			TestMetadata.SupportedPlatforms.Add(UnrealTargetPlatform.Android);
			TestMetadata.SupportedPlatforms.Add(UnrealTargetPlatform.IOS);
			TestMetadata.PlatformsRunUnsupported.Remove(UnrealTargetPlatform.Android);

			TestMetadata.HasAfterSteps = false;
			TestMetadata.PlatformCompilationExtraArgs.Add(UnrealTargetPlatform.Win64, "-allmodules");
			TestMetadata.PlatformCompilationExtraArgs.Add(UnrealTargetPlatform.Linux, "-allmodules");
			TestMetadata.PlatformCompilationExtraArgs.Add(UnrealTargetPlatform.LinuxArm64, "-allmodules");
			TestMetadata.PlatformCompilationExtraArgs.Add(UnrealTargetPlatform.Mac, "-allmodules");
			TestMetadata.PlatformCompilationExtraArgs.Add(UnrealTargetPlatform.IOS, "-allmodules");
			TestMetadata.PlatformCompilationExtraArgs.Add(UnrealTargetPlatform.TVOS, "-allmodules");
			TestMetadata.PlatformCompilationExtraArgs.Add(UnrealTargetPlatform.Android, "-allmodules  -architectures=arm64");
			TestMetadata.PlatformCompilationExtraArgs.Add(UnrealTargetPlatform.VisionOS, "-allmodules");
		}
	}

	public WebTests(ReadOnlyTargetRules Target) : base(Target)
	{
		// Regression tests need direct connection access to force socket backpressure before response callbacks.
		PrivateIncludePaths.Add("Runtime/Online/HTTPServer/Private");
		PrivateIncludePaths.Add("Runtime/Sockets/Private");
		// The TLS tests of the local http server stand in for the engine-internal TLS session it runs on.
		PrivateIncludePaths.Add("Runtime/Online/SSL/Internal");

		PrivateDependencyModuleNames.AddRange(
			new string[] {
				"ApplicationCore",
				"Core",
				"EventLoop",
				"HTTP",
				"SSL",
				"HTTPServer",
				"Sockets",
				"WebSockets",
				"XMPP",
				"Json"
			});

		// The same platforms as WebSocketServer.Build.cs builds the server for. Elsewhere the module is left out of the
		// test program rather than compiled as an empty one.
		bool bWithWebSocketServer = Target.Platform == UnrealTargetPlatform.Win64
			|| Target.Platform == UnrealTargetPlatform.Mac
			|| Target.IsInPlatformGroup(UnrealPlatformGroup.Unix);
		if (bWithWebSocketServer)
		{
			PrivateDependencyModuleNames.Add("WebSocketServer");
		}
		PrivateDefinitions.Add("WEBTESTS_WITH_WEBSOCKETSERVER=" + (bWithWebSocketServer ? "1" : "0"));

		// The libwebsockets client sets no minimum TLS version, so whether a wss server offering only TLS 1.0/1.1
		// is rejected depends on the defaults of the OpenSSL it links; OpenSSL 3 refuses those versions.
		PrivateDefinitions.Add("WEBTESTS_SSL_OPENSSL3=" + (OpenSSL.TargetUsesOpenSSL3(Target) ? "1" : "0"));
	}
}


