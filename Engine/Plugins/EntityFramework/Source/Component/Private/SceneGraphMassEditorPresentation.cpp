// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SceneGraphMassEditorPresentation.h"

#if WITH_EDITOR

#include "Entity.h"
#include "EntityMassHelper.h"
#include "EntityTypedElementSupport.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "StructUtils/InstancedStruct.h"
#include "StructUtils/StructView.h"

namespace UE::SceneGraphMass::EditorPresentation
{
	void PublishTypedElement(const TNotNull<verse::entity*> Entity)
	{
		FMassTypeElementFragment TypeElementFragment;
		TypeElementFragment.TypeElementHandle = UE::EntityTypedElementSupport::AcquireTypedElementHandle(Entity, /*bAllowCreate*/true);
		if (!TypeElementFragment.TypeElementHandle.IsSet())
		{
			return;
		}

		// Not AddInitializationFragment: that only stages into the pending composition, and a component added to an entity
		// already in the scene finds it built, where the staged value would never be consumed.
		// Latest write wins, which is harmless here since every publisher writes the entity's one handle.
		UE::SceneGraphAPI::Mass::AddFragmentInstance(Entity, FConstStructView::Make(TypeElementFragment));
	}

	void PublishVisualizationState(const TNotNull<verse::entity*> Entity, FInstancedStruct&& State)
	{
		// Swap adds the fragment on the first publish
		// and replaces the value in a single archetype/chunk change on later updates.
		// Same-value calls are absorbed inside SwapConstFragmentToShare.
		UE::SceneGraphAPI::Mass::SwapConstFragmentToShare(Entity, MoveTemp(State));
	}

	void RepublishVisualizationState(const TNotNull<verse::entity*> Entity, FInstancedStruct&& State, const FName SignalName)
	{
		PublishVisualizationState(Entity, MoveTemp(State));

		// Before scene entry the entity has no Mass state to signal,
		// and its creation consumes the fragment as just published.
		if (Entity->IsInScene())
		{
			UE::SceneGraphAPI::Mass::Signal(Entity, SignalName);
		}
	}
}

#endif // WITH_EDITOR
