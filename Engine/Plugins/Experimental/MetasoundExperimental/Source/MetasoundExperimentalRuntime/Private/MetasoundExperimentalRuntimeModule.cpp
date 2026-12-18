// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetasoundExperimentalRuntimeModule.h"

#include "MetasoundConfigurablePrintLogNode.h"
#include "MetasoundDynamicInterfaceNodeUpdate.h"
#include "MetasoundExperimentalNodeUpdates.h"
#include "MetasoundFrontendModuleRegistrationMacros.h"
#include "Modules/ModuleManager.h"

void FMetasoundExperimentalRuntimeModule::StartupModule()
{
	FModuleManager::Get().LoadModule("AudioExperimentalRuntime");
	METASOUND_REGISTER_ITEMS_IN_MODULE

#if WITH_EDITORONLY_DATA
	Metasound::Experimental::ConfigurablePrintLogNode::RegisterCookTransforms();
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
	// Must follow node registration: RegisterNodeUpdates resolves each replacement's registered minor version
	// from the registry before it constructs the transform. One line per node that replaces an older registered
	// class. Keep what it hands back, it is what ShutdownModule unregisters.
	using namespace Metasound::Experimental;
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableValueNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableAbsNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableAddNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableADEnvelopeNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableADSREnvelopeNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableClampNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(NodeUpdate::RegisterNodeUpdates(ConfigurableMapRangeNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableDelayNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableDivideNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableConversionNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableCrossfadeNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableMaxNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableMIDIToFreqNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableMinNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableMultiplyNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurablePerlinNoiseNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurablePrintLogNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(NodeUpdate::RegisterNodeUpdates(ConfigurableRandomNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableSubtractNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableTriggerAccumulatorNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableTriggerAnyNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableTriggerCompareNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(NodeUpdate::RegisterNodeUpdates(ConfigurableTriggerOnThresholdNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableTriggerOnValueChangeNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableTriggerRouteNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableTriggerSelectNode::GetNodeUpdateSpecs()));
	NodeUpdateRegistrations.Append(DynamicInterface::RegisterNodeUpdates(ConfigurableTriggerSequenceNode::GetNodeUpdateSpecs()));
#endif // WITH_EDITOR
}

void FMetasoundExperimentalRuntimeModule::ShutdownModule()
{
#if WITH_EDITOR
	// Before METASOUND_UNREGISTER_ITEMS_IN_MODULE below, so no transform outlives the replacement class it
	// resolved to.
	using namespace Metasound::Experimental;
	DynamicInterface::UnregisterNodeUpdates(NodeUpdateRegistrations);
	NodeUpdateRegistrations.Empty();
#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
	Metasound::Experimental::ConfigurablePrintLogNode::UnregisterCookTransforms();
#endif // WITH_EDITORONLY_DATA

	METASOUND_UNREGISTER_ITEMS_IN_MODULE
}

METASOUND_IMPLEMENT_MODULE_REGISTRATION_LIST
IMPLEMENT_MODULE(FMetasoundExperimentalRuntimeModule, MetasoundExperimentalRuntime);

