// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TraceServices/Model/ObjectReferenceGraph.h"

#include "Algo/Reverse.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/Function.h"
#include "TraceServices/Model/ObjectProvider.h"

namespace TraceServices
{

FObjectReferenceGraph::FObjectReferenceGraph(const IObjectSnapshot& Snapshot)
{
	NumObjectNodes = Snapshot.GetObjectArrayNum();
	NumPermanentObjects = FMath::Min(Snapshot.GetTracedObjectArrayNumPermanent(), NumObjectNodes);
	const TConstArrayView<FObjectInfo> Objects = Snapshot.GetObjectsArray();
	const TConstArrayView<FObjectReferenceInfo> References = Snapshot.GetReferencesArray();

	NumNodes = NumObjectNodes + Snapshot.GetNumExternalReferencers();

	InGraph.Init(false, NumNodes);
	Roots.Init(false, NumNodes);
	PermanentObjects.Init(false, NumObjectNodes);
	ClusterRoots.Init(InvalidNode, NumObjectNodes);
	SystemBytes.Init(0, NumObjectNodes);
	VideoBytes.Init(0, NumObjectNodes);

	for (uint32 ObjectId = 0; ObjectId < NumObjectNodes; ++ObjectId)
	{
		const FObjectInfo& Object = Objects[ObjectId];
		if (Object.Id != ObjectId)
		{
			continue;
		}
		SystemBytes[ObjectId] = Object.SystemMemoryBytes;
		VideoBytes[ObjectId] = Object.VideoMemoryBytes;
		if (ObjectId < NumPermanentObjects)
		{
			PermanentObjects[ObjectId] = true;
		}
		else
		{
			InGraph[ObjectId] = true;
		}
	}
	// FGCObjects keep what they reference alive for as long as they exist.
	for (uint32 Node = NumObjectNodes; Node < NumNodes; ++Node)
	{
		InGraph[Node] = true;
		Roots[Node] = true;
	}

	for (const FObjectGCInfo& Info : Snapshot.GetGCInfos())
	{
		if (Info.ObjectId >= NumObjectNodes || !InGraph[Info.ObjectId])
		{
			continue;
		}
		if (EnumHasAnyFlags(Info.Flags, EObjectGCInfoFlags::Root) || Info.RefCount != 0)
		{
			Roots[Info.ObjectId] = true;
		}
		if (Info.ClusterRootId < NumObjectNodes && InGraph[Info.ClusterRootId])
		{
			ClusterRoots[Info.ObjectId] = Info.ClusterRootId;
		}
	}
	// A cluster is kept or freed as a unit through its root, so a link to a root that isn't its own cluster root is dropped.
	for (uint32 ObjectId = 0; ObjectId < NumObjectNodes; ++ObjectId)
	{
		const uint32 ClusterRoot = ClusterRoots[ObjectId];
		if (ClusterRoot != InvalidNode && ClusterRoots[ClusterRoot] != ClusterRoot)
		{
			ClusterRoots[ObjectId] = InvalidNode;
		}
	}
	NumRoots = uint32(Roots.CountSetBits());

	ClusterMemberOffsets.Init(0, NumObjectNodes + 1);
	for (uint32 ObjectId = 0; ObjectId < NumObjectNodes; ++ObjectId)
	{
		if (ClusterRoots[ObjectId] != InvalidNode)
		{
			++ClusterMemberOffsets[ClusterRoots[ObjectId] + 1];
		}
	}
	for (uint32 ObjectId = 0; ObjectId < NumObjectNodes; ++ObjectId)
	{
		ClusterMemberOffsets[ObjectId + 1] += ClusterMemberOffsets[ObjectId];
	}
	ClusterMembers.SetNumUninitialized(int32(ClusterMemberOffsets[NumObjectNodes]));
	{
		TArray<uint32> Cursors(ClusterMemberOffsets);
		for (uint32 ObjectId = 0; ObjectId < NumObjectNodes; ++ObjectId)
		{
			if (ClusterRoots[ObjectId] != InvalidNode)
			{
				ClusterMembers[Cursors[ClusterRoots[ObjectId]]++] = ObjectId;
			}
		}
	}

	// Garbage collection treats an object's class and outer as references from the object.
	const auto ToNode = [this](uint32 ReferencerId)
	{
		return (ReferencerId & ObjectExternalReferencerIdBit) != 0 ? NumObjectNodes + (ReferencerId & ~ObjectExternalReferencerIdBit) : ReferencerId;
	};
	const auto ForEachEdge = [this, &References, &Objects, &ToNode](TFunctionRef<void(uint32, uint32, uint16)> Callback)
	{
		for (const FObjectReferenceInfo& Reference : References)
		{
			const uint32 Source = ToNode(Reference.ReferencerId);
			if (Source != Reference.ObjectId && IsInGraph(Source) && Reference.ObjectId < NumObjectNodes && IsInGraph(Reference.ObjectId))
			{
				Callback(Source, Reference.ObjectId, Reference.LabelId);
			}
		}
		for (uint32 ObjectId = NumPermanentObjects; ObjectId < NumObjectNodes; ++ObjectId)
		{
			if (!InGraph[ObjectId])
			{
				continue;
			}
			const FObjectInfo& Object = Objects[ObjectId];
			if (Object.ClassId != ObjectId && Object.ClassId < NumObjectNodes && IsInGraph(Object.ClassId))
			{
				Callback(ObjectId, Object.ClassId, ClassLabel);
			}
			if (Object.OuterId != ObjectId && Object.OuterId < NumObjectNodes && IsInGraph(Object.OuterId))
			{
				Callback(ObjectId, Object.OuterId, OuterLabel);
			}
		}
	};

	OutOffsets.Init(0, NumNodes + 1);
	InOffsets.Init(0, NumNodes + 1);
	ForEachEdge([this](uint32 Source, uint32 Target, uint16 Label)
		{
			++OutOffsets[Source + 1];
			++InOffsets[Target + 1];
		});
	for (uint32 Node = 0; Node < NumNodes; ++Node)
	{
		OutOffsets[Node + 1] += OutOffsets[Node];
		InOffsets[Node + 1] += InOffsets[Node];
	}
	OutTargets.SetNumUninitialized(OutOffsets[NumNodes]);
	OutLabels.SetNumUninitialized(OutOffsets[NumNodes]);
	InSources.SetNumUninitialized(InOffsets[NumNodes]);
	InLabels.SetNumUninitialized(InOffsets[NumNodes]);
	{
		TArray<int32> OutCursors(OutOffsets);
		TArray<int32> InCursors(InOffsets);
		ForEachEdge([this, &OutCursors, &InCursors](uint32 Source, uint32 Target, uint16 Label)
			{
				const int32 OutIndex = OutCursors[Source]++;
				OutTargets[OutIndex] = Target;
				OutLabels[OutIndex] = Label;
				const int32 InIndex = InCursors[Target]++;
				InSources[InIndex] = Source;
				InLabels[InIndex] = Label;
			});
	}

	BuildRootTree();
}

void FObjectReferenceGraph::BuildRootTree()
{
	// A root is its own parent; nodes the search doesn't reach keep InvalidNode.
	RootTreeParents.Init(InvalidNode, NumNodes);
	RootTreeLabels.Init(0, NumNodes);
	TArray<uint32> Queue;
	Queue.Reserve(NumNodes);
	TBitArray<> ExpandedClusters(false, int32(NumObjectNodes));

	const auto Visit = [this, &Queue](uint32 Node, uint32 Parent, uint16 Label)
	{
		if (RootTreeParents[Node] == InvalidNode)
		{
			RootTreeParents[Node] = Parent;
			RootTreeLabels[Node] = Label;
			Queue.Add(Node);
		}
	};

	for (TConstSetBitIterator<> It(Roots); It; ++It)
	{
		const uint32 Root = uint32(It.GetIndex());
		Visit(Root, Root, 0);
	}
	for (int32 Head = 0; Head < Queue.Num(); ++Head)
	{
		const uint32 Node = Queue[Head];
		const uint32 ClusterRoot = GetClusterRoot(Node);
		if (ClusterRoot != InvalidNode && !ExpandedClusters[ClusterRoot])
		{
			ExpandedClusters[ClusterRoot] = true;
			Visit(ClusterRoot, Node, ClusterLabel);
			for (uint32 Member : GetClusterMembers(ClusterRoot))
			{
				Visit(Member, ClusterRoot, ClusterLabel);
			}
		}
		for (int32 EdgeIndex = OutOffsets[Node]; EdgeIndex < OutOffsets[Node + 1]; ++EdgeIndex)
		{
			Visit(OutTargets[EdgeIndex], Node, OutLabels[EdgeIndex]);
		}
	}
}

uint32 FObjectReferenceGraph::GetExternalReferencerId(uint32 NodeId) const
{
	return IsExternalReferencerNode(NodeId) ? (ObjectExternalReferencerIdBit | (NodeId - NumObjectNodes)) : InvalidNode;
}

uint32 FObjectReferenceGraph::GetRepresentative(uint32 NodeId) const
{
	return (NodeId < NumObjectNodes && ClusterRoots[NodeId] != InvalidNode) ? ClusterRoots[NodeId] : NodeId;
}

TConstArrayView<uint32> FObjectReferenceGraph::GetClusterMembers(uint32 ClusterRootNode) const
{
	if (ClusterRootNode >= NumObjectNodes)
	{
		return {};
	}
	const uint32 Begin = ClusterMemberOffsets[ClusterRootNode];
	return MakeArrayView(ClusterMembers.GetData() + Begin, int32(ClusterMemberOffsets[ClusterRootNode + 1] - Begin));
}

void FObjectReferenceGraph::Reach(uint32 NodeId, TBitArray<>& Reached, TArray<uint32>& Queue, const TBitArray<>* ExcludedNodes) const
{
	if (Reached[NodeId] || (ExcludedNodes && (*ExcludedNodes)[NodeId]))
	{
		return;
	}
	Reached[NodeId] = true;
	Queue.Add(NodeId);

	const uint32 ClusterRoot = GetClusterRoot(NodeId);
	if (ClusterRoot == InvalidNode || (ExcludedNodes && (*ExcludedNodes)[ClusterRoot]))
	{
		return;
	}
	if (!Reached[ClusterRoot])
	{
		Reached[ClusterRoot] = true;
		Queue.Add(ClusterRoot);
	}
	for (uint32 Member : GetClusterMembers(ClusterRoot))
	{
		if (!Reached[Member] && !(ExcludedNodes && (*ExcludedNodes)[Member]))
		{
			Reached[Member] = true;
			Queue.Add(Member);
		}
	}
}

void FObjectReferenceGraph::ComputeReachable(TBitArray<>& OutReachable, const TBitArray<>* ExcludedNodes) const
{
	check(!ExcludedNodes || uint32(ExcludedNodes->Num()) >= NumNodes);

	OutReachable.Init(false, NumNodes);
	TArray<uint32> Queue;
	Queue.Reserve(NumNodes);
	for (TConstSetBitIterator<> It(Roots); It; ++It)
	{
		Reach(uint32(It.GetIndex()), OutReachable, Queue, ExcludedNodes);
	}
	for (int32 Head = 0; Head < Queue.Num(); ++Head)
	{
		const uint32 Node = Queue[Head];
		for (int32 EdgeIndex = OutOffsets[Node]; EdgeIndex < OutOffsets[Node + 1]; ++EdgeIndex)
		{
			Reach(OutTargets[EdgeIndex], OutReachable, Queue, ExcludedNodes);
		}
	}

	for (TConstSetBitIterator<> It(PermanentObjects); It; ++It)
	{
		OutReachable[It.GetIndex()] = true;
	}
}

bool FObjectReferenceGraph::FindRootChain(uint32 NodeId, TArray<FLink>& OutChain) const
{
	OutChain.Reset();
	if (!IsInGraph(NodeId) || RootTreeParents[NodeId] == InvalidNode)
	{
		return false;
	}

	for (uint32 Node = NodeId; ; Node = RootTreeParents[Node])
	{
		OutChain.Add(FLink{ Node, 0 });
		if (RootTreeParents[Node] == Node)
		{
			break;
		}
	}
	Algo::Reverse(OutChain);
	for (int32 Index = 0; Index + 1 < OutChain.Num(); ++Index)
	{
		OutChain[Index].LabelId = RootTreeLabels[OutChain[Index + 1].NodeId];
	}
	return true;
}

void FObjectReferenceGraph::GetReferencers(uint32 NodeId, TArray<FLink>& OutReferencers) const
{
	OutReferencers.Reset();
	if (NodeId >= NumNodes)
	{
		return;
	}
	for (int32 EdgeIndex = InOffsets[NodeId]; EdgeIndex < InOffsets[NodeId + 1]; ++EdgeIndex)
	{
		OutReferencers.Add(FLink{ InSources[EdgeIndex], InLabels[EdgeIndex] });
	}
}

void FObjectReferenceGraph::GetReferences(uint32 NodeId, TArray<FLink>& OutReferences) const
{
	OutReferences.Reset();
	if (NodeId >= NumNodes)
	{
		return;
	}
	for (int32 EdgeIndex = OutOffsets[NodeId]; EdgeIndex < OutOffsets[NodeId + 1]; ++EdgeIndex)
	{
		OutReferences.Add(FLink{ OutTargets[EdgeIndex], OutLabels[EdgeIndex] });
	}
}

void FObjectReferenceGraph::ComputeRetainedSizes(TArray<uint64>& OutSystemBytes, TArray<uint64>& OutVideoBytes, TArray<uint32>* OutImmediateDominators) const
{
	// Lengauer-Tarjan on the graph of cluster representatives, from a super root that references every root.
	constexpr uint32 None = InvalidNode;
	const uint32 SuperRoot = NumNodes;
	const uint32 NumSlots = NumNodes + 1;

	TArray<uint32> RootRepresentatives;
	TBitArray<> IsRootRepresentative(false, NumSlots);
	for (TConstSetBitIterator<> It(Roots); It; ++It)
	{
		const uint32 Representative = GetRepresentative(uint32(It.GetIndex()));
		if (!IsRootRepresentative[Representative])
		{
			IsRootRepresentative[Representative] = true;
			RootRepresentatives.Add(Representative);
		}
	}

	const auto GetMembers = [this](const uint32& Representative)
	{
		return (Representative < NumObjectNodes && ClusterRoots[Representative] == Representative)
			? GetClusterMembers(Representative)
			: MakeArrayView(&Representative, 1);
	};

	TArray<uint32> Dfnum;
	Dfnum.Init(None, NumSlots);
	TArray<uint32> Vertex;
	Vertex.Reserve(NumSlots);
	TArray<uint32> Parent;
	Parent.Init(None, NumSlots);

	struct FFrame
	{
		uint32 Node;
		int32 MemberIndex;
		int32 EdgeIndex;
	};
	TArray<FFrame> Stack;
	Dfnum[SuperRoot] = 0;
	Vertex.Add(SuperRoot);
	Stack.Add(FFrame{ SuperRoot, 0, 0 });
	while (!Stack.IsEmpty())
	{
		uint32 Next = None;
		{
			FFrame& Frame = Stack.Last();
			if (Frame.Node == SuperRoot)
			{
				while (Frame.MemberIndex < RootRepresentatives.Num() && Next == None)
				{
					const uint32 Candidate = RootRepresentatives[Frame.MemberIndex++];
					if (Dfnum[Candidate] == None)
					{
						Next = Candidate;
					}
				}
			}
			else
			{
				const uint32 FrameNode = Frame.Node;
				const TConstArrayView<uint32> Members = GetMembers(FrameNode);
				while (Frame.MemberIndex < Members.Num() && Next == None)
				{
					const uint32 Member = Members[Frame.MemberIndex];
					Frame.EdgeIndex = FMath::Max(Frame.EdgeIndex, OutOffsets[Member]);
					while (Frame.EdgeIndex < OutOffsets[Member + 1] && Next == None)
					{
						const uint32 Candidate = GetRepresentative(OutTargets[Frame.EdgeIndex++]);
						if (Dfnum[Candidate] == None)
						{
							Next = Candidate;
						}
					}
					if (Next == None)
					{
						++Frame.MemberIndex;
						Frame.EdgeIndex = 0;
					}
				}
			}
		}
		if (Next == None)
		{
			Stack.Pop(EAllowShrinking::No);
			continue;
		}
		Parent[Next] = Stack.Last().Node;
		Dfnum[Next] = uint32(Vertex.Num());
		Vertex.Add(Next);
		Stack.Add(FFrame{ Next, 0, 0 });
	}

	const int32 NumVisited = Vertex.Num();
	TArray<uint32> Semi(Dfnum);
	TArray<uint32> Ancestor;
	Ancestor.Init(None, NumSlots);
	TArray<uint32> Label;
	Label.SetNumUninitialized(NumSlots);
	for (uint32 Node = 0; Node < NumSlots; ++Node)
	{
		Label[Node] = Node;
	}
	TArray<uint32> Idom;
	Idom.Init(None, NumSlots);
	TArray<uint32> BucketHead;
	BucketHead.Init(None, NumSlots);
	TArray<uint32> BucketNext;
	BucketNext.Init(None, NumSlots);
	TArray<uint32> CompressPath;

	const auto Eval = [&Ancestor, &Label, &Semi, &CompressPath](uint32 Node)
	{
		if (Ancestor[Node] == None)
		{
			return Node;
		}
		CompressPath.Reset();
		uint32 Current = Node;
		while (Ancestor[Ancestor[Current]] != None)
		{
			CompressPath.Add(Current);
			Current = Ancestor[Current];
		}
		while (!CompressPath.IsEmpty())
		{
			const uint32 PathNode = CompressPath.Pop(EAllowShrinking::No);
			const uint32 PathAncestor = Ancestor[PathNode];
			if (Semi[Label[PathAncestor]] < Semi[Label[PathNode]])
			{
				Label[PathNode] = Label[PathAncestor];
			}
			Ancestor[PathNode] = Ancestor[PathAncestor];
		}
		return Label[Node];
	};

	for (int32 Index = NumVisited - 1; Index >= 1; --Index)
	{
		const uint32 Node = Vertex[Index];
		if (IsRootRepresentative[Node])
		{
			Semi[Node] = 0;
		}
		for (uint32 Member : GetMembers(Node))
		{
			for (int32 EdgeIndex = InOffsets[Member]; EdgeIndex < InOffsets[Member + 1]; ++EdgeIndex)
			{
				const uint32 Predecessor = GetRepresentative(InSources[EdgeIndex]);
				if (Predecessor == Node || Dfnum[Predecessor] == None)
				{
					continue;
				}
				const uint32 Evaluated = Eval(Predecessor);
				if (Semi[Evaluated] < Semi[Node])
				{
					Semi[Node] = Semi[Evaluated];
				}
			}
		}

		const uint32 SemiVertex = Vertex[Semi[Node]];
		BucketNext[Node] = BucketHead[SemiVertex];
		BucketHead[SemiVertex] = Node;

		const uint32 NodeParent = Parent[Node];
		Ancestor[Node] = NodeParent;
		for (uint32 Bucketed = BucketHead[NodeParent]; Bucketed != None; Bucketed = BucketNext[Bucketed])
		{
			const uint32 Evaluated = Eval(Bucketed);
			Idom[Bucketed] = Semi[Evaluated] < Semi[Bucketed] ? Evaluated : NodeParent;
		}
		BucketHead[NodeParent] = None;
	}
	for (int32 Index = 1; Index < NumVisited; ++Index)
	{
		const uint32 Node = Vertex[Index];
		if (Idom[Node] != Vertex[Semi[Node]])
		{
			Idom[Node] = Idom[Idom[Node]];
		}
	}

	TArray<uint64> RetainedSystem;
	RetainedSystem.Init(0, NumSlots);
	TArray<uint64> RetainedVideo;
	RetainedVideo.Init(0, NumSlots);
	for (int32 Index = 1; Index < NumVisited; ++Index)
	{
		const uint32 Node = Vertex[Index];
		for (uint32 Member : GetMembers(Node))
		{
			if (Member < NumObjectNodes)
			{
				RetainedSystem[Node] += SystemBytes[Member];
				RetainedVideo[Node] += VideoBytes[Member];
			}
		}
	}
	for (int32 Index = NumVisited - 1; Index >= 1; --Index)
	{
		const uint32 Node = Vertex[Index];
		RetainedSystem[Idom[Node]] += RetainedSystem[Node];
		RetainedVideo[Idom[Node]] += RetainedVideo[Node];
	}

	RetainedSystem.SetNum(NumNodes);
	RetainedVideo.SetNum(NumNodes);
	OutSystemBytes = MoveTemp(RetainedSystem);
	OutVideoBytes = MoveTemp(RetainedVideo);
	if (OutImmediateDominators)
	{
		OutImmediateDominators->Init(None, NumNodes);
		for (int32 Index = 1; Index < NumVisited; ++Index)
		{
			const uint32 Node = Vertex[Index];
			(*OutImmediateDominators)[Node] = Idom[Node] == SuperRoot ? None : Idom[Node];
		}
	}
}

} // namespace TraceServices
