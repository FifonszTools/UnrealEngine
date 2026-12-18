// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

/**
 * Shared scene for the solver-level resimulation tests: a deterministic single-threaded fixed-step solver
 * with rewind capture, simple bodies, and a rewind callback that records every hook it receives.
 */

#pragma once

#include "HeadlessChaosTestUtility.h"
#include "Chaos/Box.h"
#include "Chaos/Island/IslandManager.h"
#include "Chaos/PBDRigidsEvolutionGBF.h"
#include "Chaos/PhysicsResimulationManager.h"
#include "Chaos/SimCallbackObject.h"
#include "Chaos/Sphere.h"
#include "ChaosSolversModule.h"
#include "Framework/Threading.h"
#include "HAL/IConsoleManager.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/ScopeExit.h"
#include "PBDRigidsSolver.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "RewindData.h"
#include "Tests/WarnFilterScope.h"

namespace ChaosTest
{
	using namespace Chaos;

	namespace ResimTest
	{
		/** Sets console variables for one test and restores them when the test ends, also when it fails. */
		struct FScopedConsoleVariables
		{
			TArray<TPair<IConsoleVariable*, FString>> Saved;

			void Set(const TCHAR* Name, const TCHAR* Value)
			{
				IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(Name);
				EXPECT_NE(CVar, nullptr) << "console variable not found: " << TCHAR_TO_ANSI(Name);
				if (CVar != nullptr)
				{
					Saved.Emplace(CVar, CVar->GetString());
					CVar->Set(Value, ECVF_SetByCode);
				}
			}

			~FScopedConsoleVariables()
			{
				for (int32 Idx = Saved.Num() - 1; Idx >= 0; --Idx)
				{
					Saved[Idx].Key->Set(*Saved[Idx].Value, ECVF_SetByCode);
				}
			}
		};

		/** Counts the log lines that contain a text while it exists, for behaviour that only a log line shows. */
		struct FLogLineCounter : public FOutputDevice
		{
			explicit FLogLineCounter(const TCHAR* InText)
				: Text(InText)
			{
				GLog->AddOutputDevice(this);
			}

			virtual ~FLogLineCounter() override
			{
				GLog->RemoveOutputDevice(this);
			}

			virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category) override
			{
				if (FCString::Strstr(Message, *Text) != nullptr)
				{
					++NumLines;
				}
			}

			int32 Num() const
			{
				GLog->FlushThreadedLogs();
				return NumLines;
			}

		private:
			FString Text;
			int32 NumLines = 0;
		};

		/** Keeps a warning the test provokes on purpose out of the log while it exists; the warning may be logged any number of times. */
		struct FExpectedWarningScope
		{
			explicit FExpectedWarningScope(const TCHAR* InText)
				: Filter([Text = FString(InText)](const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category)
				{
					return Verbosity == ELogVerbosity::Warning && FCString::Strstr(Message, *Text) != nullptr;
				})
			{
			}

		private:
			FWarnFilterScope Filter;
		};

		/** Runs Func with the physics thread context set, as the solver tasks do, for calls into rewind data between two steps. */
		template <typename TFunc>
		void RunInPhysicsThreadContext(const TFunc& Func)
		{
#if PHYSICS_THREAD_CONTEXT
			FPhysicsThreadContextScope Scope(/*IsPhysicsThreadContext=*/true);
#endif
			Func();
		}

		inline void ExpectVectorNear(const FVec3& Actual, const FVec3& Expected, const char* What, FReal Tolerance = 1e-6)
		{
			EXPECT_LE((Actual - Expected).Size(), Tolerance) << What << ": " << TCHAR_TO_ANSI(*Actual.ToString()) << ", expected " << TCHAR_TO_ANSI(*Expected.ToString());
		}

		/** What a rewind callback hook saw when it was called. */
		struct FResimHookRecord
		{
			int32 Step = INDEX_NONE;
			bool bFirst = false;
			bool bRewindDataIsResim = false;
			bool bRewindDataIsFinalResim = false;
			bool bSolverIsResimming = false;
			bool bEvolutionIsResetting = false;
			int32 SolverFrame = INDEX_NONE;
		};

		/** Decides when to rewind in one of three ways and records every hook the solver calls on it. */
		struct FRecordingRewindCallback : public IRewindCallback
		{
			enum class ETrigger : uint8
			{
				/** Never rewinds. */
				Never,
				/** Rewinds to ScriptedFrame once, on the next decision, then clears it. */
				Scripted,
				/** Takes the pending request frame from the rewind data and validates it, as the stock network callback does. */
				PendingRequest
			};

			explicit FRecordingRewindCallback(FPBDRigidsSolver* InSolver)
				: Solver(InSolver)
			{
			}

			virtual void AddResimulationRequest_Internal(const int32 PhysicsStep, const float DeltaSeconds) override
			{
				RequestHookSteps.Add(PhysicsStep);
			}

			virtual int32 TriggerRewindIfNeeded_Internal(int32 LatestStepCompleted) override
			{
				TriggerSteps.Add(LatestStepCompleted);
				int32 Frame = INDEX_NONE;
				if (Trigger == ETrigger::Scripted)
				{
					Frame = ScriptedFrame;
					ScriptedFrame = INDEX_NONE;
				}
				else if (Trigger == ETrigger::PendingRequest)
				{
					const int32 PendingFrame = RewindData->GetResimFrame();
					if (PendingFrame != INDEX_NONE)
					{
						Frame = RewindData->FindValidResimFrame(PendingFrame);
						PendingFramesSeen.Add(PendingFrame);
						ValidFramesFound.Add(Frame);
					}
				}
				return Frame;
			}

			virtual void PreResimStep_Internal(int32 PhysicsStep, bool bFirstStep) override
			{
				PreResimHooks.Add(MakeRecord(PhysicsStep, bFirstStep));
			}

			virtual void PostResimStep_Internal(int32 PhysicsStep) override
			{
				PostResimHooks.Add(MakeRecord(PhysicsStep, /*bFirst=*/false));
			}

			virtual void SetResimDebugInfo_Internal(const FResimDebugInfo& ResimDebugInfo) override
			{
				++NumResimsEnded;
			}

			FResimHookRecord MakeRecord(int32 Step, bool bFirst) const
			{
				FResimHookRecord Record;
				Record.Step = Step;
				Record.bFirst = bFirst;
				Record.bRewindDataIsResim = RewindData->IsResim();
				Record.bRewindDataIsFinalResim = RewindData->IsFinalResim();
				Record.bSolverIsResimming = Solver->GetEvolution()->IsResimming();
				Record.bEvolutionIsResetting = Solver->GetEvolution()->IsResetting();
				Record.SolverFrame = Solver->GetCurrentFrame();
				return Record;
			}

			int32 NumResimSteps() const
			{
				return PreResimHooks.Num();
			}

			/** The step of the Idx-th resimulated step since the scene was created, INDEX_NONE when there were fewer. */
			int32 ResimStepAt(int32 Idx) const
			{
				return PreResimHooks.IsValidIndex(Idx) ? PreResimHooks[Idx].Step : INDEX_NONE;
			}

			/** True when the resimulated steps from record FromIdx on are exactly FirstStep to LastStep, in order, with only the first one flagged first. */
			bool ResimulatedExactly(int32 FromIdx, int32 FirstStep, int32 LastStep) const
			{
				const int32 NumExpected = LastStep - FirstStep + 1;
				if (PreResimHooks.Num() - FromIdx != NumExpected || PostResimHooks.Num() - FromIdx != NumExpected)
				{
					return false;
				}
				for (int32 Idx = 0; Idx < NumExpected; ++Idx)
				{
					const FResimHookRecord& Pre = PreResimHooks[FromIdx + Idx];
					if (Pre.Step != FirstStep + Idx || Pre.bFirst != (Idx == 0) || PostResimHooks[FromIdx + Idx].Step != FirstStep + Idx)
					{
						return false;
					}
				}
				return true;
			}

			FString DescribeResimSteps() const
			{
				FString Text;
				for (const FResimHookRecord& Record : PreResimHooks)
				{
					Text += FString::Printf(TEXT("%d%s "), Record.Step, Record.bFirst ? TEXT("(first)") : TEXT(""));
				}
				return Text;
			}

			FPBDRigidsSolver* Solver = nullptr;
			ETrigger Trigger = ETrigger::Never;
			int32 ScriptedFrame = INDEX_NONE;

			TArray<int32> RequestHookSteps;
			TArray<int32> TriggerSteps;
			TArray<int32> PendingFramesSeen;
			TArray<int32> ValidFramesFound;
			TArray<FResimHookRecord> PreResimHooks;
			TArray<FResimHookRecord> PostResimHooks;
			int32 NumResimsEnded = 0;
		};

		/** The physics thread state of one body at one moment. */
		struct FBodyRecord
		{
			FVec3 X = FVec3(0);
			FVec3 V = FVec3(0);
			EObjectStateType ObjectState = EObjectStateType::Uninitialized;
			bool bDisabled = false;
			EResimType ResimType = EResimType::FullResim;
			ESyncState SyncState = ESyncState::InSync;

			static FBodyRecord Of(const FSingleParticlePhysicsProxy* Proxy)
			{
				FBodyRecord Record;
				const FGeometryParticleHandle* Handle = Proxy->GetHandle_LowLevel();
				Record.X = Handle->GetX();
				Record.ObjectState = Handle->ObjectState();
				Record.ResimType = Handle->ResimType();
				Record.SyncState = Handle->SyncState();
				if (const FKinematicGeometryParticleHandle* Kinematic = Handle->CastToKinematicParticle())
				{
					Record.V = Kinematic->GetV();
				}
				if (const FPBDRigidParticleHandle* Rigid = Handle->CastToRigidParticle())
				{
					Record.bDisabled = Rigid->Disabled();
				}
				return Record;
			}
		};

		/** Also records the state of the watched bodies before and after every resimulated step. */
		struct FStateRecordingRewindCallback : public FRecordingRewindCallback
		{
			using FRecordingRewindCallback::FRecordingRewindCallback;

			virtual void PreResimStep_Internal(int32 PhysicsStep, bool bFirstStep) override
			{
				FRecordingRewindCallback::PreResimStep_Internal(PhysicsStep, bFirstStep);
				for (const FSingleParticlePhysicsProxy* Proxy : Watched)
				{
					PreRecords.Add(FBodyRecord::Of(Proxy));
				}
			}

			virtual void PostResimStep_Internal(int32 PhysicsStep) override
			{
				FRecordingRewindCallback::PostResimStep_Internal(PhysicsStep);
				for (const FSingleParticlePhysicsProxy* Proxy : Watched)
				{
					PostRecords.Add(FBodyRecord::Of(Proxy));
				}
			}

			/** The index, among all resimulated steps recorded so far, of the last time Step was resimulated; INDEX_NONE when it never was. */
			int32 FindResimStepIdx(int32 Step) const
			{
				for (int32 Idx = PreResimHooks.Num() - 1; Idx >= 0; --Idx)
				{
					if (PreResimHooks[Idx].Step == Step)
					{
						return Idx;
					}
				}
				return INDEX_NONE;
			}

			/** The state of a watched body after the targets of Step were applied and before Step was resimulated. */
			FBodyRecord BeforeResimStep(int32 Step, int32 WatchedIdx = 0) const
			{
				const int32 Idx = FindResimStepIdx(Step);
				return PreRecords.IsValidIndex(Idx * Watched.Num() + WatchedIdx) ? PreRecords[Idx * Watched.Num() + WatchedIdx] : FBodyRecord();
			}

			/** The state of a watched body after Step was resimulated. */
			FBodyRecord AfterResimStep(int32 Step, int32 WatchedIdx = 0) const
			{
				const int32 Idx = FindResimStepIdx(Step);
				return PostRecords.IsValidIndex(Idx * Watched.Num() + WatchedIdx) ? PostRecords[Idx * Watched.Num() + WatchedIdx] : FBodyRecord();
			}

			/** Set before the first resimulation and not changed after it. */
			TArray<FSingleParticlePhysicsProxy*> Watched;
			TArray<FBodyRecord> PreRecords;
			TArray<FBodyRecord> PostRecords;
		};

		struct FSceneSettings
		{
			FReal FixedDt = 1;
			int32 NumHistoryFrames = 20;
			FVec3 Gravity = FVec3(0, 0, -1);
			bool bRewindCapture = true;
		};

		/** The solver, its rewind data and the bodies of one test. */
		class FScene
		{
		public:
			explicit FScene(const FSceneSettings& Settings = FSceneSettings())
				: FixedDt(Settings.FixedDt)
			{
				Solver = FChaosSolversModule::GetModule()->CreateSolver(nullptr, /*AsyncDt=*/-1);
				InitSolverSettings(Solver);
				Solver->SetThreadingMode_External(EThreadingModeTemp::SingleThread);
				Solver->SetIsDeterministic(true);
				Solver->SetStepMode(EPhysicsSolverStepMode::FixedSync, FixedDt);
				if (Settings.bRewindCapture)
				{
					Solver->EnableRewindCapture(Settings.NumHistoryFrames);
				}
				Solver->GetEvolution()->GetGravityForces().SetAcceleration(Settings.Gravity, 0);
				RewindData = Solver->GetRewindData();
			}

			~FScene()
			{
				for (FSingleParticlePhysicsProxy* Proxy : Proxies)
				{
					Solver->UnregisterObject(Proxy);
				}
				FChaosSolversModule::GetModule()->DestroySolver(Solver);
			}

			/** Installs a rewind callback of the given type; its first constructor argument is the solver. */
			template <typename TCallback = FRecordingRewindCallback, typename... TArgs>
			TCallback* SetRewindCallback(TArgs&&... Args)
			{
				TUniquePtr<TCallback> OwnedCallback = MakeUnique<TCallback>(Solver, Forward<TArgs>(Args)...);
				TCallback* Callback = OwnedCallback.Get();
				Solver->SetRewindCallback(MoveTemp(OwnedCallback));
				return Callback;
			}

			/** A dynamic sphere of mass 1 that does not collide until EnableCollision is called for it. */
			FSingleParticlePhysicsProxy* AddSphere(const FVec3& Position, FReal Radius = 10, bool bGravity = true)
			{
				FSingleParticlePhysicsProxy* Proxy = FSingleParticlePhysicsProxy::Create(FPBDRigidParticle::CreateParticle());
				FRigidBodyHandle_External& Particle = Proxy->GetGameThreadAPI();
				Particle.SetGeometry(FImplicitObjectPtr(new Chaos::FSphere(FVec3(0), Radius)));
				Particle.SetGravityEnabled(bGravity);
				Particle.SetX(Position);
				SetSphereInertiaTensor(Particle, Radius, /*Mass=*/1);
				Solver->RegisterObject(Proxy);
				Proxies.Add(Proxy);
				return Proxy;
			}

			/** A dynamic cube of mass 1 that does not collide until EnableCollision is called for it. */
			FSingleParticlePhysicsProxy* AddBox(const FVec3& Position, FReal HalfExtent = 10, bool bGravity = true)
			{
				FSingleParticlePhysicsProxy* Proxy = FSingleParticlePhysicsProxy::Create(FPBDRigidParticle::CreateParticle());
				FRigidBodyHandle_External& Particle = Proxy->GetGameThreadAPI();
				Particle.SetGeometry(FImplicitObjectPtr(new TBox<FReal, 3>(FVec3(-HalfExtent), FVec3(HalfExtent))));
				Particle.SetGravityEnabled(bGravity);
				Particle.SetX(Position);
				SetBoxInertiaTensor(Particle, FVec3(2 * HalfExtent), /*Mass=*/1);
				Solver->RegisterObject(Proxy);
				Proxies.Add(Proxy);
				return Proxy;
			}

			/** A static box whose top face is the plane Z = 0, colliding. */
			FSingleParticlePhysicsProxy* AddFloor()
			{
				FSingleParticlePhysicsProxy* Proxy = FSingleParticlePhysicsProxy::Create(FGeometryParticle::CreateParticle());
				FRigidBodyHandle_External& Particle = Proxy->GetGameThreadAPI();
				Particle.SetGeometry(FImplicitObjectPtr(new TBox<FReal, 3>(FVec3(-5000, -5000, -100), FVec3(5000, 5000, 0))));
				Particle.SetObjectState(EObjectStateType::Static);
				Solver->RegisterObject(Proxy);
				Proxies.Add(Proxy);
				EnableCollision(Proxy);
				return Proxy;
			}

			void EnableCollision(FSingleParticlePhysicsProxy* Proxy)
			{
				SetParticleSimDataToCollide({ Proxy->GetParticle_LowLevel() });
			}

			/** Unregisters a body before the scene ends; the proxy must not be used after the solver frees it. */
			void Unregister(FSingleParticlePhysicsProxy* Proxy)
			{
				Proxies.RemoveSingle(Proxy);
				Solver->UnregisterObject(Proxy);
			}

			/** Advances NumSteps fixed steps, one dispatch each. */
			void Step(int32 NumSteps = 1)
			{
				for (int32 Idx = 0; Idx < NumSteps; ++Idx)
				{
					Solver->AdvanceAndDispatch_External(FixedDt);
					Solver->UpdateGameThreadStructures();
				}
			}

			/** Advances NumSteps fixed steps in one dispatch, as a long game thread frame does. */
			void Dispatch(int32 NumSteps)
			{
				Solver->AdvanceAndDispatch_External(FixedDt * NumSteps);
				Solver->UpdateGameThreadStructures();
			}

			int32 Frame() const
			{
				return Solver->GetCurrentFrame();
			}

			/** Stores a state received for the body at Frame, the way physics replication does for a server state. */
			void SetTarget(FSingleParticlePhysicsProxy* Proxy, int32 Frame, const FVec3& Position, const FVec3& Velocity, bool bSleeping = false)
			{
				RunInPhysicsThreadContext([this, Proxy, Frame, &Position, &Velocity, bSleeping]()
				{
					RewindData->SetTargetStateAtFrame(*Proxy->GetHandle_LowLevel(), Frame, FFrameAndPhase::PrePushData, Position, FQuat::Identity, Velocity, FVector::ZeroVector, bSleeping);
				});
			}

			bool HasTarget(FSingleParticlePhysicsProxy* Proxy, int32 Frame) const
			{
				return RewindData->HasTargetStateAtFrame(*Proxy->GetHandle_LowLevel(), Frame);
			}

			void RequestResimulation(int32 Frame, FSingleParticlePhysicsProxy* Proxy = nullptr)
			{
				RunInPhysicsThreadContext([this, Frame, Proxy]()
				{
					RewindData->RequestResimulation(Frame, Proxy ? Proxy->GetHandle_LowLevel() : nullptr);
				});
			}

			int32 FindValidResimFrame(int32 RequestedFrame)
			{
				int32 ValidFrame = INDEX_NONE;
				RunInPhysicsThreadContext([this, RequestedFrame, &ValidFrame]()
				{
					ValidFrame = RewindData->FindValidResimFrame(RequestedFrame);
				});
				return ValidFrame;
			}

			static const FPBDRigidParticleHandle* Rigid(const FSingleParticlePhysicsProxy* Proxy)
			{
				return Proxy->GetHandle_LowLevel()->CastToRigidParticle();
			}

			static FGeometryParticleHandle* Handle(FSingleParticlePhysicsProxy* Proxy)
			{
				return Proxy->GetHandle_LowLevel();
			}

			int32 IslandResimFrame(FSingleParticlePhysicsProxy* Proxy) const
			{
				return Solver->GetEvolution()->GetIslandManager().GetParticleResimFrame(Proxy->GetHandle_LowLevel());
			}

			FPBDRigidsSolver* Solver = nullptr;
			FRewindData* RewindData = nullptr;
			FReal FixedDt = 1;

		private:
			TArray<FSingleParticlePhysicsProxy*> Proxies;
		};

		/** Resimulates from FromFrame to the head as an external driver does, calling ReplayFrame inside the marshalling bracket of each step; false when a phase refused. */
		[[nodiscard]] inline bool DriveResimulationToHead(FScene& Scene, int32 FromFrame, TFunctionRef<void(int32)> ReplayFrame)
		{
			FPhysicsResimulationManager& Manager = Scene.Solver->GetResimulationManager();
			int32 Owner = 0;
			if (!Manager.AcquireDriver(&Owner))
			{
				return false;
			}
			ON_SCOPE_EXIT
			{
				Manager.ReleaseDriver(&Owner);
			};

			Manager.RequestResimFrame_External(FromFrame);
			int32 FirstStep = INDEX_NONE;
			int32 LastStep = INDEX_NONE;
			if (!Manager.QueryResimRange_External(FirstStep, LastStep))
			{
				return false;
			}

			int32 ResimStep = FirstStep;
			if (!Manager.BeginResimulation_External(ResimStep, LastStep))
			{
				return false;
			}

			for (int32 Step = ResimStep; Step <= LastStep; ++Step)
			{
				Manager.BeginStepMarshalling_External(Step);
				ReplayFrame(Step);
				Manager.EndStepMarshalling_External(Step);
				Manager.ResimulateStep_External(Step, /*bFirst=*/Step == ResimStep);
			}

			Manager.EndResimulation_External();
			return true;
		}
	}
}
