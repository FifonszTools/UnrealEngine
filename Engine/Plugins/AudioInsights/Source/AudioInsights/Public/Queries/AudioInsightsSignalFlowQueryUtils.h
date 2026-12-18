// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "HAL/Platform.h"
#include "Misc/Optional.h"
#include "Queries/AudioInsightsQueryTypes.h"
#include "Templates/Tuple.h"

#define UE_API AUDIOINSIGHTS_API

// Signal flow query logic over plain data, shared by FSignalFlowTraceProvider and the tests.
namespace UE::Audio::Insights::Queries
{
	// Entry ids are only unique per node type, so the type goes in the upper 32 bits.
	inline int64 MakeSignalFlowNodeId(const EAudioInsightsSignalFlowNodeType InNodeType, const uint32 InEntryId)
	{
		return (static_cast<int64>(InNodeType) << 32) | static_cast<int64>(InEntryId);
	}

	// Applies the signal flow filter on top of MatchesFilter: NodeTypes must list the node's type, EntryIds is an exact match.
	UE_API bool MatchesSignalFlowFilter(const FAudioInsightsSignalFlowFilter& InFilter, const FAudioInsightsSignalFlowNode& InNode);

	// Keeps the nodes InFilter matches, every node directly connected to one, and the connections that touch a matched node. Nodes keep their
	// order. Every connection end must be one of InNodes.
	UE_API FAudioInsightsSignalFlowGraph SelectSignalFlow(const FAudioInsightsSignalFlowFilter& InFilter, TConstArrayView<FAudioInsightsSignalFlowNode> InNodes, TConstArrayView<FAudioInsightsSignalFlowConnection> InConnections);

	// InName is the traced name: an object path names the node after its asset, any other name is used as is (actor labels, devices, code-generated buses).
	UE_API FAudioInsightsSignalFlowNode MakeSignalFlowNode(const int64 InDeviceId, const EAudioInsightsSignalFlowNodeType InNodeType, const uint32 InEntryId, const FString& InName);

	// Assembles the signal flow graph of one device at a point in time from cached messages, which can be added in any order.
	// A node exists when it was seen alive no earlier than its latest stop, and connections count only between existing nodes.
	class FSignalFlowGraphBuilder
	{
	public:
		UE_API explicit FSignalFlowGraphBuilder(const int64 InDeviceId);

		// Records a start or alive ping; the name of the latest one is kept.
		UE_API void AddNode(const EAudioInsightsSignalFlowNodeType InNodeType, const uint32 InEntryId, const FString& InName, const double InTimestamp);

		UE_API void StopNode(const EAudioInsightsSignalFlowNodeType InNodeType, const uint32 InEntryId, const double InTimestamp);

		// Node ids come from MakeSignalFlowNodeId. A repeated connection keeps one entry, taking the send level when one is given.
		UE_API void AddConnection(const int64 InFromNodeId, const int64 InToNodeId, const EAudioInsightsSignalFlowConnectionType InConnectionType, const TOptional<float>& InSendLevel);

		// Empty when no node other than the device node exists, as the live graph drops such devices.
		// Nodes are in node id order, the order FindSignalFlow returns them in.
		UE_API FAudioInsightsSignalFlowGraph Build(const FAudioInsightsSignalFlowFilter& InFilter) const;

	private:
		struct FNodeState
		{
			FAudioInsightsSignalFlowNode Node;
			double LatestAliveTime = 0.0;
		};

		using FConnectionKey = TTuple<int64, int64, EAudioInsightsSignalFlowConnectionType>;

		TMap<int64, FNodeState> Nodes;
		TMap<int64, double> LatestStopTimes;
		TMap<FConnectionKey, TOptional<float>> Connections;
		int64 DeviceId = INDEX_NONE;
	};
} // namespace UE::Audio::Insights::Queries

#undef UE_API
