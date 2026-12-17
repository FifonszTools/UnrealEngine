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
	FExecutingQuery(const FQueryRequest& InRequest, IQuerySession& Session, const FQueryRegistration& InRegistration, FFiberPool& FiberPool)
		: Request(InRequest)
		, Registration(InRegistration)
		, Context(Session, InRequest.Identity, InRegistration)
		, Fiber(FiberPool, [this]() { Run(); })
	{
	}

	void Run()
	{
		Registration.Invoke(Registration.Function, Context, MakeHandleIdentity(Request.Identity, 0), MakeMemoryView(Request.Arguments));
	}

	const FQueryRequest& Request;

	const FQueryRegistration& Registration;

	FQueryContext Context;

	FFiber Fiber;

	// The one after it in the list it is in
	FExecutingQuery* Next = nullptr;
};

FQueryExecutor::FQueryExecutor(IQuerySession& InSession)
	: Session(InSession)
{
}

FQueryExecutor::~FQueryExecutor() = default;

void FQueryExecutor::Start(const FQueryRequest& Request, const FQueryRegistration& Registration)
{
	check(!Executions.Contains(Request.Identity));

	const TUniquePtr<FExecutingQuery>& Executing = Executions.Add(Request.Identity, MakeUnique<FExecutingQuery>(Request, Session, Registration, FiberPool));
	QueryTrace::Start(QueryTrace::GetExecutionId(Request.Identity), Registration.Name);
	Ready.Add(*Executing);
}

FQueryHash FQueryExecutor::ResolveForwards(const FQueryHash& Identity) const
{
	FQueryHash ResolvedHandleIdentity = Identity;
	for (FQueryHash ForwardedTo = Session.GetDataItemForward(ResolvedHandleIdentity); !ForwardedTo.IsZero(); ForwardedTo = Session.GetDataItemForward(ResolvedHandleIdentity))
	{
		ResolvedHandleIdentity = ForwardedTo;
	}
	return ResolvedHandleIdentity;
}

void FQueryExecutor::NotifyHandleBound(const FQueryHash& Identity)
{
	TQueryList<FExecutingQuery> Woken;
	if (!Waiting.RemoveAndCopyValue(Identity, Woken))
	{
		return;
	}

	const FQueryHash ResolvedHandleIdentity = ResolveForwards(Identity);
	if (Session.GetDataItemState(ResolvedHandleIdentity) != EDataItemState::Finalized)
	{
		// Forwarded to a handle that is pending. Whoever asked for the handle asked for that one too, see IQuerySession::ForwardDataItem.
		Waiting.FindOrAdd(ResolvedHandleIdentity).Append(MoveTemp(Woken));
		return;
	}

	for (const FExecutingQuery* Executing = Woken.Head; Executing != nullptr; Executing = Executing->Next)
	{
		QueryTrace::Wake(QueryTrace::GetExecutionId(Executing->Request.Identity));
		--NumWaiting;
	}
	Ready.Append(MoveTemp(Woken));
}

FQueryRunOutcome FQueryExecutor::RunNextQuery()
{
	FExecutingQuery& Executing = Ready.RemoveFirst();
	FQueryContext& Context = Executing.Context;

	FQueryRunOutcome Outcome;
	Outcome.QueryIdentity = Executing.Request.Identity;

	Context.WaitingOnIdentity = FQueryHash();

	const uint64 TraceId = QueryTrace::GetExecutionId(Outcome.QueryIdentity);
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
		Executions.Remove(Outcome.QueryIdentity);
		return Outcome;
	}

	QueryTrace::Suspend(TraceId);

	checkf(!Context.WaitingOnIdentity.IsZero(), TEXT("A query suspended without a handle to wait on."));

	const FQueryHash ResolvedHandleIdentity = ResolveForwards(Context.WaitingOnIdentity);
	if (Session.GetDataItemState(ResolvedHandleIdentity) == EDataItemState::Finalized)
	{
		QueryTrace::Wake(TraceId);
		Ready.Add(Executing);
		return Outcome;
	}

	checkf(Session.GetDataItemProducingQuery(ResolvedHandleIdentity) != Outcome.QueryIdentity, TEXT("A query read handle %ls, which is forwarded to one it produces and has not finalized."), *LexToString(ResolvedHandleIdentity));

	// Nothing else may have demanded the handle.
	Session.DemandDataItem(ResolvedHandleIdentity);

	Waiting.FindOrAdd(ResolvedHandleIdentity).Add(Executing);
	++NumWaiting;
	return Outcome;
}
