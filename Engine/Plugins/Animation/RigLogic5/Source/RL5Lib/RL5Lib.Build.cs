// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace UnrealBuildTool.Rules
{
	// RigLogic 5 compiled from source at the revision DNA3VendoredRevisions.h records, over RigLogicLib's TRiMD.
	public class RL5Lib : ModuleRules
	{
		// False in the rules of a platform whose instruction sets are fixed: they name those sets, the only ones
		// built and each taken as present, with run-time detection off. RigLogicLib's rules switch RigLogic 4's
		// off on the same platforms, and one binary holds one trimd::getCPUFeatures.
		protected virtual bool bDetectInstructionSets => true;

		public RL5Lib(ReadOnlyTargetRules Target) : base(Target)
		{
			Type = ModuleType.CPlusPlus;
			IWYUSupport = IWYUSupport.None;
			PCHUsage = PCHUsageMode.NoPCHs;
			// A kernel TU opens its instruction set region ahead of every include, which a unity source that parsed
			// the headers earlier would defeat.
			bUseUnity = false;
			bDisableStaticAnalysis = true;

			PublicDependencyModuleNames.AddRange(
				new string[]
				{
					"Core",
					"RigLogicLib",
					"DNA3Lib"
				}
			);
			// The compiled units' sources include DNA3's extension-author tier, which DNA3Lib's Internal gives every module
			// of the plugin that depends on it; its headers refuse a translation unit without this define.
			PrivateDefinitions.Add("DNA3_EXTENSION_AUTHOR=1");

			if (Target.LinkType != TargetLinkType.Monolithic)
			{
				PrivateDefinitions.Add("RL5_BUILD_SHARED");
				PublicDefinitions.Add("RL5_SHARED");
			}

			if (bDetectInstructionSets)
			{
				// Every instruction set the compiler can compile is built and the machine's widest is chosen at
				// run time: a kernel TU's target region elevates it under clang, and cl emits a set's intrinsics
				// without its /arch, the code around them staying at the module's baseline encoding.
				PrivateDefinitions.Add("RL5_AUTODETECT_SSE");
				PrivateDefinitions.Add("RL5_AUTODETECT_AVX");
				PrivateDefinitions.Add("RL5_AUTODETECT_AVX2");
				PrivateDefinitions.Add("RL5_AUTODETECT_AVX512");
				PrivateDefinitions.Add("RL5_AUTODETECT_FMA");
				PrivateDefinitions.Add("RL5_AUTODETECT_NEON");
			}
			else
			{
				PrivateDefinitions.Add("RL5_DISABLE_RUNTIME_FEATURE_DETECTION");
			}

			// Half-float storage is built on the desktop platforms, whose editor tests evaluate both storages, and
			// on the mobile ones, where the plugin's shared rig asks for it (the console rules name it themselves).
			// WinGDK, which asks float storage and has no editor, stays without. URL5Settings::FindTargetBuild states, by
			// platform, what these rules and the platform extensions' build;
			// RigLogic5.RL5.Settings.TheRunningPlatformsBuildHoldsWhatItsEntryStates pins it.
			if (Target.Platform == UnrealTargetPlatform.Win64 ||
					Target.Platform == UnrealTargetPlatform.Linux ||
					Target.Platform == UnrealTargetPlatform.LinuxArm64 ||
					Target.Platform == UnrealTargetPlatform.Mac ||
					Target.Platform == UnrealTargetPlatform.Android ||
					Target.IsInPlatformGroup(UnrealPlatformGroup.IOS))
			{
				PrivateDefinitions.Add("RL5_BUILD_WITH_HALF_FLOATS");
			}

			// Two rotation sequences: the import stores a rig authored XYZ as XZY in the engine's coordinate system, and
			// as XYZ where it keeps the rig's axes.
			PrivateDefinitions.Add("RL5_BUILD_WITH_XYZ_ROTATION_ORDER");
			PrivateDefinitions.Add("RL5_BUILD_WITH_XZY_ROTATION_ORDER");
		}
	}
}
