// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Chaos/ParticleHandle.h"
#include "Chaos/SimCallbackObject.h"
#include "ChaosTestHarness.h"
#include "HAL/IConsoleManager.h"
#include "PBDRigidsSolver.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "RewindData.h"

/** Helpers shared by the resim tests. */
namespace ChaosResimTestUtils
{
	/** Sets console variables for one test and restores them, so a failing test cannot leak them. Sets by code, because a console variable
	  * that still has its constructor value refuses SetWithCurrentPriority (FCVarScopeGuard). */
	struct FScopedConsoleVariables
	{
		TArray<TPair<IConsoleVariable*, FString>> Saved;

		void Set(const TCHAR* Name, const TCHAR* Value)
		{
			IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
			REQUIRE((CVar) != (nullptr));
			Saved.Emplace(CVar, CVar->GetString());
			CVar->Set(Value, ECVF_SetByCode);
		}

		~FScopedConsoleVariables()
		{
			for (const TPair<IConsoleVariable*, FString>& Entry : Saved)
			{
				Entry.Key->Set(*Entry.Value, ECVF_SetByCode);
			}
		}
	};

	/** Requests one resim from RequestedFrame on the next rewind check and records the resimulated steps. */
	struct FRequestResimCallback : public Chaos::IRewindCallback
	{
		int32 RequestedFrame = INDEX_NONE;
		int32 NumResims = 0;
		TArray<int32> ResimSteps;

		virtual int32 TriggerRewindIfNeeded_Internal(int32 LatestStepCompleted) override
		{
			const int32 Frame = RequestedFrame;
			RequestedFrame = INDEX_NONE;
			return Frame;
		}

		virtual void PreResimStep_Internal(int32 Step, bool bFirst) override
		{
			NumResims += bFirst ? 1 : 0;
			ResimSteps.Add(Step);
		}
	};

	/** Like FPhysicsReplicationAsync::RevertToPreResimState_Internal: on the final resim step, puts the bodies of Proxies back to their
	  * pre-resim state. The engine callback is private to the Engine module. */
	class FRevertToPreResimStateCallback final : public Chaos::TSimCallbackObject<Chaos::FSimCallbackNoInput, Chaos::FSimCallbackNoOutput, Chaos::ESimCallbackOptions::PostSolve>
	{
	public:
		explicit FRevertToPreResimStateCallback(const int16 InExecutionOrder)
		{
			ExecutionOrder = InExecutionOrder;
		}

		TArray<Chaos::FSingleParticlePhysicsProxy*> Proxies;

	private:
		virtual void OnPreSimulate_Internal() override
		{
		}

		virtual void OnPostSolve_Internal() override
		{
			Chaos::FRewindData* RewindData = static_cast<Chaos::FPBDRigidsSolver*>(GetSolver())->GetRewindData();
			if (RewindData == nullptr || !RewindData->IsFinalResim())
			{
				return;
			}
			for (Chaos::FSingleParticlePhysicsProxy* Proxy : Proxies)
			{
				Chaos::FGeometryParticleHandle* Handle = Proxy->GetHandle_LowLevel();
				Chaos::FParticleSimpleState* PreResimState = nullptr;
				RewindData->GetPreResimState(Handle, PreResimState);
				if (PreResimState != nullptr)
				{
					Chaos::FPBDRigidParticleHandle* Rigid = Handle->CastToRigidParticle();
					Rigid->SetP(PreResimState->GetX());
					Rigid->SetQ(PreResimState->GetR());
					Rigid->SetV(PreResimState->GetV());
					Rigid->SetW(PreResimState->GetW());
					RewindData->RemovePreResimState(Handle);
				}
			}
		}
	};
}
