// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	// Wasm has no OpenSSL: random bytes come from crypto.getRandomValues and SHA-256 from Boost.Hash2 (EncryptionContextWasm.h)
	public class PlatformCryptoContext_Wasm : PlatformCryptoContext
	{
		protected override bool DefaultToSSL { get { return false; } }
		protected override string PlatformEncryptionContextHeader { get { return "EncryptionContextWasm.h"; } }

		public PlatformCryptoContext_Wasm(ReadOnlyTargetRules Target) : base(Target)
		{
			PrivateDependencyModuleNames.Add("Boost");
		}
	}
}
