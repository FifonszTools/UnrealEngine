// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/NumericLimits.h"
#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"
#include "Queries/AudioInsightsQueryTypes.h"
#include "Queries/AudioInsightsSignalFlowQueryUtils.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::Audio::Insights::SignalFlowQueryTestsPrivate
{
	using namespace UE::Audio::Insights::Queries;

	const FString MusicSourcePath = TEXT("/Game/Audio/SW_Music.SW_Music");
	const FString MusicSubmixPath = TEXT("/Game/Audio/SM_Music.SM_Music");
	const FString MainSubmixPath  = TEXT("/Engine/EngineSounds/Submixes/MasterSubmixDefault.MasterSubmixDefault");

	// The owner object and its sound source share entry id 1, as active sound and wave instance play orders can.
	const int64 OwnerNodeId       = MakeSignalFlowNodeId(EAudioInsightsSignalFlowNodeType::OwnerObject, 1);
	const int64 SourceNodeId      = MakeSignalFlowNodeId(EAudioInsightsSignalFlowNodeType::SoundSource, 1);
	const int64 MusicSubmixNodeId = MakeSignalFlowNodeId(EAudioInsightsSignalFlowNodeType::Submix, 100);
	const int64 MainSubmixNodeId  = MakeSignalFlowNodeId(EAudioInsightsSignalFlowNodeType::Submix, 200);
	const int64 BusNodeId         = MakeSignalFlowNodeId(EAudioInsightsSignalFlowNodeType::AudioBus, 5);
	const int64 DeviceNodeId      = MakeSignalFlowNodeId(EAudioInsightsSignalFlowNodeType::AudioDevice, 0);

	FAudioInsightsSignalFlowNode MakeNode(const EAudioInsightsSignalFlowNodeType InNodeType, const uint32 InEntryId, const FString& InAssetPath, const FString& InDisplayName)
	{
		return FAudioInsightsSignalFlowNode{
			.NodeId      = MakeSignalFlowNodeId(InNodeType, InEntryId),
			.EntryId     = static_cast<int64>(InEntryId),
			.DeviceId    = 0,
			.NodeType    = InNodeType,
			.AssetPath   = InAssetPath,
			.DisplayName = InDisplayName };
	}

	// Owner -> source -> music submix -> main submix -> device, and the music submix also sends into a code-generated bus.
	const TArray<FAudioInsightsSignalFlowNode> Nodes =
	{
		MakeNode(EAudioInsightsSignalFlowNodeType::OwnerObject,   1, FString(),       TEXT("BP_Radio_C_1")),
		MakeNode(EAudioInsightsSignalFlowNodeType::SoundSource,   1, MusicSourcePath, TEXT("SW_Music")),
		MakeNode(EAudioInsightsSignalFlowNodeType::AudioBus,      5, FString(),       TEXT("MusicSidechainBus")),
		MakeNode(EAudioInsightsSignalFlowNodeType::Submix,      100, MusicSubmixPath, TEXT("SM_Music")),
		MakeNode(EAudioInsightsSignalFlowNodeType::Submix,      200, MainSubmixPath,  TEXT("MasterSubmixDefault")),
		MakeNode(EAudioInsightsSignalFlowNodeType::AudioDevice,   0, FString(),       TEXT("Audio Device 0")),
	};

	const TArray<FAudioInsightsSignalFlowConnection> Connections =
	{
		{ .FromNodeId = OwnerNodeId,       .ToNodeId = SourceNodeId },
		{ .FromNodeId = SourceNodeId,      .ToNodeId = MusicSubmixNodeId, .bHasSendLevel = true, .SendLevel = 0.5f },
		{ .FromNodeId = MusicSubmixNodeId, .ToNodeId = BusNodeId,         .ConnectionType = EAudioInsightsSignalFlowConnectionType::SubmixToBus },
		{ .FromNodeId = MusicSubmixNodeId, .ToNodeId = MainSubmixNodeId,  .bHasSendLevel = true, .SendLevel = 1.0f },
		{ .FromNodeId = MainSubmixNodeId,  .ToNodeId = DeviceNodeId },
	};

	TArray<int64> GetNodeIds(const FAudioInsightsSignalFlowGraph& InGraph)
	{
		TArray<int64> NodeIds;
		
		for (const FAudioInsightsSignalFlowNode& Node : InGraph.Nodes)
		{
			NodeIds.Add(Node.NodeId);
		}

		return NodeIds;
	}
} // namespace UE::Audio::Insights::SignalFlowQueryTestsPrivate


BEGIN_DEFINE_SPEC(FAudioInsightsSignalFlowQuerySpec, "Audio.Insights.Queries.SignalFlow", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
END_DEFINE_SPEC(FAudioInsightsSignalFlowQuerySpec)

void FAudioInsightsSignalFlowQuerySpec::Define()
{
	using namespace UE::Audio::Insights::Queries;
	using namespace UE::Audio::Insights::SignalFlowQueryTestsPrivate;

	It("gives nodes of different types that share an entry id different node ids", [this]()
	{
		TestNotEqual(TEXT("owner and source"), OwnerNodeId, SourceNodeId);
		TestEqual(TEXT("type kept with the largest entry id"), MakeSignalFlowNodeId(EAudioInsightsSignalFlowNodeType::Submix, MAX_uint32) >> 32, static_cast<int64>(EAudioInsightsSignalFlowNodeType::Submix));
	});

	Describe("MatchesSignalFlowFilter", [this]()
	{
		It("matches everything with an empty filter", [this]()
		{
			for (const FAudioInsightsSignalFlowNode& Node : Nodes)
			{
				TestTrue(*Node.DisplayName, MatchesSignalFlowFilter(FAudioInsightsSignalFlowFilter(), Node));
			}
		});

		It("matches listed node types and entry ids", [this]()
		{
			FAudioInsightsSignalFlowFilter Filter;
			Filter.EntryIds = { 1 };
			
			TestTrue(TEXT("owner by id"), MatchesSignalFlowFilter(Filter, Nodes[0]));
			TestTrue(TEXT("source by id"), MatchesSignalFlowFilter(Filter, Nodes[1]));

			Filter.NodeTypes = { EAudioInsightsSignalFlowNodeType::SoundSource };
			
			TestFalse(TEXT("owner excluded by type"), MatchesSignalFlowFilter(Filter, Nodes[0]));
			TestTrue(TEXT("source by id and type"), MatchesSignalFlowFilter(Filter, Nodes[1]));
		});

		It("never matches nodes without an asset path by asset path", [this]()
		{
			FAudioInsightsSignalFlowFilter Filter;
			Filter.AssetPaths = { MusicSubmixPath };
			
			TestTrue(TEXT("submix"), MatchesSignalFlowFilter(Filter, Nodes[3]));
			TestFalse(TEXT("owner"), MatchesSignalFlowFilter(Filter, Nodes[0]));
			TestFalse(TEXT("code-generated bus"), MatchesSignalFlowFilter(Filter, Nodes[2]));
		});
	});

	Describe("SelectSignalFlow", [this]()
	{
		It("returns the whole graph for an empty filter", [this]()
		{
			const FAudioInsightsSignalFlowGraph Graph = SelectSignalFlow(FAudioInsightsSignalFlowFilter(), Nodes, Connections);
			
			TestEqual(TEXT("nodes"), Graph.Nodes.Num(), Nodes.Num());
			TestEqual(TEXT("connections"), Graph.Connections.Num(), Connections.Num());
		});

		It("adds the direct inputs and outputs of matched nodes, keeping node order", [this]()
		{
			FAudioInsightsSignalFlowFilter Filter;
			Filter.AssetPaths = { MusicSubmixPath };

			const FAudioInsightsSignalFlowGraph Graph = SelectSignalFlow(Filter, Nodes, Connections);
			
			TestEqual(TEXT("nodes"), GetNodeIds(Graph), TArray<int64>{ SourceNodeId, BusNodeId, MusicSubmixNodeId, MainSubmixNodeId });
			
			if (TestEqual(TEXT("connections"), Graph.Connections.Num(), 3))
			{
				TestEqual(TEXT("input"), Graph.Connections[0].FromNodeId, SourceNodeId);
				
				TestTrue(TEXT("input send level"), Graph.Connections[0].bHasSendLevel);
				
				TestEqual(TEXT("input send level value"), Graph.Connections[0].SendLevel, 0.5f);
				TestEqual(TEXT("bus output type"), Graph.Connections[1].ConnectionType, EAudioInsightsSignalFlowConnectionType::SubmixToBus);
				TestEqual(TEXT("parent output"), Graph.Connections[2].ToNodeId, MainSubmixNodeId);
			}
		});

		It("stops at the direct neighbors of matched nodes", [this]()
		{
			FAudioInsightsSignalFlowFilter Filter;
			Filter.EntryIds = { 1 };

			const FAudioInsightsSignalFlowGraph Graph = SelectSignalFlow(Filter, Nodes, Connections);
			
			TestEqual(TEXT("nodes"), GetNodeIds(Graph), TArray<int64>{ OwnerNodeId, SourceNodeId, MusicSubmixNodeId });
			TestEqual(TEXT("connections"), Graph.Connections.Num(), 2);
		});

		It("returns an empty graph when nothing matches", [this]()
		{
			FAudioInsightsSignalFlowFilter Filter;
			Filter.NameContains = TEXT("Reverb");

			const FAudioInsightsSignalFlowGraph Graph = SelectSignalFlow(Filter, Nodes, Connections);
			
			TestTrue(TEXT("no nodes"), Graph.Nodes.IsEmpty());
			TestTrue(TEXT("no connections"), Graph.Connections.IsEmpty());
		});
	});

	Describe("MakeSignalFlowNode", [this]()
	{
		It("names a node with an object path after its asset", [this]()
		{
			const FAudioInsightsSignalFlowNode Node = MakeSignalFlowNode(0, EAudioInsightsSignalFlowNodeType::Submix, 100, MusicSubmixPath);

			TestEqual(TEXT("node id"), Node.NodeId, MusicSubmixNodeId);
			TestEqual(TEXT("entry id"), Node.EntryId, int64(100));
			TestEqual(TEXT("asset path"), Node.AssetPath, MusicSubmixPath);
			TestEqual(TEXT("display name"), Node.DisplayName, FString(TEXT("SM_Music")));
		});

		It("uses any other name as is", [this]()
		{
			const FAudioInsightsSignalFlowNode Node = MakeSignalFlowNode(0, EAudioInsightsSignalFlowNodeType::OwnerObject, 1, TEXT("BP_Radio_C_1"));

			TestTrue(TEXT("no asset path"), Node.AssetPath.IsEmpty());
			TestEqual(TEXT("display name"), Node.DisplayName, FString(TEXT("BP_Radio_C_1")));
		});
	});

	Describe("FSignalFlowGraphBuilder", [this]()
	{
		It("keeps a node seen alive at or after its latest stop, whatever the call order", [this]()
		{
			FSignalFlowGraphBuilder Builder(0);
			Builder.StopNode(EAudioInsightsSignalFlowNodeType::AudioBus, 5, 1.0);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::AudioBus, 5, TEXT("MusicSidechainBus"), 1.5);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::AudioDevice, 0, TEXT("Audio Device 0"), 2.0);

			TestEqual(TEXT("nodes"), GetNodeIds(Builder.Build(FAudioInsightsSignalFlowFilter())), TArray<int64>{ BusNodeId, DeviceNodeId });
		});

		It("drops a node stopped after it was last seen alive, whatever the call order", [this]()
		{
			FSignalFlowGraphBuilder Builder(0);
			Builder.StopNode(EAudioInsightsSignalFlowNodeType::SoundSource, 1, 1.5);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::SoundSource, 1, MusicSourcePath, 1.0);
			Builder.StopNode(EAudioInsightsSignalFlowNodeType::SoundSource, 1, 0.5);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::Submix, 100, MusicSubmixPath, 1.0);

			TestEqual(TEXT("nodes"), GetNodeIds(Builder.Build(FAudioInsightsSignalFlowFilter())), TArray<int64>{ MusicSubmixNodeId });
		});

		It("returns nodes by type, then entry id, whatever the call order", [this]()
		{
			FSignalFlowGraphBuilder Builder(0);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::AudioDevice, 0, TEXT("Audio Device 0"), 1.0);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::Submix, 200, MainSubmixPath, 1.0);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::Submix, 100, MusicSubmixPath, 1.0);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::SoundSource, 1, MusicSourcePath, 1.0);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::OwnerObject, 1, TEXT("BP_Radio_C_1"), 1.0);

			TestEqual(TEXT("nodes"), GetNodeIds(Builder.Build(FAudioInsightsSignalFlowFilter())), TArray<int64>{ OwnerNodeId, SourceNodeId, MusicSubmixNodeId, MainSubmixNodeId, DeviceNodeId });
		});

		It("keeps the name of the latest alive message", [this]()
		{
			FSignalFlowGraphBuilder Builder(0);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::AudioBus, 5, TEXT("Resolved"), 2.0);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::AudioBus, 5, TEXT("Traced"), 1.0);

			const FAudioInsightsSignalFlowGraph Graph = Builder.Build(FAudioInsightsSignalFlowFilter());
			if (TestEqual(TEXT("nodes"), Graph.Nodes.Num(), 1))
			{
				TestEqual(TEXT("display name"), Graph.Nodes[0].DisplayName, FString(TEXT("Resolved")));
			}
		});

		It("drops connections to nodes that don't exist and merges repeated connections", [this]()
		{
			FSignalFlowGraphBuilder Builder(0);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::Submix, 200, MainSubmixPath, 1.0);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::AudioDevice, 0, TEXT("Audio Device 0"), 1.0);
			Builder.AddConnection(MainSubmixNodeId, DeviceNodeId, EAudioInsightsSignalFlowConnectionType::Output, NullOpt);
			Builder.AddConnection(MainSubmixNodeId, DeviceNodeId, EAudioInsightsSignalFlowConnectionType::Output, 0.75f);
			Builder.AddConnection(MainSubmixNodeId, DeviceNodeId, EAudioInsightsSignalFlowConnectionType::Output, NullOpt);
			Builder.AddConnection(MusicSubmixNodeId, MainSubmixNodeId, EAudioInsightsSignalFlowConnectionType::Output, 1.0f);

			const FAudioInsightsSignalFlowGraph Graph = Builder.Build(FAudioInsightsSignalFlowFilter());
			if (TestEqual(TEXT("connections"), Graph.Connections.Num(), 1))
			{
				TestTrue(TEXT("send level kept"), Graph.Connections[0].bHasSendLevel);
				TestEqual(TEXT("send level value"), Graph.Connections[0].SendLevel, 0.75f);
			}
		});

		It("returns an empty graph when only the device node exists", [this]()
		{
			FSignalFlowGraphBuilder Builder(0);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::AudioDevice, 0, TEXT("Audio Device 0"), 1.0);
			Builder.AddNode(EAudioInsightsSignalFlowNodeType::Submix, 100, MusicSubmixPath, 1.0);
			Builder.StopNode(EAudioInsightsSignalFlowNodeType::Submix, 100, 1.5);

			TestTrue(TEXT("no nodes"), Builder.Build(FAudioInsightsSignalFlowFilter()).Nodes.IsEmpty());
		});

		It("applies the filter like SelectSignalFlow", [this]()
		{
			FSignalFlowGraphBuilder Builder(0);
			for (const FAudioInsightsSignalFlowNode& Node : Nodes)
			{
				Builder.AddNode(Node.NodeType, static_cast<uint32>(Node.EntryId), Node.AssetPath.IsEmpty() ? Node.DisplayName : Node.AssetPath, 1.0);
			}

			for (const FAudioInsightsSignalFlowConnection& Connection : Connections)
			{
				const TOptional<float> SendLevel = Connection.bHasSendLevel ? TOptional<float>(Connection.SendLevel) : TOptional<float>();
				Builder.AddConnection(Connection.FromNodeId, Connection.ToNodeId, Connection.ConnectionType, SendLevel);
			}

			FAudioInsightsSignalFlowFilter Filter;
			Filter.EntryIds = { 1 };

			const FAudioInsightsSignalFlowGraph Graph = Builder.Build(Filter);

			TestEqual(TEXT("nodes"), GetNodeIds(Graph), TArray<int64>{ OwnerNodeId, SourceNodeId, MusicSubmixNodeId });
			TestEqual(TEXT("connections"), Graph.Connections.Num(), 2);
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
