// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "HAL/Platform.h"

// Outside WITH_EDITOR since the nodes need it at runtime.
namespace Metasound::Experimental::ConfigurableTriggerNodes
{
	// Shared input/output ceilings for the configurable trigger nodes. The input tooltips state it, so update them with it.
	constexpr uint32 MaxInputs = 32;
	constexpr uint32 MaxOutputs = 32;
}

#if WITH_EDITOR

#include "Containers/Array.h"

namespace Metasound::Experimental::DynamicInterface { struct FNodeUpdateSpec; }
namespace Metasound::Experimental::NodeUpdate { struct FNodeUpdateSpec; }

// Gathers the node update specs authored beside each replacement node, so StartupModule can register them once
// the nodes themselves are registered. One entry per node that replaces an older registered class.
namespace Metasound::Experimental
{
	namespace ConfigurableValueNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableAbsNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}
	
	namespace ConfigurableAddNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableADEnvelopeNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableADSREnvelopeNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableClampNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableMapRangeNode
	{
		const TArray<NodeUpdate::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}
	namespace ConfigurableDelayNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableDivideNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableConversionNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableCrossfadeNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableMaxNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableMIDIToFreqNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableMinNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableMultiplyNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurablePerlinNoiseNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurablePrintLogNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableRandomNode
	{
		const TArray<NodeUpdate::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableSubtractNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableTriggerAccumulatorNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableTriggerAnyNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableTriggerCompareNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableTriggerOnThresholdNode
	{
		const TArray<NodeUpdate::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableTriggerOnValueChangeNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableTriggerRouteNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableTriggerSelectNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}

	namespace ConfigurableTriggerSequenceNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs();
	}
} // namespace Metasound::Experimental

#endif // WITH_EDITOR
