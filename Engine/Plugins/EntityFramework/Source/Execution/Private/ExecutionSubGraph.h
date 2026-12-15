// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/BitArray.h"
#include "Containers/ContainerAllocationPolicies.h"

struct FUpdateNodeBase;

//----------------------------------------------------------------------//
// FExecutionSubGraph
//----------------------------------------------------------------------//

// Private to the Execution module; public code only ever sees the forward
// declaration in ExecutionManager.h.
struct FExecutionSubGraph
{
	TArray<FUpdateNodeBase*>			UpdateNodeList; /*Sorted in dependencies*/
	TArray<FUpdateNodeBase*>			Nodes; /*Indexed by SubGraphIndex (unordered)*/
	//@todo-ec: use a different index/count for signalable nodes? would keep this array size down, but causes more space to be used in nodes....
	// Sized whenever the graph is clean and non-staging: rebuilds and inserts keep it in step
	// with Nodes. Only transiently empty on graphs already marked dirty; rebuild paths guard on
	// its size.
	TBitArray<>							SignaledNode;
	// Set for the nodes a run skips unless they are signaled: the signalable nodes other than continuations.
	// Clear for the nodes every run visits: continuations, which stop the run, and the nodes that are not signalable,
	// which run unsignaled.
	// Clear is the safe default: a node the run visits needlessly is rejected by its own signal check.
	// Sized and keyed like SignaledNode, kept by RecomputeNodeSignalability (see IsSignalGatedNode).
	// A pending-remove node keeps its bit until it leaves the graph.
	TBitArray<>							GatedNode;
	// Run-ordered mask of the nodes scheduled by the run in progress: the ungated and the signaled nodes when
	// the run starts, plus the nodes signaled mid-run ahead of the cursor (see SetNodeSignaled).
	// Null unless RunGraph built it for the run in progress, under OptimizedGraphRun 1 and 2.
	// Under OptimizedGraphRun 2 the full walk checks every node that acts against it.
	TBitArray<TInlineAllocator<256>>*	ScheduledNodeMask = nullptr;
	bool								bNeedReorder = false;
	bool								bIsSignaled = false;
	bool								bIsSignalable = false;
	// The graph is currently running (re-entrancy guard for graph links, see RunLinkedGraph)
	bool								bIsRunning = false;
	// UpdateNodeList not yet materialised; nodes accumulating before connecting to the main graph
	bool								bStaging = false;
	uint32								NumberOfNodes = 0;
	FUpdateNodeBase*					SuspendedNode = nullptr;
	// Count of head nodes (no in-graph RunAfter predecessor) with bSignalable == false. For a
	// clean non-staging graph, bIsSignalable == (NumNonSignalableHeads == 0); see
	// ApplyGraphSignalability. Stale while bStaging or bNeedReorder; recomputed at rebuild.
	int32								NumNonSignalableHeads = 0;
	// Scratch stamp valid only inside a single TryIncrementalInsert call: position of this graph
	// in that call's TouchedSubGraphs (INDEX_NONE outside). Replaces per-call TMap lookups with a
	// pointer deref; TryIncrementalInsert restores it on every exit path.
	int32								TransientIndex = INDEX_NONE;
	// Back-indices for O(1) swap-remove in FExecutionManager's SubGraphs, SignaledGraphs, and
	// NonSignalableGraphs arrays (INDEX_NONE when not present).
	int32								ArrayIndex = INDEX_NONE;
	int32								SignaledGraphIndex = INDEX_NONE;
	int32								NonSignalableGraphIndex = INDEX_NONE;
	// Run-list membership (SignaledGraphs/NonSignalableGraphs) has been established at least
	// once; lets ApplyGraphSignalability skip its list reshuffle when classification is unchanged.
	bool								bListed = false;
};
