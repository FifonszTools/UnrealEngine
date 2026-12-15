// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Component.h"
#include "SpatialMath/Vector3.h"

#include "Perception.actor_hearing_emitter_component.gen.h"
#include "Perception.hearing_detector_component.gen.h"
#include "Perception.hearing_emitter_component.gen.h"

namespace verse
{
	/**
	 * Native counterpart of the Verse `hearing_emitter_component`. Declares no members; it exists so C++
	 * has a class to name, because an engine noise must present as some emitter type for a detector's
	 * EmitterType match to succeed.
	 */
	class hearing_emitter_component : public component
	{
		HEARING_EMITTER_COMPONENT_DEF();
	};

	/**
	 * Native counterpart of the Verse `hearing_detector_component`, so a noise raised engine-side can be
	 * delivered into Verse and one noise reaches both a UAIPerceptionComponent and a hearing detector. The
	 * delivery entry point is the Verse class's <native_callable>; no state is read from here.
	 */
	class hearing_detector_component : public component
	{
		HEARING_DETECTOR_COMPONENT_DEF();
	};

	/**
	 * Native counterpart of the Verse `actor_hearing_emitter_component`, standing in for an actor that made
	 * a noise. It is a `hearing_emitter_component` by inheritance, so a detector's EmitterType match
	 * accepts it. The fields below are backed natively because the bridge writes them, not Verse content.
	 */
	class actor_hearing_emitter_component : public hearing_emitter_component
	{
		ACTOR_HEARING_EMITTER_COMPONENT_DEF();

	public:
		/** Backing store for the Verse `ActorLoudness`. Written when a noise is raised, read by GetPassiveHearingData. */
		TPtr<double> ActorLoudness;

		/** Backing store for the Verse `ActorNoisePosition`. Written alongside ActorLoudness, for the same reason. */
		TPtr<::FVVector3> ActorNoisePosition;

		/** Backing store for the Verse `ActorNoiseId`. Incremented before and after each noise is delivered, so its hearing data is only reused during that delivery. */
		TPtr<int64> ActorNoiseId;

		/** Backing store for the Verse `ActorNoiseTag`: FAINoiseEvent::Tag as text. Written alongside ActorLoudness, emptied after the delivery. */
		TPtr<string> ActorNoiseTag;
	};
}
