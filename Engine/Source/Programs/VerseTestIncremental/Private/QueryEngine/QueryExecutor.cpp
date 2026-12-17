// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/QueryExecutor.h"

#include "QueryEngine/QueryContextImpl.h"
#include "QueryEngine/QueryHandleIdentity.h"
#include "QueryEngine/QueryRegistry.h"
#include "QueryEngine/QueryTrace.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

struct FExecutingQuery
{
	FExecutingQuery(const FExecutionRecord& InRecord, IQuerySession& Session, const FQueryRegistration& InRegistration, FFiberPool& FiberPool)
		: Record(InRecord)
		, Registration(InRegistration)
		, Context(Session, InRecord.Request.Identity, InRegistration)
		, Fiber(FiberPool, [this]() { Run(); })
	{
	}

	void Run()
	{
		const FQueryRequest& Request = Record.Request;
		Registration.Invoke(Registration.Function, Context, MakeHandleIdentity(Request.Identity, 0), MakeMemoryView(Request.Arguments));
	}

	const FExecutionRecord& Record;

	const FQueryRegistration& Registration;

	FQueryContext Context;

	FFiber Fiber;

	// Where it is in FQueryExecutor::Executions
	int32 ExecutionIndex = INDEX_NONE;

	// The one after it in the list it is in
	FExecutingQuery* Next = nullptr;
};

FQueryExecutor::FQueryExecutor(IQuerySession& InSession)
	: Session(InSession)
{
}

FQueryExecutor::~FQueryExecutor() = default;

void FQueryExecutor::Start(const FExecutionRecord& Record, const FQueryRegistration& Registration)
{
	const int32 ExecutionIndex = Executions.Add(MakeUnique<FExecutingQuery>(Record, Session, Registration, FiberPool));
	FExecutingQuery& Executing = *Executions[ExecutionIndex];
	Executing.ExecutionIndex = ExecutionIndex;

	QueryTrace::Start(QueryTrace::GetExecutionId(Record.Request.Identity), Registration.Name);
	Ready.Add(Executing);
}

FHandleIndex FQueryExecutor::ResolveForwards(FHandleIndex Handle) const
{
	FHandleIndex Resolved = Handle;
	for (FHandleIndex ForwardedTo = Session.GetDataItemForward(Resolved); ForwardedTo.IsValid(); ForwardedTo = Session.GetDataItemForward(Resolved))
	{
		Resolved = ForwardedTo;
	}
	return Resolved;
}

void FQueryExecutor::NotifyHandleBound(FHandleIndex Handle)
{
	TQueryList<FExecutingQuery> Woken;
	if (!Waiting.RemoveAndCopyValue(Handle, Woken))
	{
		return;
	}

	const FHandleIndex Resolved = ResolveForwards(Handle);
	if (Session.GetDataItemState(Resolved) != EDataItemState::Finalized)
	{
		// Forwarded to a handle that is pending. Whoever asked for the handle asked for that one too, see IQuerySession::ForwardDataItem.
		Waiting.FindOrAdd(Resolved).Append(MoveTemp(Woken));
		return;
	}

	for (const FExecutingQuery* Executing = Woken.Head; Executing != nullptr; Executing = Executing->Next)
	{
		QueryTrace::Wake(QueryTrace::GetExecutionId(Executing->Record.Request.Identity));
		--NumWaiting;
	}
	Ready.Append(MoveTemp(Woken));
}

FQueryRunOutcome FQueryExecutor::RunNextQuery()
{
	FExecutingQuery& Executing = Ready.RemoveFirst();
	FQueryContext& Context = Executing.Context;

	FQueryRunOutcome Outcome;
	Outcome.Query = Executing.Record.Index;

	Context.WaitingOnHandle = FHandleIndex();

	const uint64 TraceId = QueryTrace::GetExecutionId(Executing.Record.Request.Identity);
	QueryTrace::Resume(TraceId);
	{
		TGuardValue<IQueryContext*> CurrentContextGuard(GCurrentQueryContext, &Context);
		Executing.Fiber.Resume();
	}

	Outcome.bFinished = Executing.Fiber.IsFinished();
	if (Outcome.bFinished)
	{
		QueryTrace::End(TraceId);

		Outcome.CreatedHandles = MoveTemp(Context.CreatedHandles);
		Outcome.OpenedHandles = MoveTemp(Context.OpenedHandles);
		Outcome.OpenedTypes = MoveTemp(Context.OpenedTypes);

		// The last one takes its place
		const int32 ExecutionIndex = Executing.ExecutionIndex;
		Executions.RemoveAtSwap(ExecutionIndex);
		if (ExecutionIndex < Executions.Num())
		{
			Executions[ExecutionIndex]->ExecutionIndex = ExecutionIndex;
		}
		return Outcome;
	}

	QueryTrace::Suspend(TraceId);

	checkf(Context.WaitingOnHandle.IsValid(), TEXT("A query suspended without a handle to wait on."));

	const FHandleIndex Resolved = ResolveForwards(Context.WaitingOnHandle);
	if (Session.GetDataItemState(Resolved) == EDataItemState::Finalized)
	{
		QueryTrace::Wake(TraceId);
		Ready.Add(Executing);
		return Outcome;
	}

	checkf(Session.GetDataItemProducingQuery(Resolved) != Outcome.Query, TEXT("A query read handle %ls, which is forwarded to one it produces and has not finalized."), *LexToString(Session.GetDataItemIdentity(Resolved)));

	// Nothing else may have demanded the handle.
	Session.DemandDataItem(Resolved);

	Waiting.FindOrAdd(Resolved).Add(Executing);
	++NumWaiting;
	return Outcome;
}
