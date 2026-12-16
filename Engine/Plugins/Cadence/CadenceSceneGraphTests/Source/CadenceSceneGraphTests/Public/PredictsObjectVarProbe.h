// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Component.h"
#include "Entity.h"
#include "Templates/NonNullPointer.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "Tests.predicts_object_var_probe.gen.h"
#include "Tests.predicts_object_var_stable_entity.gen.h"
#include "Tests.predicts_object_var_subobject.gen.h"

namespace verse
{

/** An object a probe owns, which the entity's replication carries as a subobject of the probe. It is neither an entity nor a component, so Predicts builds a client's object for it instead of asking a handler which object it is. */
class predicts_object_var_subobject : public UObject
{
	PREDICTS_OBJECT_VAR_SUBOBJECT_BODY();

public:
	virtual bool IsSupportedForNetworking() const override
	{
		return true;
	}
};

/** An entity whose name is stable for networking, as an entity placed in a level has: a client keeps its own instance, which stays a valid object once the server removed the entity from the scene. */
class predicts_object_var_stable_entity : public entity
{
	PREDICTS_OBJECT_VAR_STABLE_ENTITY_BODY();

public:
	virtual bool IsNameStableForNetworking() const override
	{
		return true;
	}
};

/** The probe of the object-var specs: its Verse side points a <predicts> object reference at another object on the client alone when told to, and asks here which side a run is. It counts here, by the answer, the runs that asked whether the entity its EntityTarget var references is in the scene, and whether the entity it is on is. */
class predicts_object_var_probe : public component
{
	PREDICTS_OBJECT_VAR_PROBE_BODY();

public:
	bool IsClientRun();
	void NoteEntityInScene(TNonNullPtr<entity> Referenced);
	void NoteEntityOutOfScene(TNonNullPtr<entity> Referenced);
	void NoteOwnEntityInScene();
	void NoteOwnEntityOutOfScene();
	bool SubscribesOnBegin();
	bool CancelsOnEnd();
	bool ResetsTargetsOnBegin();

	/** Runs of this instance's handler that found the entity EntityTarget references in the scene, and out of it: the server's runs on the server's probe, a client's speculative ones, forward or replayed, on that client's. */
	int32 EntityInSceneRuns = 0;
	int32 EntityOutOfSceneRuns = 0;
	/** Those of the runs above, of either answer, that a client made while it replayed a frame. */
	int32 EntityResimulatedRuns = 0;
	/** The entity the newest of those runs asked about. */
	TWeakObjectPtr<entity> LastEntityAsked;

	/** Runs of this instance's handler that found the entity this probe is on in the scene, and out of it. A client's runs count on the instance they execute on, which is how a test tells which of its instances of a probe the client runs the handler on. */
	int32 OwnEntityInSceneRuns = 0;
	int32 OwnEntityOutOfSceneRuns = 0;

	/** False while a test holds the handler's first subscription: the probe then begins simulating without subscribing, and the test subscribes the handler with SubscribeTick. */
	bool bSubscribeOnBegin = true;
	/** False for a probe that keeps its subscription when its simulation ends, and so holds one more every time it begins simulating again. */
	bool bCancelOnEnd = true;
	/** False for a probe that keeps the objects its Target, Other and Decoy vars reference when it begins simulating again. */
	bool bResetTargetsOnBegin = true;

private:
	/** What a run that asked records, whatever the answer. */
	void NoteEntityAsked(TNonNullPtr<entity> Referenced);
};

} // namespace verse
