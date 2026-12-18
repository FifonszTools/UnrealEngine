// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Misc/AutomationTest.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "ExecutionManager.h"
#include "ExecutionTestUtils.h"

#include "ExecutionManagerTestUtils.generated.h"

UCLASS()
class UExecTestObject: public UObject
{
	GENERATED_BODY()

public:
	
	bool				bHasRun = false;
	uint32				Order = 0;	
	TFunction<void()>	Lambda;

	void Update(float DeltaTime)
	{
		if (Lambda)
			Lambda();
		bHasRun = true;			
	}

};