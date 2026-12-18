// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Chaos/PhysicsObject.h"
#include "Components/PrimitiveComponent.h"
#include "UObject/NameTypes.h"
#include "NetPhysEntityStatusProbe.generated.h"

/** Stands for an entity body where the engine reads the replication status of a body by primitive component only: it answers with the physics object it was given. Never registered and never in a world. */
UCLASS(Transient)
class UNetPhysEntityStatusProbe : public UPrimitiveComponent
{
	GENERATED_BODY()

public:
	virtual Chaos::FPhysicsObject* GetPhysicsObjectByName(const FName& Name) const override
	{
		return const_cast<Chaos::FPhysicsObject*>(PhysicsObject);
	}

	Chaos::FConstPhysicsObjectHandle PhysicsObject = nullptr;
};
