// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The static switch branch override registry without Engine: its types are MaterialBuild types, and transient overrides
// drive the queries the material build makes.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR

#include "Materials/Material.h"
#include "Materials/MaterialStaticSwitchBranchOverrideRegistry.h"
#include "Misc/ScopeExit.h"
#include "TestHarness.h"
#include "UObject/Package.h"

namespace UE::MaterialBuild::Tests
{

TEST_CASE("MaterialBuild::StaticSwitchBranchOverrideRegistry::TransientOverrides", "[MaterialBuild][StaticSwitchBranchOverride]")
{
	// BaseCoreRedirects.ini maps the /Script/Engine paths of older saved registries to these. The class is not Optional:
	// an Optional class is never an asset, so saving the registry's package in the editor would delete it.
	CHECK(UMaterialStaticSwitchBranchOverrideRegistry::StaticClass()->GetPathName() == TEXT("/Script/MaterialBuild.MaterialStaticSwitchBranchOverrideRegistry"));
	CHECK_FALSE(UMaterialStaticSwitchBranchOverrideRegistry::StaticClass()->HasAnyClassFlags(CLASS_Optional));
	CHECK(FMaterialStaticSwitchBranchOverride::StaticStruct()->GetPathName() == TEXT("/Script/MaterialBuild.MaterialStaticSwitchBranchOverride"));
	CHECK(FMaterialStaticSwitchBranchOverrideSet::StaticStruct()->GetPathName() == TEXT("/Script/MaterialBuild.MaterialStaticSwitchBranchOverrideSet"));
	CHECK(StaticEnum<EMaterialStaticSwitchBranchOverride>()->GetPathName() == TEXT("/Script/MaterialBuild.EMaterialStaticSwitchBranchOverride"));

	// The test process configures no registry path, so only transient overrides exist.
	CHECK(UMaterialStaticSwitchBranchOverrideRegistry::Get() == nullptr);
	CHECK_FALSE(UMaterialStaticSwitchBranchOverrideRegistry::MayHaveOverrides());

	UMaterial* Material = NewObject<UMaterial>(GetTransientPackage());
	UMaterial* OtherMaterial = NewObject<UMaterial>(GetTransientPackage());
	ON_SCOPE_EXIT
	{
		UMaterialStaticSwitchBranchOverrideRegistry::ClearTransientOverrides(*Material);
	};

	const FName ShaderPlatform(TEXT("PCD3D_SM6"));
	const FName OtherShaderPlatform(TEXT("SF_VULKAN_SM6"));

	FMaterialStaticSwitchBranchOverride OnePlatform;
	OnePlatform.ParameterName = TEXT("OnePlatform");
	OnePlatform.ShaderPlatform = ShaderPlatform;
	OnePlatform.Override = EMaterialStaticSwitchBranchOverride::ForceDynamic;

	FMaterialStaticSwitchBranchOverride EveryPlatform;
	EveryPlatform.ParameterName = TEXT("EveryPlatform");
	EveryPlatform.Override = EMaterialStaticSwitchBranchOverride::ForceDynamic;

	FMaterialStaticSwitchBranchOverride Inherited;
	Inherited.ParameterName = TEXT("Inherited");
	Inherited.Override = EMaterialStaticSwitchBranchOverride::Inherit;

	UMaterialStaticSwitchBranchOverrideRegistry::SetTransientOverrides(*Material, { OnePlatform, EveryPlatform, Inherited });
	CHECK(UMaterialStaticSwitchBranchOverrideRegistry::MayHaveOverrides());

	CHECK(UMaterialStaticSwitchBranchOverrideRegistry::GetOverride(*Material, TEXT("OnePlatform"), ShaderPlatform) == EMaterialStaticSwitchBranchOverride::ForceDynamic);
	CHECK(UMaterialStaticSwitchBranchOverrideRegistry::GetOverride(*Material, TEXT("OnePlatform"), OtherShaderPlatform) == EMaterialStaticSwitchBranchOverride::Inherit);
	CHECK(UMaterialStaticSwitchBranchOverrideRegistry::GetOverride(*Material, TEXT("EveryPlatform"), OtherShaderPlatform) == EMaterialStaticSwitchBranchOverride::ForceDynamic);
	CHECK(UMaterialStaticSwitchBranchOverrideRegistry::GetOverride(*Material, TEXT("Inherited"), ShaderPlatform) == EMaterialStaticSwitchBranchOverride::Inherit);
	CHECK(UMaterialStaticSwitchBranchOverrideRegistry::GetOverride(*Material, TEXT("Unknown"), ShaderPlatform) == EMaterialStaticSwitchBranchOverride::Inherit);
	CHECK(UMaterialStaticSwitchBranchOverrideRegistry::GetOverride(*OtherMaterial, TEXT("EveryPlatform"), ShaderPlatform) == EMaterialStaticSwitchBranchOverride::Inherit);

	int32 NumRead = 0;
	UMaterialStaticSwitchBranchOverrideRegistry::ReadOverrides(*Material,
		[&NumRead](TConstArrayView<FMaterialStaticSwitchBranchOverride> Overrides)
		{
			NumRead = Overrides.Num();
		});
	CHECK(NumRead == 3);

	// An empty array clears a material's overrides, the same as ClearTransientOverrides.
	UMaterialStaticSwitchBranchOverrideRegistry::SetTransientOverrides(*Material, {});
	CHECK_FALSE(UMaterialStaticSwitchBranchOverrideRegistry::MayHaveOverrides());
	CHECK(UMaterialStaticSwitchBranchOverrideRegistry::GetOverride(*Material, TEXT("EveryPlatform"), ShaderPlatform) == EMaterialStaticSwitchBranchOverride::Inherit);

	// Without a configured path there is nowhere to create a stored registry.
	CHECK(UMaterialStaticSwitchBranchOverrideRegistry::GetOrCreate() == nullptr);
}

} // namespace UE::MaterialBuild::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION && WITH_EDITOR
