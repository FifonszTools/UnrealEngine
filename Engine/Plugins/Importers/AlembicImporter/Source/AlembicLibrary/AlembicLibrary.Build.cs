// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using UnrealBuildTool;

public class AlembicLibrary : ModuleRules
{
    public AlembicLibrary(ReadOnlyTargetRules Target) : base(Target)
	{
        PublicDependencyModuleNames.AddRange(
			new string[] {
				"Core",
				"CoreUObject",
				"Engine",
                "InputCore",
                "UnrealEd",
                "GeometryCache",
                "Imath",
                "AlembicLib",
                "MeshUtilities",
                "MaterialUtilities",
                "PropertyEditor",
                "SlateCore",
                "Slate",
                "Eigen",
                "RenderCore",
                "RHI"
			}
		);

        PrivateDependencyModuleNames.AddRange(
            new string[] {
				"EditorFramework",
                "MeshDescription",
				"StaticMeshDescription",
            }
        );

		CppCompileWarningSettings.UnsafeTypeCastWarningLevel = WarningLevel.Error;

		// The Alembic SDK uses C++ exceptions for errors, and its header templates catch these exceptions.
		// Because these templates compile into this module, this module must set bEnableExceptions.
		// Targets that use the AutoRTFM compiler (for example, UEFN) do not enable C++ exceptions for all modules.
		bEnableExceptions = true;
	}
}
