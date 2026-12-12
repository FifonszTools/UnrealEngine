// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Session/VerseSession.h"

#include "VerseSimulation.Simulation.gen.h"
#include "Simulation.session.gen.ipp"
#include "Simulation.session_environment.gen.ipp"
#include "VerseSimulationLogging.h"

#include "Async/TransactionallySafeMutex.h"
#include "CoreGlobals.h"

namespace verse {
TNonNullPtr<session> session::Create()
{
	TNonNullPtr<session> Result = NewObject<session>();
	Result->AddToRoot();

	// Commandlets never call SetEnvironment, so creator Verse they run (eg block code during a cook) sees Live.
	if (IsRunningCommandlet())
	{
		Result->Environment = Esession_environment::Live;
		Result->bHasReceivedEnvironment = true;
	}

	return Result;
}

TNonNullPtr<session> Simulation::GetSession()
{
	// `session` calls into the Verse VM to initialize its state, which isn't safe for
	// us to run in the static local initializer in a transaction (because static locals
	// run in a quasi-open state). To get around this we need to explicitly use locks.
	static TObjectPtr<session> Session = nullptr;
	static FTransactionallySafeMutex SessionLock;

	UE::TScopeLock Lock(SessionLock);

	if (UNLIKELY(nullptr == Session))
	{
		Session = session::Create();
	}

	return Session.Get();
}

void session::SetEnvironment(Esession_environment InEnvironment)
{
	TNonNullPtr<session> Session = Simulation::GetSession();
	Session->bHasReceivedEnvironment = true;
	Session->Environment = InEnvironment;
}

Esession_environment session::GetEnvironment() const
{
	if (!bHasReceivedEnvironment)
	{
		UE_LOGF(LogVerseSimulation, Error, "%s Tried to get the current Verse session environment but it has not been set yet.", __FUNCTION__);
	}
	
	return Environment;
}

TOptional<Esession_environment> session::TryGetEnvironment()
{
	const TNonNullPtr<session> Session = Simulation::GetSession();
	if (!Session->bHasReceivedEnvironment)
	{
		return {};
	}

	return Session->Environment;
}

Esession_environment Simulation::operator_U_2eEnvironment_U(TNonNullPtr<session> Session)
{
	return GetSession()->GetEnvironment();
}

}
