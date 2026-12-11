// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SceneGraph.skeletal_animation_retarget_method.gen.h"
#include "SceneGraph.translation_retarget_method.gen.h"
#include "StructUtils/InstancedStruct.h"
#include "UAF/AnimOps/UAFRetargetMethodDesc.h"
#include "SkeletalAnimationRetargetMethod.generated.h"

#define UE_API ENTITYSKELETALANIMATION_API

// @import_as target for verse::skeletal_animation_retarget_method.
UCLASS(Abstract, MinimalAPI)
class USkeletalAnimationRetargetMethodBase : public UObject
{
	GENERATED_BODY()
};

namespace verse
{

// Base for retarget methods on a proxy_skeleton_modifier. Plugins derive and override CreateMethodDesc.
class skeletal_animation_retarget_method : public USkeletalAnimationRetargetMethodBase
{
	SKELETAL_ANIMATION_RETARGET_METHOD_DEF()

public:
	// The base implementation returns an empty desc, which means plain remapping.
	virtual TInstancedStruct<UE::UAF::FUAFRetargetMethodDesc> CreateMethodDesc() const
	{
		return TInstancedStruct<UE::UAF::FUAFRetargetMethodDesc>();
	}
};

class translation_retarget_method : public skeletal_animation_retarget_method
{
	TRANSLATION_RETARGET_METHOD_DEF()

public:
	UE_API virtual TInstancedStruct<UE::UAF::FUAFRetargetMethodDesc> CreateMethodDesc() const override;
};

}

#undef UE_API
