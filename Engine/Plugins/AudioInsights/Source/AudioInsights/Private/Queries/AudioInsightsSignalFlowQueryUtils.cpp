// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Queries/AudioInsightsSignalFlowQueryUtils.h"

#include "Algo/Copy.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Math/UnrealMathUtility.h"
#include "Queries/AudioInsightsQueryUtils.h"
#include "UObject/SoftObjectPath.h"

namespace UE::Audio::Insights::Queries
{
	bool MatchesSignalFlowFilter(const FAudioInsightsSignalFlowFilter& InFilter, const FAudioInsightsSignalFlowNode& InNode)
	{
		const bool bMatchesNodeType = InFilter.NodeTypes.IsEmpty() || InFilter.NodeTypes.Contains(InNode.NodeType);
		const bool bMatchesEntryId  = InFilter.EntryIds.IsEmpty()  || InFilter.EntryIds.Contains(InNode.EntryId);

		return bMatchesNodeType && bMatchesEntryId && MatchesFilter(InFilter, InNode.AssetPath, InNode.DisplayName);
	}

	FAudioInsightsSignalFlowGraph SelectSignalFlow(const FAudioInsightsSignalFlowFilter& InFilter, TConstArrayView<FAudioInsightsSignalFlowNode> InNodes, TConstArrayView<FAudioInsightsSignalFlowConnection> InConnections)
	{
		TSet<int64> MatchedNodeIds;
		
		for (const FAudioInsightsSignalFlowNode& Node : InNodes)
		{
			if (MatchesSignalFlowFilter(InFilter, Node))
			{
				MatchedNodeIds.Add(Node.NodeId);
			}
		}

		TSet<int64> SelectedNodeIds = MatchedNodeIds;
		TArray<FAudioInsightsSignalFlowConnection> Connections;
		
		for (const FAudioInsightsSignalFlowConnection& Connection : InConnections)
		{
			if (MatchedNodeIds.Contains(Connection.FromNodeId) || MatchedNodeIds.Contains(Connection.ToNodeId))
			{
				SelectedNodeIds.Add(Connection.FromNodeId);
				SelectedNodeIds.Add(Connection.ToNodeId);
				Connections.Add(Connection);
			}
		}

		TArray<FAudioInsightsSignalFlowNode> Nodes;
		Algo::CopyIf(InNodes, Nodes, [&SelectedNodeIds](const FAudioInsightsSignalFlowNode& InNode) { return SelectedNodeIds.Contains(InNode.NodeId); });

		return FAudioInsightsSignalFlowGraph{ .Nodes = MoveTemp(Nodes), .Connections = MoveTemp(Connections) };
	}

	FAudioInsightsSignalFlowNode MakeSignalFlowNode(const int64 InDeviceId, const EAudioInsightsSignalFlowNodeType InNodeType, const uint32 InEntryId, const FString& InName)
	{
		const FSoftObjectPath ObjectPath(InName);
		const FString AssetName = ObjectPath.GetAssetName();

		return FAudioInsightsSignalFlowNode{
			.NodeId      = MakeSignalFlowNodeId(InNodeType, InEntryId),
			.EntryId     = static_cast<int64>(InEntryId),
			.DeviceId    = InDeviceId,
			.NodeType    = InNodeType,
			.AssetPath   = ObjectPath.IsValid() ? InName : FString(),
			.DisplayName = AssetName.IsEmpty() ? InName : AssetName };
	}

	FSignalFlowGraphBuilder::FSignalFlowGraphBuilder(const int64 InDeviceId)
		: DeviceId(InDeviceId)
	{
	}

	void FSignalFlowGraphBuilder::AddNode(const EAudioInsightsSignalFlowNodeType InNodeType, const uint32 InEntryId, const FString& InName, const double InTimestamp)
	{
		const int64 NodeId = MakeSignalFlowNodeId(InNodeType, InEntryId);

		FNodeState* const State = Nodes.Find(NodeId);
		if (State == nullptr)
		{
			Nodes.Add(NodeId, FNodeState{ .Node = MakeSignalFlowNode(DeviceId, InNodeType, InEntryId, InName), .LatestAliveTime = InTimestamp });
		}
		else if (InTimestamp >= State->LatestAliveTime)
		{
			State->Node = MakeSignalFlowNode(DeviceId, InNodeType, InEntryId, InName);
			State->LatestAliveTime = InTimestamp;
		}
	}

	void FSignalFlowGraphBuilder::StopNode(const EAudioInsightsSignalFlowNodeType InNodeType, const uint32 InEntryId, const double InTimestamp)
	{
		double& LatestStopTime = LatestStopTimes.FindOrAdd(MakeSignalFlowNodeId(InNodeType, InEntryId), InTimestamp);
		LatestStopTime = FMath::Max(LatestStopTime, InTimestamp);
	}

	void FSignalFlowGraphBuilder::AddConnection(const int64 InFromNodeId, const int64 InToNodeId, const EAudioInsightsSignalFlowConnectionType InConnectionType, const TOptional<float>& InSendLevel)
	{
		TOptional<float>& SendLevel = Connections.FindOrAdd(FConnectionKey(InFromNodeId, InToNodeId, InConnectionType));
		if (InSendLevel.IsSet())
		{
			SendLevel = InSendLevel;
		}
	}

	FAudioInsightsSignalFlowGraph FSignalFlowGraphBuilder::Build(const FAudioInsightsSignalFlowFilter& InFilter) const
	{
		TArray<FAudioInsightsSignalFlowNode> ExistingNodes;
		TSet<int64> ExistingNodeIds;
		bool bHasNodeOtherThanDevice = false;

		// The live provider removes a node only when it stops later than it was last seen alive
		for (const auto& [NodeId, State] : Nodes)
		{
			const double* const LatestStopTime = LatestStopTimes.Find(NodeId);
			if (LatestStopTime && State.LatestAliveTime < *LatestStopTime)
			{
				continue;
			}

			bHasNodeOtherThanDevice |= State.Node.NodeType != EAudioInsightsSignalFlowNodeType::AudioDevice;
			ExistingNodeIds.Add(NodeId);
			ExistingNodes.Add(State.Node);
		}

		if (!bHasNodeOtherThanDevice)
		{
			return {};
		}

		// FindSignalFlow lists nodes by entry type, then entry id, which is node id order
		ExistingNodes.Sort([](const FAudioInsightsSignalFlowNode& InA, const FAudioInsightsSignalFlowNode& InB)
		{
			return InA.NodeId < InB.NodeId;
		});

		TArray<FAudioInsightsSignalFlowConnection> ExistingConnections;
		for (const auto& [Key, SendLevel] : Connections)
		{
			const int64 FromNodeId = Key.Get<0>();
			const int64 ToNodeId = Key.Get<1>();

			if (ExistingNodeIds.Contains(FromNodeId) && ExistingNodeIds.Contains(ToNodeId))
			{
				ExistingConnections.Add(FAudioInsightsSignalFlowConnection{
					.FromNodeId     = FromNodeId,
					.ToNodeId       = ToNodeId,
					.ConnectionType = Key.Get<2>(),
					.bHasSendLevel  = SendLevel.IsSet(),
					.SendLevel      = SendLevel.Get(0.0f) });
			}
		}

		return SelectSignalFlow(InFilter, ExistingNodes, ExistingConnections);
	}
} // namespace UE::Audio::Insights::Queries
