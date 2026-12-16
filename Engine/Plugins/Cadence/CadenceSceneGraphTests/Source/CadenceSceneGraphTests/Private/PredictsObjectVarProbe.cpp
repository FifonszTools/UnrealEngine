// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "PredictsObjectVarProbe.h"

#include "IVersePredictsModule.h"
#include "WorldTickDriver.h"

#include "Tests.predicts_object_var_probe.gen.ipp"
#include "Tests.predicts_object_var_stable_entity.gen.ipp"
#include "Tests.predicts_object_var_subobject.gen.ipp"

namespace verse
{

bool predicts_object_var_probe::IsClientRun()
{
	return VersePredicts().IsRunningInClientPredictsContext();
}

void predicts_object_var_probe::NoteEntityInScene(TNonNullPtr<entity> Referenced)
{
	++EntityInSceneRuns;
	NoteEntityAsked(Referenced);
}

void predicts_object_var_probe::NoteEntityOutOfScene(TNonNullPtr<entity> Referenced)
{
	++EntityOutOfSceneRuns;
	NoteEntityAsked(Referenced);
}

void predicts_object_var_probe::NoteEntityAsked(TNonNullPtr<entity> Referenced)
{
	LastEntityAsked = Referenced.Get();
	if (UE::WorldTickDriver::IsResimulatingFrame(GetWorld()))
	{
		++EntityResimulatedRuns;
	}
}

void predicts_object_var_probe::NoteOwnEntityInScene()
{
	++OwnEntityInSceneRuns;
}

void predicts_object_var_probe::NoteOwnEntityOutOfScene()
{
	++OwnEntityOutOfSceneRuns;
}

bool predicts_object_var_probe::SubscribesOnBegin()
{
	return bSubscribeOnBegin;
}

bool predicts_object_var_probe::CancelsOnEnd()
{
	return bCancelOnEnd;
}

bool predicts_object_var_probe::ResetsTargetsOnBegin()
{
	return bResetTargetsOnBegin;
}

} // namespace verse
