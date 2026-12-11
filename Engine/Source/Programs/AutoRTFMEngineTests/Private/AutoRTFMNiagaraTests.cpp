// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/TestHarnessAdapter.h"

#if WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS

#include "AutoRTFM.h"
#include "AutoRTFM/Testing.h"
#include "NiagaraComponent.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

// Verse spawns actors whose Niagara components are post-loaded inside its closed transaction, so PostLoad must not touch a plain lock in closed code.
// Not tagged SupportsAutoRTFM: the explicit abort below would cascade out of the transaction that mode wraps the body in.
TEST_CASE_NAMED(FAutoRTFMNiagaraComponentPostLoadTests, "AutoRTFM.Niagara.ComponentPostLoad", "[EngineFilter][ClientContext][ServerContext][CommandletContext][ProgramContext]")
{
	UNiagaraComponent* Component = NewObject<UNiagaraComponent>(GetTransientPackage(), NAME_None, RF_Transient);

	bool bCommitted = false;
	AutoRTFM::Testing::Commit([Component, &bCommitted]
	{
		Component->PostLoad();
		bCommitted = true;
	});
	CHECK(bCommitted);

	// Set in the open, as the abort rolls back whatever the transaction wrote.
	bool bReachedAbort = false;
	AutoRTFM::Testing::Abort([Component, &bReachedAbort]
	{
		Component->PostLoad();
		UE_AUTORTFM_OPEN{ bReachedAbort = true; };
		AutoRTFM::AbortTransaction();
	});
	CHECK(bReachedAbort);

	// PostLoad releases its lock when it returns, on either path, or this would wait forever.
	Component->PostLoad();
}

#endif // WITH_EDITOR && WITH_DEV_AUTOMATION_TESTS
