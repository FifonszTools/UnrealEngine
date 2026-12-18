// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SceneGraphPhysicsTests.h"
#include "AutoRTFM.h"
#include "EntityTestUtils.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "Misc/App.h"
#include "Misc/AutomationTest.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "EntityVerseEngineSubsystem.h"
#include "Modules/ModuleManager.h"
#include "ProfilingDebugging/MiscTrace.h"
#include "ProfilingDebugging/TraceAuxiliary.h"
#include "StaticMeshEngineData.h"
#include "Templates/Function.h"
#include "Tests/EnsureScope.h"
#include "Tests/NetTestHelpers.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseEvent.h"
#include "VersePredicts.h"
#include "VerseString.h"
#include "VerseVM/VVMExecutionContext.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMVerseEnum.h"
#include "AI/MassEngineNavigationFragments.h"
#include "AI/Navigation/NavigationElement.h"
#include "AI/NavigationSystemBase.h"
#include "Chaos/ChaosScene.h"
#include "Chaos/PBDRigidsEvolutionGBF.h"
#include "Chaos/ShapeInstance.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/Actor.h"
#include "PBDRigidsSolver.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"

// Only pulled in for the recording code, which is compiled out with it. EntityTestSuite.Build.cs takes the
// modules these live in on the same condition, so unguarded they would not resolve in a build without CVD.
#if WITH_CHAOS_VISUAL_DEBUGGER
#include "Chaos/Framework/PhysicsSolverBase.h"
#include "ChaosSolversModule.h"
#include "ChaosVDRuntimeModule.h"
#include "ChaosVisualDebugger/ChaosVDOptionalDataChannel.h"
#include "ChaosVisualDebugger/ChaosVisualDebuggerTrace.h"
#include "RemoteSessionsManager.h"
#include "TraceDataRelayTransport.h"
#endif // WITH_CHAOS_VISUAL_DEBUGGER

#include "Component.h"
#include "Entity.h"
#include "EntityMassHelper.h"
#include "HasCollisionInterface.h"
#include "HasDynamicsInterface.h"
#include "HasUEPhysicsProperties.h"
#include "Mass/CommandBuffer.h"
#include "Mass/Commands.h"
#include "Mass/EntityView.h"
#include "Mass/Executor.h"
#include "Mass/ProcessingContext.h"
#include "Mass/Processor.h"
#include "MassEngineTypes.h"
#include "MassEntitySubsystem.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "MeshEntityComponent.h"
#include "MeshPart.h"
#include "Physics/MassEnginePhysicsFragments.h"
#include "Physics/VersePhysicsScene.h"
#include "Physics/VerseRigidBody.h"
#include "PhysicsReplicationEntityComponent.h"
#include "PhysicsSceneComponent.h"
#include "ReplicationEntityComponent.h"
#include "SceneGraphMass/SceneGraphTestFixtures.h"
#include "SceneGraphMassCVarNames.h"
#include "SpatialMath/Transform.h"
#include "SpatialMath/Vector3.h"
#include "StaticMeshCompiler.h"
#include "TransformEntityComponent.h"

#include "EntityTestSuite.EntityTestSuite.TestPhysicsHook.gen.ipp"
#include "EntityTestSuite.TestPhysicsHook.physics_test.gen.ipp"
#include "EntityTestSuite.TestPhysicsHook.test_physics_result.gen.ipp"
#include "EntityTestSuite.TestPhysicsHook.test_physics_component.gen.ipp"
#include "EntityTestSuite.TestPhysicsHook.test_physics_predicts_component.gen.ipp"
#include "EntityTestSuite.TestPhysicsHook.test_physics_sphere_part.gen.ipp"
#include "EntityTestSuite.TestPhysicsHook.test_physics_sphere_mesh_component.gen.ipp"
#include "EntityTestSuite.TestPhysicsHook.test_physics_cube_part.gen.ipp"
#include "EntityTestSuite.TestPhysicsHook.test_physics_cube_mesh_component.gen.ipp"

namespace verse
{
	namespace TestPhysicsHook
	{
#if WITH_CHAOS_VISUAL_DEBUGGER
		/** Where the traces and the file naming them go. EngineDir works out the branch, so this is right anywhere. */
		static FString GetTestOutputDirectory()
		{
			return FPaths::ConvertRelativePathToFull(FPaths::EngineDir() / TEXT("Programs/AutomationTool/Saved/Logs/SceneGraphPhysicsTests"));
		}

		// Which CVD data channels were on before BeginCVD changed them. Cleared between recordings, so a restart
		// cannot save our own narrowed set as if it were the original.
		static TMap<FName, bool> SavedDataChannelStates;

		// Testcases that called BeginCVD but not yet EndCVD. Overlapping testcases share one recording, which
		// stays open until this empties. The same name twice means two entries, so it takes two EndCVD calls.
		static TArray<FString> OutstandingTestcaseNames;

		// File listing which testcases went into the current recording. Empty when no recording is open.
		static FString CurrentMappingFilePath;

		// The trace the open testcases are recording into, and whether anything worth looking at happened in it.
		// One recording can hold several testcases, so one failure keeps it on behalf of all of them.
		static FString CurrentRecordingPath;
		static bool bKeepRecording = false;

		// How much recording time the open testcases asked for, and how much has gone by. When the second passes
		// the first the recording stops, so a testcase that never calls EndCVD cannot keep it open for a whole
		// automation run. Only AwaitPhysTask counts time, so nothing stops it on the visualizer path.
		static float ReservedRecordingSeconds = 0.0f;
		static float RecordedSeconds = 0.0f;

		/**
		 * Gives a testcase the recording time it asked for, counted from now so one joining a recording already in
		 * progress still gets its full share. Only ever raises the limit, so a short testcase cannot cut a long
		 * one short.
		 * @param Timeout Seconds of recording this testcase needs from here.
		 */
		static void ReserveRecordingTime(const double Timeout)
		{
			ReservedRecordingSeconds = FMath::Max(ReservedRecordingSeconds, RecordedSeconds + static_cast<float>(Timeout));
		}

		/** Appends one line to the mapping naming the current recording. Does nothing when there is no mapping. */
		static void AppendToTestcaseMapping(const FString& Line)
		{
			if (CurrentMappingFilePath.IsEmpty())
			{
				return;
			}

			// Written as each name arrives rather than at the end, so a testcase that takes the process down with
			// it still leaves a record of which trace was its own
			if (!FFileHelper::SaveStringToFile(Line + LINE_TERMINATOR, *CurrentMappingFilePath,
				FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM, &IFileManager::Get(), FILEWRITE_Append))
			{
				UE_LOGF(LogEntity, Warning, "Failed to append to the CVD testcase mapping '%ls'", *CurrentMappingFilePath);
			}
		}

		/**
		 * Records only the solver data these tests care about. OverrideDefaultEnabledDataChannels replaces the whole
		 * set rather than adding to it, so the capture comes out the same whatever was toggled on beforehand.
		 */
		static void SaveAndOverrideDataChannels()
		{
			using namespace Chaos::VisualDebugger;

			FChaosVDDataChannelsManager& ChannelsManager = FChaosVDDataChannelsManager::Get();

			if (SavedDataChannelStates.IsEmpty())
			{
				ChannelsManager.EnumerateDataChannels([](const TWeakPtr<FChaosVDOptionalDataChannel>& WeakChannel)
				{
					if (const TSharedPtr<FChaosVDOptionalDataChannel> Channel = WeakChannel.Pin())
					{
						// The rest are locked, and are exactly the ones OverrideDefaultEnabledDataChannels leaves alone
						if (Channel->CanChangeEnabledState())
						{
							SavedDataChannelStates.Add(Channel->GetId(), Channel->IsChannelEnabled());
						}
					}

					return true;
				});
			}

			const TArray<TSharedPtr<FChaosVDOptionalDataChannel>> ChannelsWanted
			{
				CVDDC_Default,
				CVDDC_EvolutionEnd,
				CVDDC_EvolutionStart,
				CVDDC_PostIntegrate,
				CVDDC_PreConstraintSolve,
				CVDDC_PostConstraintSolve,
				CVDDC_CollisionDetectionNarrowPhase,
				CVDDC_EndOfEvolutionCollisionConstraints,
				CVDDC_JointLinearConstraints,
				CVDDC_JointNonLinearConstraints,
				CVDDC_SceneQueries,
				CVDDC_ResimDetails,
				CVDDC_CameraPaths,
			};

			TArray<FString> ChannelIdsToEnable;
			ChannelIdsToEnable.Reserve(ChannelsWanted.Num());

			for (const TSharedPtr<FChaosVDOptionalDataChannel>& Channel : ChannelsWanted)
			{
				if (Channel)
				{
					ChannelIdsToEnable.Add(Channel->GetId().ToString());
				}
			}

			FChaosVisualDebuggerTrace::OverrideDefaultEnabledDataChannels(ChannelIdsToEnable);
		}

		/**
		 * Puts back the data channels BeginCVD narrowed. Does nothing when there was no override to undo.
		 *
		 * Restoring the per channel flags is the whole undo, despite what the name of the call being undone
		 * suggests. OverrideDefaultEnabledDataChannels keeps no list: it calls SetChannelEnabled on every channel
		 * that allows it and returns, so the saved flags are the only state it touched. The one override that does
		 * outlive a recording is -CVDDataChannelsOverride, which the engine re-reads from the command line each
		 * time recording starts and is not ours to put back.
		 */
		static void RestoreOverriddenDataChannels()
		{
			using namespace Chaos::VisualDebugger;

			FChaosVDDataChannelsManager& ChannelsManager = FChaosVDDataChannelsManager::Get();

			for (const TPair<FName, bool>& SavedChannelState : SavedDataChannelStates)
			{
				if (const TSharedPtr<FChaosVDOptionalDataChannel> Channel = ChannelsManager.GetChannelById(SavedChannelState.Key).Pin())
				{
					Channel->SetChannelEnabled(SavedChannelState.Value);
				}
			}

			SavedDataChannelStates.Empty();
		}

		/** Whether the running testcase has already logged a real error. Expected messages do not count, and there
		 *  is no current test outside an automation run. */
		static bool CurrentTestcaseHasErrors()
		{
			const FAutomationTestBase* CurrentTest = FAutomationTestFramework::Get().GetCurrentTest();
			return CurrentTest && CurrentTest->HasAnyErrors();
		}

		/**
		 * Waits for the trace to actually shut down. StopRecording does not do it: it asks the trace worker thread
		 * to close, and that lands a few milliseconds later. So anything that depends on the trace being down has
		 * to wait for this rather than for StopRecording returning. The worker closes the file before clearing the
		 * flag IsConnected reads, which is what makes the flag a safe signal.
		 *
		 * IsConnected asks about the process rather than about our recording, which is the right question here:
		 * Trace has no multi session support, so StartRecording takes over any session already running instead of
		 * joining it. Whatever connection this is waiting on is therefore the one we started.
		 * @return Whether the trace went down before the wait ran out.
		 */
		static bool WaitForTraceShutdown()
		{
			constexpr double MaxWaitSeconds = 5.0;
			const double WaitStartedSeconds = FPlatformTime::Seconds();

			while (FTraceAuxiliary::IsConnected())
			{
				if (FPlatformTime::Seconds() - WaitStartedSeconds > MaxWaitSeconds)
				{
					return false;
				}

				FPlatformProcess::Sleep(0.01f);
			}

			return true;
		}

		/**
		 * Removes a trace file. Only call once WaitForTraceShutdown has said the trace let go of it, since deleting
		 * one that might still be open is worse than keeping one nobody wanted.
		 * @param TracePath Full path of the .utrace to remove.
		 * @return Whether the file is gone.
		 */
		static bool DeleteClosedTrace(const FString& TracePath)
		{
			if (TracePath.IsEmpty())
			{
				return false;
			}

			constexpr bool bRequireExists = false;
			constexpr bool bEvenReadOnly = false;
			constexpr bool bQuiet = true;
			if (!IFileManager::Get().Delete(*TracePath, bRequireExists, bEvenReadOnly, bQuiet))
			{
				UE_LOGF(LogEntity, Warning, "Could not delete the CVD trace '%ls'", *FPaths::GetCleanFilename(TracePath));
				return false;
			}

			return true;
		}

		/**
		 * Deletes the recording that just stopped, for when every testcase in it passed and nobody wants it. Only
		 * the ones worth looking at are left behind, because this folder is uploaded rather than cleaned up.
		 * @param bTraceClosed Whether the stop that preceded this saw the trace all the way down.
		 */
		static void DiscardRecording(const bool bTraceClosed)
		{
			if (CurrentRecordingPath.IsEmpty())
			{
				return;
			}

			if (!bTraceClosed)
			{
				UE_LOGF(LogEntity, Warning, "CVD trace '%ls' was still open after being stopped, so it is being kept", *FPaths::GetCleanFilename(CurrentRecordingPath));
				return;
			}

			if (DeleteClosedTrace(CurrentRecordingPath))
			{
				// The mapping already names this trace, so say it is gone rather than leaving a line pointing at nothing
				AppendToTestcaseMapping(TEXT("    (all passed, trace deleted)"));
			}
		}

		/** Drops the holds and reservations tied to a recording that is over, whether EndCVD ended it or not. */
		static void ForgetRecording()
		{
			OutstandingTestcaseNames.Empty();
			CurrentMappingFilePath.Empty();
			CurrentRecordingPath.Empty();
			bKeepRecording = false;
			ReservedRecordingSeconds = 0.0f;
			RecordedSeconds = 0.0f;
			RestoreOverriddenDataChannels();
		}

		/**
		 * Holds every physics solver still for as long as it exists.
		 *
		 * Recording is not live when StartRecording returns. The trace system finishes connecting on its own thread
		 * and switches recording on later, at a moment nobody picks. If that lands part way through a solver frame,
		 * that frame began with recording off and so never wrote its opening marker, and its remaining steps then
		 * ensure on the marker they cannot find. An ensure logs an error, which fails whichever testcase is running.
		 *
		 * Draining the solvers and putting them in single threaded mode means no frame is in flight while we wait,
		 * so there is nothing for it to land inside. Single threaded does not mean nothing runs, it means an
		 * advance would run here on the game thread, and the game thread is busy waiting, so nothing asks for one.
		 * FPhysScene_Chaos saves and restores the threading mode around its resim work the same way.
		 */
		struct FScopedHeldSolvers
		{
			FScopedHeldSolvers()
			{
				using namespace Chaos;

				if (const FChaosSolversModule* ChaosModule = FChaosSolversModule::GetModule())
				{
					// Copied, because SetThreadingMode_External can run queued game thread work, and anything that
					// added a solver would resize the module's own array while we are walking it
					const TArray<FPhysicsSolverBase*> Solvers = ChaosModule->GetAllSolvers();
					for (FPhysicsSolverBase* Solver : Solvers)
					{
						if (Solver)
						{
							RestoreModes.Emplace(Solver, Solver->GetThreadingMode());

							// Waits out an advance already running, and keeps the next one off a worker thread
							Solver->SetThreadingMode_External(EThreadingModeTemp::SingleThread);
						}
					}
				}
			}

			~FScopedHeldSolvers()
			{
				for (const TPair<Chaos::FPhysicsSolverBase*, Chaos::EThreadingModeTemp>& RestoreMode : RestoreModes)
				{
					RestoreMode.Key->SetThreadingMode_External(RestoreMode.Value);
				}
			}

			FScopedHeldSolvers(const FScopedHeldSolvers&) = delete;
			FScopedHeldSolvers& operator=(const FScopedHeldSolvers&) = delete;

		private:
			// Raw pointers are safe because only a world tick makes or destroys a solver, and holding this never
			// gets back to one. It does get back to Slate and queued game thread work, so do not read it as
			// nothing else running.
			TArray<TPair<Chaos::FPhysicsSolverBase*, Chaos::EThreadingModeTemp>> RestoreModes;
		};

		/**
		 * Stops with the solvers held, for the same reason starting holds them. The engine only closes a frame's
		 * opening marker while recording is still on, so stopping mid frame leaves that marker behind. The next
		 * frame finds the stale one instead of nothing, and files its steps under the wrong solver in silence.
		 *
		 * Waits for the trace to go down before returning, rather than just for StopRecording. Trace finishes
		 * closing on its own thread a few milliseconds later, and while that close is pending it refuses to open
		 * another file at all, so a testcase starting its recording inside that window would silently get none.
		 * @return Whether the trace was down by the time this returned.
		 */
		static bool StopSharedRecording(FChaosVDRuntimeModule& CVDModule)
		{
			FScopedHeldSolvers HeldSolvers;

			// May have stopped itself already, which StopRecording warns about
			if (CVDModule.IsRecording())
			{
				CVDModule.StopRecording();
			}

			return WaitForTraceShutdown();
		}

		/** The debugger still picks the file name, so traces are named as usual. We only pick the folder. */
		static FString BuildRecordingPath(const FChaosVDRuntimeModule& CVDModule)
		{
			FString FileName;
			CVDModule.GenerateRecordingFileName(FileName);

			return GetTestOutputDirectory() / FileName;
		}

		/**
		 * Starts the recording that overlapping testcases share, and names it in the mapping.
		 * @param Timeout Seconds of recorded time the first testcase needs.
		 * @return Whether the recording started.
		 */
		static bool StartSharedRecording(FChaosVDRuntimeModule& CVDModule, const double Timeout)
		{
			using namespace UE::TraceBasedDebuggers;

			const FString RecordingPath = BuildRecordingPath(CVDModule);

			// Trace would create this folder itself, but the mapping file is written with FFileHelper, which will not
			const FString RecordingDirectory = FPaths::GetPath(RecordingPath);
			if (!IFileManager::Get().DirectoryExists(*RecordingDirectory)
				&& !IFileManager::Get().MakeDirectory(*RecordingDirectory, /*Tree*/ true))
			{
				UE_LOGF(LogEntity, Warning, "Could not create the CVD recording directory '%ls'", *RecordingDirectory);
				return false;
			}

			ReserveRecordingTime(Timeout);

			// Set before starting, the same order the engine uses for a remote CVD session. Anyone who passed
			// -CVDDataChannelsOverride still wins.
			SaveAndOverrideDataChannels();

			// Naming a target means the debugger skips generating a name, and skips its default folder with it
			FStartRecordingCommandMessage StartCommand;
			StartCommand.RecordingMode = ERecordingMode::File;
			StartCommand.TransportMode = ETraceTransportMode::FileSystem;
			StartCommand.Target = RecordingPath;

			// Marks the recording as ours, not a remote session's. Leaving it unset trips an ensure, which would
			// fail the very testcase we are recording
			StartCommand.InstanceId = FApp::GetInstanceId();

			{
				// Held across both the start and the wait, so recording cannot come up mid frame
				FScopedHeldSolvers HeldSolvers;

				CVDModule.StartRecording(StartCommand);

				if (!CVDModule.IsRecording())
				{
					// Returning false leaves nothing that would call EndCVD, so undo it here
					ForgetRecording();
					return false;
				}

				// StartRecording returns before recording is actually live. Waiting here is what makes the hold
				// above worth having, and it also stops the recording missing the first frames of the testcase.
				constexpr float MaxWaitForRecordingSeconds = 5.0f;
				if (!CVDModule.WaitForTraceChannelsEnabled(MaxWaitForRecordingSeconds))
				{
					// Give the capture up rather than break the testcase it was meant to help
					UE_LOGF(LogEntity, Warning, "CVD recording did not come up within %.0f seconds, so '%ls' is not being recorded", MaxWaitForRecordingSeconds, *FPaths::GetCleanFilename(RecordingPath));

					// Asked while the session is still up, because once it stops there is no target left to read
					const FString AbandonedPath = CVDModule.GetCurrentTraceConnectionDetails().TraceTarget;

					if (CVDModule.IsRecording())
					{
						CVDModule.StopRecording();
					}

					// Still holding the solvers, because a connection that was mid flight can switch recording on
					// after StopRecording returns. Releasing before the trace is down would let that land part way
					// through a frame, which is the one thing the hold is for.
					const bool bTraceClosed = WaitForTraceShutdown();

					// Trace opens its file when it connects, so giving up here still leaves one behind. Nothing
					// usable reached it, since the channels it was waiting on never came up, and no mapping line
					// names it, so keeping it would only put an unexplained trace in a folder that gets uploaded.
					if (bTraceClosed)
					{
						DeleteClosedTrace(AbandonedPath.IsEmpty() ? RecordingPath : AbandonedPath);
					}

					ForgetRecording();
					return false;
				}
			}

			// Read back instead of reusing our own path: with -tracefiletimestamps trace adds a stamp to the file
			// name, and the mapping has to name the file that really exists. Only the name changes, not the folder
			const FString StartedPath = CVDModule.GetCurrentTraceConnectionDetails().TraceTarget;
			CurrentRecordingPath = StartedPath.IsEmpty() ? RecordingPath : StartedPath;

			CurrentMappingFilePath = RecordingDirectory / TEXT("TestcaseMapping.txt");
			AppendToTestcaseMapping(FPaths::GetCleanFilename(CurrentRecordingPath));
			return true;
		}
#endif // WITH_CHAOS_VISUAL_DEBUGGER

		bool BeginCVD(verse::string const& TestcaseName, double Timeout)
		{
			bool bRecording = false;

#if WITH_CHAOS_VISUAL_DEBUGGER
			// Starting a trace opens files and spawns threads, so it cannot run inside a transaction. That suits
			// us anyway, since a recording the test asked for should outlive a rolled back one.
			UE_AUTORTFM_OPEN
			{
				const FString Name = VerseStringToFString(TestcaseName);

				// A physics_test is missing from ToString in SceneGraphPhysicsTests.native.verse, so every such
				// testcase arrives under this one name and the mapping cannot tell them apart. A warning rather
				// than an error: the automation framework fails a testcase that logs an error, and a gap in this
				// recording's bookkeeping says nothing about whether the physics under test works.
				if (Name == TEXT("Unknown physics_test"))
				{
					UE_LOGF(LogEntity, Warning, "A physics_test is missing from ToString in SceneGraphPhysicsTests.native.verse, so its recording cannot be told apart from any other unmapped testcase");
				}

				FChaosVDRuntimeModule& CVDModule = FChaosVDRuntimeModule::Get();

				if (CVDModule.IsRecording() && OutstandingTestcaseNames.IsEmpty())
				{
					// Someone else is already recording, most likely from the CVD panel. Starting ours would take
					// their session over and EndCVD would cut it short, so leave it alone and report no recording.
					UE_LOGF(LogEntity, Warning, "BeginCVD found a recording it did not start, so '%ls' is not being recorded", *Name);
				}
				else if (CVDModule.IsRecording())
				{
					// An overlapping testcase already has one open. Share it, because a second recording would
					// orphan the first testcase's capture.
					ReserveRecordingTime(Timeout);
					bRecording = true;
				}
				else
				{
					if (!OutstandingTestcaseNames.IsEmpty())
					{
						// The recording ended without EndCVD: it ran out of reserved time, or someone stopped it from
						// the CVD panel or with p.Chaos.StopVDRecording. Those names belong to a trace that is
						// already closed, so drop them instead of listing this testcase alongside them.
						UE_LOGF(LogEntity, Warning, "The CVD recording stopped before EndCVD ran for %d outstanding testcase(s)", OutstandingTestcaseNames.Num());
						ForgetRecording();
					}

					bRecording = StartSharedRecording(CVDModule, Timeout);
				}

				if (bRecording)
				{
					OutstandingTestcaseNames.Add(Name);

					// Indented under the recording's file name, which StartSharedRecording wrote
					AppendToTestcaseMapping(FString(TEXT("    ")) + Name);
				}
			};
#endif // WITH_CHAOS_VISUAL_DEBUGGER

			return bRecording;
		}

		void EndCVD(verse::string const& TestcaseName, bool bPassed)
		{
#if WITH_CHAOS_VISUAL_DEBUGGER
			UE_AUTORTFM_OPEN
			{
				const FString Name = VerseStringToFString(TestcaseName);

				// Releases the newest hold with this name, so a name used twice releases the one that is ending
				const int32 HoldToRelease = OutstandingTestcaseNames.FindLast(Name);
				if (HoldToRelease == INDEX_NONE)
				{
					UE_LOGF(LogEntity, Warning, "EndCVD called for '%ls' with no outstanding BeginCVD", *Name);
				}
				else
				{
					OutstandingTestcaseNames.RemoveAt(HoldToRelease);

					// The result is the testcase's own verdict. The error check catches what the verdict cannot yet
					// know about, such as an ensure the testcase tripped, because the framework is only told the
					// verdict itself after this returns.
					if (!bPassed || CurrentTestcaseHasErrors())
					{
						bKeepRecording = true;
					}

					// Anything still outstanding is being captured into this same recording
					if (OutstandingTestcaseNames.IsEmpty())
					{
						const bool bTraceClosed = StopSharedRecording(FChaosVDRuntimeModule::Get());

						if (!bKeepRecording)
						{
							// Before ForgetRecording, which clears what this needs
							DiscardRecording(bTraceClosed);
						}

						ForgetRecording();
					}
				}
			};
#endif // WITH_CHAOS_VISUAL_DEBUGGER
		}

		/**
		 * Counts recording time and stops the recording once the open testcases' reserved time runs out. Must be
		 * called from AwaitPhysTask's loop, because that is the only place an awaited testcase's time passes, and
		 * that loop never ticks the timer FRuntimeModule would otherwise use.
		 *
		 * A backstop for a testcase that never calls EndCVD, not a limit on slow ones. What a testcase reserves is
		 * CVDTestcaseTimeoutSeconds, which is deliberately far longer than any TEST_PHYS_TASK budget in the spec,
		 * so AwaitPhysTask gives up on a merely slow testcase long before this fires. Do not read the reservation
		 * as the same budget the spec passes to TEST_PHYS_TASK; they are separate, and this one is the larger.
		 *
		 * Not static, so a build without AwaitPhysTask does not leave this unreferenced.
		 * @param DeltaSeconds Seconds of test world time that just passed.
		 */
		void TickCVDRecording(const float DeltaSeconds)
		{
#if WITH_CHAOS_VISUAL_DEBUGGER
			if (OutstandingTestcaseNames.IsEmpty())
			{
				return;
			}

			RecordedSeconds += DeltaSeconds;
			if (RecordedSeconds < ReservedRecordingSeconds)
			{
				return;
			}

			UE_LOGF(LogEntity, Warning, "The CVD recording ran past the %.1f seconds its %d outstanding testcase(s) reserved, so it is being stopped", ReservedRecordingSeconds, OutstandingTestcaseNames.Num());

			StopSharedRecording(FChaosVDRuntimeModule::Get());

			// Kept whatever those testcases go on to report. Their EndCVD calls land after the holds below are
			// dropped, so there is no verdict left to weigh by then, and a testcase that ran this far past its
			// budget is worth a look regardless of how it ends.
			AppendToTestcaseMapping(TEXT("    (ran over reserved time, trace kept)"));

			ForgetRecording();
#endif // WITH_CHAOS_VISUAL_DEBUGGER
		}

		/**
		 * Ends a recording whose testcases never released it, and puts the data channels back. Call from teardown.
		 *
		 * A task that times out is abandoned rather than resumed, so its EndCVD never runs and its name stays
		 * outstanding. The reserved time backstop cannot cover that, because it only counts from AwaitPhysTask's
		 * loop: if nothing is awaited after the testcase that timed out, the recording would stay open and the
		 * channels stay narrowed for the rest of the process.
		 * Not static, so a build without the spec does not leave this unreferenced.
		 */
		void AbandonCVDRecording()
		{
#if WITH_CHAOS_VISUAL_DEBUGGER
			if (OutstandingTestcaseNames.IsEmpty())
			{
				return;
			}

			UE_LOGF(LogEntity, Warning, "The CVD recording still had %d testcase(s) outstanding at teardown, so it is being stopped and kept", OutstandingTestcaseNames.Num());

			StopSharedRecording(FChaosVDRuntimeModule::Get());

			// Kept: a testcase that never released the recording did not finish, and there is no verdict to weigh
			AppendToTestcaseMapping(TEXT("    (outstanding at teardown, trace kept)"));

			ForgetRecording();
#endif // WITH_CHAOS_VISUAL_DEBUGGER
		}

		int64 CountEntityOverlapRigidBodyHits(
			TNonNullPtr<verse::entity> QueryEntity, ::FVTransform const& OwnerQueryTransform,
			::FVTransform const& OwnerCurrentTransform, TNonNullPtr<verse::entity> TargetEntity)
		{
			mesh_component* QueryComponent = QueryEntity->GetComponentByType<mesh_component>();
			FVerseRigidBody* RigidBody = QueryComponent ? QueryComponent->GetVerseRigidBody() : nullptr;
			FVersePhysicsScene* PhysicsScene = RigidBody ? RigidBody->GetPhysicsScene() : nullptr;
			if (!PhysicsScene || !RigidBody->HasPhysicsBody())
			{
				return -1;
			}

			int64 HitCount = 0;
			PhysicsScene->EntityOverlapRigidBody(RigidBody, VerseSpatialMath::GetFTransform(OwnerQueryTransform),
				VerseSpatialMath::GetFTransform(OwnerCurrentTransform),
				[&HitCount, &TargetEntity](entity* OverlappingEntity)
				{
					if (OverlappingEntity == TargetEntity.Get())
					{
						++HitCount;
					}
				});
			return HitCount;
		}
	}
}

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace FEntityTest
{

	// Wrapper for TestPhysTask to break on the test that failed
#define TEST_PHYS_TASK(Task, Timeout) if(!TestPhysTask(Task, Timeout)) { UE_DEBUG_BREAK(); }
#define SERVER_SCOPE() UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), ServerSimulationEntity); \
	UWorld* PrevWorld = GWorld; \
	GWorld = TestWorld->Server.GetWorld(); \
	ON_SCOPE_EXIT{ GWorld = PrevWorld; }; 
#define CLIENT_SCOPE() UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), ClientSimulationEntity); \
	UWorld* PrevWorld = GWorld; \
	GWorld = TestWorld->Clients[0].GetWorld(); \
	ON_SCOPE_EXIT{ GWorld = PrevWorld; }; 

	// Both UNavigationObjectRepository ensures: a handle released twice, and a key registered while still registered.
	// They are ensureMsgf, so each call site fires once per process; callers re-arm them with ResetEnsureState() before counting.
	bool IsNavigationRepositoryEnsure(const FEnsureHandlerArgs& Args)
	{
		return Args.Message != nullptr
			&& (FCString::Strstr(Args.Message, TEXT("Navigation element can't be removed")) != nullptr
				|| FCString::Strstr(Args.Message, TEXT("Same element can't be registered twice")) != nullptr);
	}

	BEGIN_DEFINE_SPEC(FSceneGraphPhysics, "SceneGraph.Physics.Editor", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter);
	struct FTestEntity
	{
		verse::entity* Entity = nullptr;
		verse::replication_component* ReplicationComponent = nullptr;
	};

	FSetupEntityNetTests SetupNetTests;

	FTestEntity ServerEntity;
	FTestEntity ClientEntity;
	uint32 ClientId = 0;
	TSharedPtr<UE::Net::FTestWorlds> TestWorld;

	UE::Net::FTestWorldInstance::FContext ServerContext;
	UE::Net::FTestWorldInstance::FContext ClientContext;

	verse::simulation_entity* ServerSimulationEntity = nullptr;
	verse::simulation_entity* ClientSimulationEntity = nullptr;

	verse::test_physics_component* ServerTestPhysicsComponent = nullptr;
	verse::test_physics_component* ClientTestPhysicsComponent = nullptr;

	// Swallows the replication_component ensure that detects that a replicated physics_scene_component cannot be added to an entity
	//TODO: Must be removed when UE-385708 is fixed
	TUniquePtr<FEnsureScope> ExpectedEnsureScope;

	// Tick TestWorld and <predicts>
	void PredictsTickAll(int32 NumTicks = 1)
	{
		TestWorld->PreTickAllDelegate.Broadcast();

		for (int32 i = 0; i < NumTicks; ++i)
		{
			FTSTicker::GetCoreTicker().Tick(TestWorld->GetTickDeltaSeconds()); // Required to tick the predicts module
			TestWorld->TickServer();
			TestWorld->TickClients();
			GFrameCounter++;
		}
	}

	// Keep ticking the world until a task is completed, or timeout. Returns false if the task timed out. 
	bool AwaitPhysTask(const FVerseTask& Task, const float TimeoutSeconds)
	{
		float TestDuration = 0.0f;
		bool bTimedOut = TestDuration > TimeoutSeconds;
		while (!Task.Completed() && !bTimedOut)
		{
			bTimedOut = TestDuration > TimeoutSeconds;

			// CVD has no timeline of its own, it uses the engine's game frame events, and those are only sent from
			// FEngineLoop::Tick. This loop never gets back there, so without these CVD has physics frames it
			// cannot place in time, and shows nothing.
			TRACE_BEGIN_FRAME(TraceFrameType_Game);
			TestWorld->TickAll(1);
			TRACE_END_FRAME(TraceFrameType_Game);

			const float TickDeltaSeconds = TestWorld->GetTickDeltaSeconds();
			TestDuration += TickDeltaSeconds;

			// The only place a testcase's time passes, so a CVD recording's reserved time has to be spent here
			verse::TestPhysicsHook::TickCVDRecording(TickDeltaSeconds);
		}
		FString ErrorStr = FString::Printf(TEXT("Task \"%s\" timed out"), *GetTestFullName());
		TestAndLog(ErrorStr, !bTimedOut);
		return !bTimedOut;
	}

	// Given a task, run it with a timeout. Returns true if the task succeeded. 
	bool TestPhysTask(FVerseTask& Task, const float TimeoutSeconds)
	{
		if (!AwaitPhysTask(Task, TimeoutSeconds))
		{
			return false;
		}

		return TestPhysResult(*Task.GetResult<TNonNullPtr<verse::test_physics_result>>());
	}

	// Given a result of a physics task, test that the result was a success, logging success info if available. Returns true if the result was a success. 
	bool TestPhysResult(const verse::test_physics_result& Result)
	{
		bool bSuccess = Result.Success.Get();
		FString WhatStr = VerseStringToFString(Result.What.Get());
		FString ErrorStr = FString::Printf(TEXT("Task \"%s\" failed: %s"), *GetTestFullName(), *WhatStr);
		if (TestAndLog(ErrorStr, bSuccess) && !WhatStr.IsEmpty())
		{
			FString InfoStr = FString::Printf(TEXT("Info: %s"), *WhatStr);
			FAutomationTestFramework::Get().GetCurrentTest()->AddInfo(InfoStr);
		}
		return bSuccess;
	}


	// Run replication tests on a particular property of a mesh part
	template <typename TInterface, typename TValue>
	void TestPropertyReplicationInternal(
		const TArray<TValue>& TestValues,
		TFunction<EVerseNativeCallResult(TInterface&, TValue&)> Getter,
		TFunction<void(TInterface&, const TValue&)> Setter,
		TFunction<bool(const TValue&, const TValue&)> Compare)
	{
		verse::entity* ServerSphereEntity = nullptr;
		verse::entity* ClientSphereEntity = nullptr;
		verse::test_physics_sphere_mesh_component* ServerSphereMesh = nullptr;
		verse::test_physics_sphere_mesh_component* ClientSphereMesh = nullptr;

		{
			SERVER_SCOPE();
			auto SphereScale = TOptional<FVVector3>();
			auto SphereTranslation = FVVector3{ 0.0, 0.0, 0.0 };
			// Initialize the sphere entity with a replication_component on the server
			ServerSphereEntity = NewObject<verse::entity>(ServerContext.World);
			ASimulationEntity::GetRootSimulationEntity(ServerContext.World)->AddEntitiesNative({ ServerSphereEntity });
			ServerSphereEntity->CreateComponentNative<verse::replication_component>();
		}

		TestWorld->TickAll();

		// Because of how component initialization works in the test framework, we have to add the
		// mesh component on the server AND the client to associate them with each other for replication.
		// The next two scopes add the sphere mesh component to both.

		{
			SERVER_SCOPE();
			ServerSphereMesh = ServerSphereEntity->CreateComponentNative<verse::test_physics_sphere_mesh_component>();
		}

		{
			CLIENT_SCOPE();
			ClientSphereEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerSphereEntity, ClientId));
			ENTITY_TEST_NOT_NULL(TEXT("Unable to find sphere entity on client"), ClientSphereEntity);
			ClientSphereMesh = ClientSphereEntity->CreateComponentNative<verse::test_physics_sphere_mesh_component>();
			ENTITY_TEST_TRUE(TEXT("Entity is not initialized on client"), FEntityAutomationAccess::GetNotificationState(ClientSphereEntity) >= EEntityNotificationState::Initialized)
			ENTITY_TEST_TRUE(TEXT("Sphere is not initialized on client"), FComponentAutomationAccess::GetNotificationState(ClientSphereMesh) >= EEntityNotificationState::Initialized)
		}

		TestWorld->TickAll();

		// make sure the server and client start with the same value
		{
			TValue ServerValue;
			EVerseNativeCallResult ServerCallResult;
			{
				SERVER_SCOPE();
				ENTITY_TEST_TRUE(TEXT("Mesh part is missing the interface that we're testing"), ServerSphereMesh->Body->GetClass()->ImplementsInterface(TInterface::StaticClassType::StaticClass()));
				TInterface Interface = *TInterfaceInstance<TInterface>(ServerSphereMesh->Body);
				ServerCallResult = Getter(Interface, ServerValue);
				ENTITY_TEST_TRUE(TEXT("Native function call result invalid on server"), ServerCallResult == EVerseNativeCallResult::Valid);
			}

			TValue ClientValue;
			EVerseNativeCallResult ClientCallResult;
			{
				CLIENT_SCOPE();
				ENTITY_TEST_TRUE(TEXT("Mesh part is missing the interface that we're testing"), ClientSphereMesh->Body->GetClass()->ImplementsInterface(TInterface::StaticClassType::StaticClass()));
				TInterface Interface = *TInterfaceInstance<TInterface>(ClientSphereMesh->Body);
				ClientCallResult = Getter(Interface, ClientValue);
				ENTITY_TEST_TRUE(TEXT("Native function call result invalid on client"), ClientCallResult == EVerseNativeCallResult::Valid);
			}

			if (ServerCallResult == EVerseNativeCallResult::Valid &&
				ClientCallResult == EVerseNativeCallResult::Valid)
			{
				ENTITY_TEST_TRUE(TEXT("Server and client were initialized with different values"), Compare(ServerValue, ClientValue));
			}
		}

		// For each test value, set the value on the server, tick the world, and check the value on the client
		for (const TValue& TestValue : TestValues)
		{
			{
				SERVER_SCOPE();
				ENTITY_TEST_TRUE(TEXT("Mesh part is missing the interface that we're testing"), ServerSphereMesh->Body->GetClass()->ImplementsInterface(TInterface::StaticClassType::StaticClass()));
				TInterface Interface = *TInterfaceInstance<TInterface>(ServerSphereMesh->Body);
				Setter(Interface, TestValue);
				TValue OutValue;
				const EVerseNativeCallResult NativeCallResult = Getter(Interface, OutValue);
				ENTITY_TEST_TRUE(TEXT("Native function call result invalid on server"), NativeCallResult == EVerseNativeCallResult::Valid);
				ENTITY_TEST_TRUE(TEXT("Server couldn't set value"), Compare(OutValue, TestValue));
			}

			TestWorld->TickAll();

			{
				CLIENT_SCOPE();
				ENTITY_TEST_TRUE(TEXT("Mesh part is missing the interface that we're testing"), ClientSphereMesh->Body->GetClass()->ImplementsInterface(TInterface::StaticClassType::StaticClass()));
				TInterface Interface = *TInterfaceInstance<TInterface>(ClientSphereMesh->Body);
				TValue OutValue;
				const EVerseNativeCallResult NativeCallResult = Getter(Interface, OutValue);
				ENTITY_TEST_TRUE(TEXT("Native function call result invalid on client"), NativeCallResult == EVerseNativeCallResult::Valid);
				ENTITY_TEST_TRUE(TEXT("Client didn't see replicated value"), Compare(OutValue, TestValue));
			}
		}
	}

	// Run replication tests on a particular property of a mesh part.
	// This variant compiles for properties whose getter function returns the value (simple types like int, bool, float)
	template <typename TInterface, typename TValue>
	void TestPropertyReplication(
		const TArray<TValue>& TestValues,
		TIfNoRuntimeError<TValue>(TInterface::*Getter)(verse::FExecutionContext),
		void(TInterface::*Setter)(verse::FExecutionContext, TValue),
		TFunction<bool(const TValue&, const TValue&)> Compare = [](const TValue& A, const TValue& B) { return A == B; })
	{
		TestPropertyReplicationInternal<TInterface, TValue>(TestValues,
			[&Getter](TInterface& Interface, TValue& OutValue) -> EVerseNativeCallResult
			{
				const auto ValueIfNoRuntimeError = (Interface.*Getter)(verse::FExecutionContext::GetActiveContext());
				if (ValueIfNoRuntimeError.GetNativeCallResult() == EVerseNativeCallResult::Valid)
				{
					OutValue = ValueIfNoRuntimeError.GetValue();
				}
				return ValueIfNoRuntimeError.GetNativeCallResult();
			},
			[&Setter](TInterface& Interface, const TValue& InValue) -> void { (Interface.*Setter)(verse::FExecutionContext::GetActiveContext(), InValue); },
			Compare
		);
	}

	// Run replication tests on a particular property of a mesh part
	// This variant compiles for properties whose getter function takes a reference to an output buffer (more complex types like structs)
	template <typename TInterface, typename TValue>
	void TestPropertyReplication(
		const TArray<TValue>& TestValues,
		EVerseNativeCallResult(TInterface::* Getter)(verse::FExecutionContext, TValue&),
		void(TInterface::* Setter)(verse::FExecutionContext, const TValue&),
		TFunction<bool(const TValue&, const TValue&)> Compare = [](const TValue& A, const TValue& B) { return A == B; })
	{
		TestPropertyReplicationInternal<TInterface, TValue>(TestValues,
			[&Getter](TInterface& Interface, TValue& OutValue) -> EVerseNativeCallResult { return (Interface.*Getter)(verse::FExecutionContext::GetActiveContext(), OutValue); },
			[&Setter](TInterface& Interface, const TValue& InValue) -> void { (Interface.*Setter)(verse::FExecutionContext::GetActiveContext(), InValue); },
			Compare
		);
	}

	// Log error ErrorStr if bExpression is false. Returns bExpression.
	bool TestAndLog(const FString& ErrorStr, bool bExpression)
	{
		if (!FEntityTestHelpers::ShouldDebugBreakAndReturnOnFailure())
		{
			TestTrue(ErrorStr, bExpression);
		}
		else
		{
			if (!bExpression)
			{
				FAutomationTestFramework::Get().GetCurrentTest()->AddError(ErrorStr);
			}
		}
		return bExpression;
	}

	// Counts the BodyInstanceCreated and BodyInstanceDestroying events one body raises while this is alive.
	struct FBodyEventCounter
	{
		int32 NumCreated = 0;
		int32 NumDestroying = 0;

		explicit FBodyEventCounter(verse::FVerseRigidBody& InBody)
			: Body(InBody.AsWeak())
		{
			Handle = InBody.AddOnBodyEventCallback(FOnVerseRigidBodyEvent::FDelegate::CreateLambda(
				[this](verse::FVerseRigidBody& RigidBody, EVerseRigidBodyEvent Event, Chaos::FPhysicsObject* PhysicsObject)
				{
					NumCreated += (Event == EVerseRigidBodyEvent::BodyInstanceCreated) ? 1 : 0;
					NumDestroying += (Event == EVerseRigidBodyEvent::BodyInstanceDestroying) ? 1 : 0;
				}));
		}

		~FBodyEventCounter()
		{
			if (const TSharedPtr<verse::FVerseRigidBody> PinnedBody = Body.Pin())
			{
				PinnedBody->RemoveOnBodyEventCallback(Handle);
			}
		}

		FBodyEventCounter(const FBodyEventCounter&) = delete;
		FBodyEventCounter& operator=(const FBodyEventCounter&) = delete;

	private:
		TWeakPtr<verse::FVerseRigidBody> Body;
		FDelegateHandle Handle;
	};

	// Spawns a sphere while SceneGraph.Mass.BodyInstancesInitialization.Enabled is set, so Mass creates its physics body
	// on the next tick. Returns null after logging when the spawn fails or the body was created at once. With async physics
	// state creation on (p.Chaos.EnableAsyncInitBody) a rigid body takes the direct path instead: that path is checked, an
	// info line says so and null is returned.
	verse::test_physics_sphere_mesh_component* SpawnMassInitializedServerSphere()
	{
		verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
		if (SphereMesh == nullptr)
		{
			return nullptr;
		}

		const verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();
		if (!TestNotNull(TEXT("The sphere should have a rigid body"), RigidBody))
		{
			return nullptr;
		}
		if (!TestAndLog(TEXT("The sphere's rigid body should be in the scene"), RigidBody->IsInScene()))
		{
			return nullptr;
		}
		if (FPhysScene::SupportsAsyncPhysicsStateCreation())
		{
			TestAndLog(TEXT("With async physics state creation the direct path must create the body at once"), RigidBody->HasPhysicsBody() && !RigidBody->IsPhysicsBodyPendingInMass());
			AddInfo(TEXT("p.Chaos.EnableAsyncInitBody is on: the Mass path is not taken, the direct path was checked instead"));
			return nullptr;
		}
		if (!TestAndLog(TEXT("Mass creates the physics body on the next tick, so the spawn must leave the body without one"), !RigidBody->HasPhysicsBody()))
		{
			return nullptr;
		}
		return SphereMesh;
	}

	// Spawns a sphere with a mesh_component through the Verse test hook. Returns null and logs if Init_Sphere
	// reports a runtime error. Must be called inside a SERVER_SCOPE(), and assumes BeforeEach succeeded.
	verse::test_physics_sphere_mesh_component* SpawnServerSphere()
	{
		auto SphereContent = ServerTestPhysicsComponent->Init_Sphere(
			verse::FExecutionContext::GetActiveContext(), ServerSimulationEntity, FVVector3{ 0.0, 0.0, 0.0 }, TOptional<FVVector3>());

		if (!TestAndLog(TEXT("Init_Sphere reported a runtime error"), SphereContent.IsSet()))
		{
			return nullptr;
		}

		return SphereContent->Get();
	}

	// A dynamic sphere with nothing to move it: gravity is turned off in the same frame it becomes dynamic, so
	// both reach the solver in one push and it never gains velocity. Must be called inside a SERVER_SCOPE().
	verse::test_physics_sphere_mesh_component* SpawnRestingDynamicServerSphere()
	{
		verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
		if (SphereMesh == nullptr)
		{
			return nullptr;
		}

		TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetDynamic(verse::FExecutionContext::GetActiveContext(), true);
		TInterfaceInstance<verse::has_ue_physics_properties>(SphereMesh->Body)->SetGravityEnabled(verse::FExecutionContext::GetActiveContext(), false);
		return SphereMesh;
	}

	static bool IsMeshBodySleeping(const verse::mesh_component* MeshComponent)
	{
		const verse::FVerseRigidBody* Body = (MeshComponent != nullptr) ? MeshComponent->GetVerseRigidBody() : nullptr;
		return (Body != nullptr) && Body->IsSleeping();
	}

	// A dynamic body in the scene that is awake. False for a missing, kinematic or bodiless mesh too, so a
	// "stays awake" assertion cannot pass on a body that never simulated.
	static bool IsMeshBodyAwakeAndDynamic(const verse::mesh_component* MeshComponent)
	{
		const verse::FVerseRigidBody* Body = (MeshComponent != nullptr) ? MeshComponent->GetVerseRigidBody() : nullptr;
		return (Body != nullptr) && Body->IsInScene() && Body->HasPhysicsBody() && Body->GetIsDynamic() && !Body->IsSleeping();
	}

	// Whether the client's last received movement state carries the server's sleeping flag.
	static bool HasClientReceivedSleepingState(const verse::mesh_component* ClientMeshComponent)
	{
		const verse::entity* Entity = (ClientMeshComponent != nullptr) ? ClientMeshComponent->GetEntity() : nullptr;
		verse::physics_replication_component* Replication = (Entity != nullptr) ? Entity->GetComponentByType<verse::physics_replication_component>() : nullptr;
		return (Replication != nullptr) && Replication->GetReplicatedMovement().bSimulatedPhysicSleep;
	}

	// The sleep type the client's part reports from its own body, or unset after logging.
	TOptional<Eue_phys_sleep_type> GetClientSleepType(verse::test_physics_sphere_mesh_component* ClientSphereMesh)
	{
		CLIENT_SCOPE();

		const TIfNoRuntimeError<Eue_phys_sleep_type> SleepType = TInterfaceInstance<verse::has_ue_physics_properties>(ClientSphereMesh->Body)->GetSleepType(verse::FExecutionContext::GetActiveContext());
		if (!TestTrue(TEXT("GetSleepType should succeed on the client"), SleepType.GetNativeCallResult() == EVerseNativeCallResult::Valid))
		{
			return TOptional<Eue_phys_sleep_type>();
		}
		return SleepType.GetValue();
	}

	// Sets SceneGraph.Physics.DynamicPartsNeverSleep for one test, or returns null after logging.
	IConsoleVariable* FindNeverSleepConsoleVariable()
	{
		IConsoleVariable* NeverSleepConsoleVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("SceneGraph.Physics.DynamicPartsNeverSleep"));
		TestNotNull(TEXT("SceneGraph.Physics.DynamicPartsNeverSleep should be registered"), NeverSleepConsoleVariable);
		return NeverSleepConsoleVariable;
	}

	// The client's copy of a server mesh component, or null after logging.
	verse::test_physics_sphere_mesh_component* FindClientSphere(const verse::test_physics_sphere_mesh_component* ServerSphereMesh)
	{
		CLIENT_SCOPE();

		verse::entity* ClientSphereEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerSphereMesh->GetEntity(), ClientId));
		if (!TestNotNull(TEXT("Sphere entity should exist on the client"), ClientSphereEntity))
		{
			return nullptr;
		}

		verse::test_physics_sphere_mesh_component* ClientSphereMesh = ClientSphereEntity->GetComponentByType<verse::test_physics_sphere_mesh_component>();
		TestNotNull(TEXT("Sphere mesh should exist on the client"), ClientSphereMesh);
		return ClientSphereMesh;
	}

	// Reads bCanAffectNavigation off the entity's Mass collision settings fragment, which is what navigation
	// relevance is evaluated against. Unset when the entity has no such fragment.
	TOptional<bool> GetFragmentCanAffectNavigation(const verse::mesh_component* MeshComponent)
	{
		const verse::entity* Entity = MeshComponent ? MeshComponent->GetEntity() : nullptr;
		if (!Entity)
		{
			return TOptional<bool>();
		}

		// Re-authoring the fragment changes the archetype, which invalidates any earlier view, so the view is
		// always fetched fresh here rather than cached by the caller.
		const FMassEntityView EntityView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
		if (!EntityView.IsValid())
		{
			return TOptional<bool>();
		}

		if (const FMassPhysicsCollisionSettingsFragment* Fragment = EntityView.GetConstSharedFragmentDataPtr<FMassPhysicsCollisionSettingsFragment>())
		{
			return Fragment->bCanAffectNavigation;
		}

		return TOptional<bool>();
	}

	// Puts the entity in the state UMassNavigationElementProcessor leaves a registered entity in, without depending on the
	// sphere mesh's navigation collision or asynchronous compilation. Invalid handle, after logging, when a precondition fails.
	FNavigationElementHandle SeedNavigationRegistration(verse::entity* Entity, UWorld* World)
	{
		const FMassEntityView SeedView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
		if (!TestTrue(TEXT("Sphere entity should have a Mass representation right after spawning"), SeedView.IsValid()))
		{
			return FNavigationElementHandle::Invalid;
		}
		if (!TestNull(TEXT("Sphere entity should not be navigation-registered before the test seeds it"), SeedView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()))
		{
			return FNavigationElementHandle::Invalid;
		}

		FMassNavigationRelevantFragment NavigationRelevantFragment;
		NavigationRelevantFragment.RegisterOrUpdate(World, FNavigationElement(*Entity));
		if (!TestTrue(TEXT("Server world should register navigation elements"), NavigationRelevantFragment.IsRegistered()))
		{
			return FNavigationElementHandle::Invalid;
		}

		UE::SceneGraphAPI::Mass::AddConstFragmentToShare(Entity, FInstancedStruct::Make(FMassNavigationRelevantParameters()));
		UE::SceneGraphAPI::Mass::AddFragmentInstance(Entity, FConstStructView::Make(NavigationRelevantFragment));
		UE::SceneGraphAPI::Mass::AddTag<FMassNavigationEvaluatedTag>(Entity);
		return NavigationRelevantFragment.GetHandle();
	}

	// The update processors only touch a navigation-relevant entity, so tests driving them require the sphere to be one:
	// its mesh compiled and navigation-relevant, and its collision queryable and blocking pawns or vehicles.
	bool RequireNavigationRelevantSphere(const verse::entity* Entity)
	{
		const FMassEntityView EntityView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
		const FMassStaticMeshFragment* MeshFragment = EntityView.IsValid() ? EntityView.GetConstSharedFragmentDataPtr<FMassStaticMeshFragment>() : nullptr;
		const FMassPhysicsCollisionSettingsFragment* CollisionSettings = EntityView.IsValid()
			? EntityView.GetConstSharedFragmentDataPtr<FMassPhysicsCollisionSettingsFragment>()
			: nullptr;
		const UStaticMesh* Mesh = MeshFragment ? MeshFragment->Mesh.Get() : nullptr;
		TestNotNull(TEXT("Sphere entity should carry a static mesh"), Mesh);
		TestNotNull(TEXT("Sphere entity should carry collision settings"), CollisionSettings);
		if (Mesh == nullptr || CollisionSettings == nullptr)
		{
			return false;
		}
		FStaticMeshCompilingManager::Get().FinishAllCompilation();

		const FCollisionResponseContainer& CollisionResponse = CollisionSettings->CollisionResponse;
		const bool bBlocksPawnsOrVehicles = CollisionResponse.GetResponse(ECC_Pawn) == ECR_Block || CollisionResponse.GetResponse(ECC_Vehicle) == ECR_Block;
		bool bRelevant = TestTrue(TEXT("Sphere mesh should be navigation-relevant"), Mesh->GetPartial<FStaticMeshEngineData>().IsNavigationRelevant());
		bRelevant &= TestTrue(TEXT("Sphere should affect navigation"), CollisionSettings->bCanAffectNavigation);
		bRelevant &= TestTrue(TEXT("Sphere collision should be queryable"), CollisionEnabledHasQuery(CollisionSettings->CollisionType));
		bRelevant &= TestTrue(TEXT("Sphere collision should block pawns or vehicles"), bBlocksPawnsOrVehicles);
		return bRelevant;
	}

	// Ticks until the repository holds the expected number of elements or the budget runs out.
	void TickUntilNavigationElementCount(UWorld* World, int32 ExpectedNumElements, int32 MaxTicks)
	{
		for (int32 Tick = 0; Tick < MaxTicks && CountRegisteredNavigationElements(World) != ExpectedNumElements; ++Tick)
		{
			TestWorld->TickAll();
		}
	}

	// The repository has no public query API; its dump command is the one way to observe how many elements a world holds.
	// Returns INDEX_NONE, after logging, when the command is unavailable or its output has no total.
	int32 CountRegisteredNavigationElements(UWorld* World)
	{
		IConsoleObject* DumpCommand = IConsoleManager::Get().FindConsoleObject(TEXT("ai.debug.nav.DumpRepositoryElements"));
		if (!TestNotNull(TEXT("ai.debug.nav.DumpRepositoryElements should be registered"), DumpCommand))
		{
			return INDEX_NONE;
		}
		if (!TestNotNull(TEXT("ai.debug.nav.DumpRepositoryElements should be a command"), DumpCommand->AsCommand()))
		{
			return INDEX_NONE;
		}

		FStringOutputDevice Output;
		DumpCommand->AsCommand()->Execute(TArray<FString>(), World, Output);

		int32 NumElements = INDEX_NONE;
		if (!TestTrue(TEXT("ai.debug.nav.DumpRepositoryElements should report a total"), FParse::Value(*Output, TEXT("Total: "), NumElements)))
		{
			return INDEX_NONE;
		}
		return NumElements;
	}
	END_DEFINE_SPEC(FSceneGraphPhysics);

	void FSceneGraphPhysics::Define()
	{
		BeforeEach([this]()
			{
				AddExpectedErrorPlain(TEXT("ClientSetViewTarget"), EAutomationExpectedErrorFlags::Contains, -1);
				AddExpectedErrorPlain(TEXT("GameplayCueNotify"), EAutomationExpectedErrorFlags::Contains, -1);

				// RunTest prints its result through Verse, which hands it to the Valkyrie diagnostics. Those want an
				// open VK project so they can link back to the Verse source, and an automation test has none. The
				// message is still logged; only the link is lost.
				// Registered here rather than in AwaitPhysTask because a testcase that never suspends, such as one
				// of the disabled ones, finishes inside the RunTest call itself and prints before AwaitPhysTask runs.
				AddExpectedMessagePlain("RecordDiagnosticMessage failed", EAutomationExpectedMessageFlags::Contains, -1);

				// A wait for CVD that runs its full length takes one step too many on an engine progress bar,
				// because the steps are floats and do not add up to exactly the time asked for. Only happens when
				// a recording fails to start, which StartSharedRecording already warns about.
				AddExpectedMessagePlain("Work overflow in slow task", EAutomationExpectedMessageFlags::Contains, -1);

				// Swallows the replication_component ensure that detects that a replicated physics_scene_component cannot be added to an entity
				//TODO: Must be removed when UE-385708 is fixed
				AddExpectedErrorPlain(TEXT("RegisterComponentsToEntity failed to add"), EAutomationExpectedErrorFlags::Contains, -1);
				ExpectedEnsureScope = MakeUnique<FEnsureScope>([](const FEnsureHandlerArgs& Args)
					{
						return Args.Message != nullptr && FCString::Strstr(Args.Message, TEXT("Could not add components to entity")) != nullptr;
					});
				SetupNetTests.SetReplicationSystem(EReplicationSystem::Iris);
				SetupNetTests.BeforeEach();

				// Set up server World
				TestWorld = MakeShared<UE::Net::FTestWorlds, ESPMode::ThreadSafe>();
				UE::Net::FTestWorlds* TestPtr = TestWorld.Get();
				SetupNetTests.OnTestWorldCreated(*TestPtr);

				// Connect a client
				TestWorld->CreateAndConnectClient();

				ServerContext = TestWorld->Server.GetTestContext();
				ClientContext = TestWorld->Clients[ClientId].GetTestContext();

				ServerSimulationEntity = ASimulationEntity::GetRootSimulationEntity(ServerContext.World);
				ClientSimulationEntity = ASimulationEntity::GetRootSimulationEntity(ClientContext.World);

				// Startup server entity
				{
					ServerEntity.Entity = NewObject<verse::entity>(ServerContext.World);
					ENTITY_TEST_NOT_NULL(TEXT("Unable to create server entity"), ServerEntity.Entity);

					ServerSimulationEntity->AddEntitiesNative({ ServerEntity.Entity });

					ServerEntity.ReplicationComponent = UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::replication_component>(ServerEntity.Entity);
					ENTITY_TEST_NOT_NULL(TEXT("Unable to create replication component on the server entity"), ServerEntity.ReplicationComponent);

					// Create hooks for running physics tests through Verse
					ServerTestPhysicsComponent = FEntityAutomationAccess::CreateComponent<verse::test_physics_component>(ServerEntity.Entity);
					ENTITY_TEST_NOT_NULL(TEXT("Failed to create test physics component on server"), ServerTestPhysicsComponent);
				}

				PredictsTickAll();

				// Instantiate the entity on the client
				{
					PredictsTickAll();

					ClientEntity.Entity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerEntity.Entity, ClientId));
					ENTITY_TEST_NOT_NULL(TEXT("Unable to create replication component and get the client entity"), ClientEntity.Entity);

					ClientEntity.ReplicationComponent = ClientEntity.Entity->GetComponentByType<verse::replication_component>();
					ENTITY_TEST_NOT_NULL(TEXT("Unable to get the replication component on the client entity"), ClientEntity.ReplicationComponent);

					ClientTestPhysicsComponent = ClientEntity.Entity->GetComponentByType<verse::test_physics_component>();
					ENTITY_TEST_NOT_NULL(TEXT("Unable to get the test physics component on client"), ClientTestPhysicsComponent);
				}
			});

		AfterEach([this]()
			{
				// Before the world goes away, so a recording left open by a timed out task ends on the testcase's
				// own last frame rather than on teardown
				verse::TestPhysicsHook::AbandonCVDRecording();

				if (ServerEntity.Entity)
				{
					ServerEntity.Entity->RemoveFromParent();
					FEntityTestHelpers::RemoveTedsEntityData(ServerEntity.Entity);
					ServerEntity = {};
				}

				if (TestWorld.Get())
				{
					PredictsTickAll();
				}

				ClientEntity = {};
				TestWorld = nullptr;
				SetupNetTests.AfterEach();

				IVersePredictsModule* Predicts;
				Predicts = &IVersePredictsModule::Get();
				Predicts->ResetAllDataAndCallbacks();

				ExpectedEnsureScope.Reset();
			});

		Describe("has_dynamics", [this]()
			{
				It("SetDynamic", [this]()
					{
						{
							SERVER_SCOPE();

							FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SetDynamic, /*bDoCleanup=*/ false, TOptional<FVVector3>());
							TEST_PHYS_TASK(Task, 3.0f);
						}
					});

				It("SetDynamicDoesntDropTransform_Instantiation", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SetDynamicDoesntDropTransform_Instantiation, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 8.0f);
					});

				It("SetDynamicDoesntDropTransform_Teleportation", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SetDynamicDoesntDropTransform_Teleportation, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 8.0f);
					});

				It("SetDynamicReplicates", [this](){
					TestPropertyReplication<verse::has_dynamics>(
						{ true, false },
						&verse::has_dynamics::GetDynamic,
						&verse::has_dynamics::SetDynamic);
					});

				// UE-382289: live edit writes the local transform with no setter, then applies it with ApplyWrittenLocalTransform
				It("LiveEditedTransformMovesDynamicBody", [this]()
					{
						verse::test_physics_sphere_mesh_component* SphereMesh = nullptr;
						verse::transform_component* SphereTransform = nullptr;
						const FVector StartLocation(-500.0, 400.0, 0.0);
						{
							SERVER_SCOPE();
							SphereMesh = SpawnServerSphere();
							ENTITY_REQUIRES(SphereMesh != nullptr);
							SphereTransform = SphereMesh->GetEntity()->GetComponentByType<verse::transform_component>();
							ENTITY_TEST_NOT_NULL(TEXT("Unable to get sphere transform on server"), SphereTransform);
							SphereTransform->SetLocalFTransform(FTransform(StartLocation));
							TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetDynamic(verse::FExecutionContext::GetActiveContext(), true);
						}

						// Falling first: a body left at its old pose would drag the entity back down after the edit
						TestWorld->TickAll(5);

						const FTransform Written(FQuat(FVector::UpVector, FMath::DegreesToRadians(45.0)), FVector(300.0, 200.0, 1000.0), FVector(3.0, 3.0, 3.0));
						{
							SERVER_SCOPE();
							ENTITY_TEST_SMALLER_THAN(TEXT("Setup: the dynamic sphere falls"), SphereTransform->GetGlobalFTransform().GetLocation().Z, StartLocation.Z);
							FEntityTestHelpers::WriteLocalTransformProperty(*this, SphereTransform, Written);
							SphereTransform->ApplyWrittenLocalTransform();
							ENTITY_TEST_TRUE(TEXT("The entity takes the written transform"), SphereTransform->GetGlobalFTransform().Equals(Written));
						}

						TestWorld->TickAll();

						double EditedZ = 0.0;
						{
							SERVER_SCOPE();
							const FTransform Edited = SphereTransform->GetGlobalFTransform();
							EditedZ = Edited.GetLocation().Z;
							// The body starts from rest at the written location, so one tick of falling moves it a few units at most
							TestTrue(FString::Printf(TEXT("The body moves to the written location, not by it (written %s, now %s)"), *Written.GetLocation().ToString(), *Edited.GetLocation().ToString()),
								Edited.GetLocation().Equals(Written.GetLocation(), 10.0));
							TestTrue(FString::Printf(TEXT("The body takes the written rotation (written %s, now %s)"), *Written.GetRotation().ToString(), *Edited.GetRotation().ToString()),
								Edited.GetRotation().Equals(Written.GetRotation(), 0.01));
							const verse::FVerseRigidBody* Body = SphereMesh->GetVerseRigidBody();
							ENTITY_TEST_NOT_NULL(TEXT("Unable to get sphere rigid body on server"), Body);
							TestTrue(FString::Printf(TEXT("The collision takes the written scale (now %s)"), *Body->GetBodyInstance().Scale3D.ToString()),
								Body->GetBodyInstance().Scale3D.Equals(Written.GetScale3D(), 0.01));
						}

						TestWorld->TickAll(10);

						{
							SERVER_SCOPE();
							ENTITY_TEST_TRUE(TEXT("The sphere stays dynamic"), TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->GetDynamic(verse::FExecutionContext::GetActiveContext()).Get(false));
							const FVector Fallen = SphereTransform->GetGlobalFTransform().GetLocation();
							// Straight down from the written location: a body pulled back to its pose before the edit would also be lower, but off in X and Y
							TestTrue(FString::Printf(TEXT("The sphere keeps falling from the written location (written %s, now %s)"), *Written.GetLocation().ToString(), *Fallen.ToString()),
								Fallen.Z < EditedZ
								&& FMath::IsNearlyEqual(Fallen.X, Written.GetLocation().X, 10.0)
								&& FMath::IsNearlyEqual(Fallen.Y, Written.GetLocation().Y, 10.0));
						}
					});

				// Disabled until networked motion is submitted
#if false
				It("MotionReplicates", [this]()
					{
						verse::entity* ServerSphereEntity = nullptr;
						verse::entity* ClientSphereEntity = nullptr;
						verse::test_physics_sphere_mesh_component* ServerSphereMesh = nullptr;
						verse::test_physics_sphere_mesh_component* ClientSphereMesh = nullptr;
						verse::transform_component* ServerSphereTransform = nullptr;
						verse::transform_component* ClientSphereTransform = nullptr;

						{
							SERVER_SCOPE();

							auto SphereScale = TOptional<FVVector3>();
							auto SphereTranslation = FVVector3{ 0.0, 0.0, 0.0 };
							auto SphereContent = ServerTestPhysicsComponent->Init_Sphere(verse::FExecutionContext::GetActiveContext(), ServerSimulationEntity, SphereTranslation, SphereScale);
							ENTITY_TEST_TRUE(TEXT("Init_Sphere runtime error"), SphereContent.IsSet());

							ServerSphereMesh = Cast<verse::test_physics_sphere_mesh_component>(SphereContent->Get());
							ENTITY_TEST_NOT_NULL(TEXT("Unable to create sphere mesh on server"), ServerSphereMesh);

							ServerSphereEntity = ServerSphereMesh->GetEntity();
							ENTITY_TEST_NOT_NULL(TEXT("Unable to create sphere entity on server"), ServerSphereEntity);

							ServerSphereTransform = ServerSphereEntity->GetComponentByType<verse::transform_component>();
							ENTITY_TEST_NOT_NULL(TEXT("Unable to get sphere transform on server"), ServerSphereTransform);
						}

						TestWorld->TickAll();

						{
							CLIENT_SCOPE();

							ClientSphereEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerSphereEntity, ClientId));
							ENTITY_TEST_NOT_NULL(TEXT("Unable to find sphere entity on client"), ClientSphereEntity);

							ClientSphereMesh = ClientSphereEntity->GetComponentByType<verse::test_physics_sphere_mesh_component>();
							ENTITY_TEST_NOT_NULL(TEXT("Unable to find sphere mesh on client"), ClientSphereMesh);

							ClientSphereTransform = ClientSphereEntity->GetComponentByType<verse::transform_component>();
							ENTITY_TEST_NOT_NULL(TEXT("Unable to get sphere transform on client"), ClientSphereTransform);
						}

						TestWorld->TickAll();

						{
							SERVER_SCOPE();

							TInterfaceInstance<verse::has_dynamics>(ServerSphereMesh->Body)->SetDynamic(verse::FExecutionContext::GetActiveContext(), true);
						}

						TestWorld->TickAll(5);

						auto ServerSphereStartTranslation = FVector{ 0.0, 0.0, 0.0 };
						auto ClientSphereStartTranslation = FVector{ 0.0, 0.0, 0.0 };
						auto ServerSphereTranslation = FVector{ 0.0, 0.0, 0.0 };
						auto ClientSphereTranslation = FVector{ 0.0, 0.0, 0.0 };
						auto ServerSphereVelocity = FVVector3{ 0.0, 0.0, 0.0 };
						auto ClientSphereVelocity = FVVector3{ 0.0, 0.0, 0.0 };

						{
							SERVER_SCOPE();

							auto GetVelocityResult = TInterfaceInstance<verse::has_dynamics>(ServerSphereMesh->Body)->GetLinearVelocity(verse::FExecutionContext::GetActiveContext(), ServerSphereVelocity);
							ServerSphereTranslation = ServerSphereTransform->GetGlobalFTransform().GetTranslation();

							ENTITY_TEST_TRUE(TEXT("Server didn't see ball fall"), ServerSphereTranslation != ServerSphereStartTranslation);
							ENTITY_TEST_TRUE(TEXT("Server GetLinearVelocity failed"), GetVelocityResult == EVerseNativeCallResult::Valid);
						}

						{
							CLIENT_SCOPE();

							auto GetVelocityResult = TInterfaceInstance<verse::has_dynamics>(ClientSphereMesh->Body)->GetLinearVelocity(verse::FExecutionContext::GetActiveContext(), ClientSphereVelocity);
							ClientSphereTranslation = ClientSphereTransform->GetGlobalFTransform().GetTranslation();

							ENTITY_TEST_TRUE(TEXT("Client didn't see ball fall"), ClientSphereTranslation != ClientSphereStartTranslation);
							ENTITY_TEST_TRUE(TEXT("Client GetLinearVelocity failed"), GetVelocityResult == EVerseNativeCallResult::Valid);
						}

						ENTITY_TEST_TRUE(TEXT(""), ServerSphereVelocity == ClientSphereVelocity);
						ENTITY_TEST_TRUE(TEXT(""), ServerSphereTranslation == ClientSphereTranslation);
					});
#endif

				It("ApplyLinearImpulse", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_ApplyLinearImpulse, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 1.0f);
					});

				It("LUF", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_LUF, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 40.0f);
					});

				It("SetLinearVelocity_NonFinite", [this]()
					{
						SERVER_SCOPE();

						// One warning for each entry of NonFiniteTestVectors in SceneGraphPhysicsTests.native.verse
						AddExpectedMessage(TEXT("SetLinearVelocity on '.*' rejected the input"), ELogVerbosity::Warning,
							EAutomationExpectedMessageFlags::Contains, 6);

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SetLinearVelocity_NonFinite, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 1.0f);
					});

				It("SetAngularVelocity_NonFinite", [this]()
					{
						SERVER_SCOPE();

						// One warning for each entry of NonFiniteTestVectors in SceneGraphPhysicsTests.native.verse
						AddExpectedMessage(TEXT("SetAngularVelocity on '.*' rejected the input"), ELogVerbosity::Warning,
							EAutomationExpectedMessageFlags::Contains, 6);

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SetAngularVelocity_NonFinite, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 1.0f);
					});

				It("ApplyLinearImpulse_NonFinite", [this]()
					{
						SERVER_SCOPE();

						// One warning for each entry of NonFiniteTestVectors in SceneGraphPhysicsTests.native.verse
						AddExpectedMessage(TEXT("ApplyLinearImpulse on '.*' rejected the input"), ELogVerbosity::Warning,
							EAutomationExpectedMessageFlags::Contains, 6);

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_ApplyLinearImpulse_NonFinite, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 5.0f);
					});

				It("ApplyAngularImpulse_NonFinite", [this]()
					{
						SERVER_SCOPE();

						// One warning for each entry of NonFiniteTestVectors in SceneGraphPhysicsTests.native.verse
						AddExpectedMessage(TEXT("ApplyAngularImpulse on '.*' rejected the input"), ELogVerbosity::Warning,
							EAutomationExpectedMessageFlags::Contains, 6);

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_ApplyAngularImpulse_NonFinite, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 5.0f);
					});

				It("ApplyForce_NonFinite", [this]()
					{
						SERVER_SCOPE();

						// One warning for each entry of NonFiniteTestVectors in SceneGraphPhysicsTests.native.verse
						AddExpectedMessage(TEXT("ApplyForce on '.*' rejected the input"), ELogVerbosity::Warning,
							EAutomationExpectedMessageFlags::Contains, 6);

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_ApplyForce_NonFinite, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 5.0f);
					});

				It("ApplyTorque_NonFinite", [this]()
					{
						SERVER_SCOPE();

						// One warning for each entry of NonFiniteTestVectors in SceneGraphPhysicsTests.native.verse
						AddExpectedMessage(TEXT("ApplyTorque on '.*' rejected the input"), ELogVerbosity::Warning,
							EAutomationExpectedMessageFlags::Contains, 6);

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_ApplyTorque_NonFinite, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 5.0f);
					});

				It("Getters_NoBody", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_Getters_NoBody, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 1.0f);
					});

				It("Getters_SingleBody", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_Getters_SingleBody, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 1.0f);
					});

				It("KinematicBodyIgnoresMotionChanges", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_KinematicBodyIgnoresMotionChanges, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("ApplyLinearImpulseAtPosition", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_ApplyLinearImpulseAtPosition, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("ApplyForceAtPosition", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_ApplyForceAtPosition, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("GetVelocityAtPosition", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_GetVelocityAtPosition, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 1.0f);
					});

				It("ApplyLinearImpulseAtPosition_NonFinite", [this]()
					{
						SERVER_SCOPE();

						// Two warnings for each entry of NonFiniteTestVectors in SceneGraphPhysicsTests.native.verse: one
						// with the entry as the impulse, and one with the entry as the position
						AddExpectedMessage(TEXT("ApplyLinearImpulseAtPosition on '.*' rejected the input"),
							ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 12);

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_ApplyLinearImpulseAtPosition_NonFinite, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 10.0f);
					});

				It("ApplyForceAtPosition_NonFinite", [this]()
					{
						SERVER_SCOPE();

						// Two warnings for each entry of NonFiniteTestVectors in SceneGraphPhysicsTests.native.verse: one
						// with the entry as the force, and one with the entry as the position
						AddExpectedMessage(TEXT("ApplyForceAtPosition on '.*' rejected the input"),
							ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 12);

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_ApplyForceAtPosition_NonFinite, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 10.0f);
					});

				It("MaxLinearVelocity", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_MaxLinearVelocity, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("MaxAngularVelocityLimit", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_MaxAngularVelocityLimit, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("MaxVelocity_Rejected", [this]()
					{
						SERVER_SCOPE();

						// One warning for each invalid value (two negative values and NaN) that the test passes to each
						// setter
						AddExpectedMessage(TEXT("SetMaxLinearVelocity on '.*' rejected the input"),
							ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);
						AddExpectedMessage(TEXT("SetMaxAngularVelocity on '.*' rejected the input"),
							ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 3);

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_MaxVelocity_Rejected, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 1.0f);
					});

				It("GetCenterOfMassPosition", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_GetCenterOfMassPosition, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 1.0f);
					});

				It("SetDynamic_CollidableAndQueryable", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SetDynamic_CollidableAndQueryable, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("SetDynamic_CollidableOnly", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SetDynamic_CollidableOnly, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("SetDynamic_QueryableOnly", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SetDynamic_QueryableOnly, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("SetDynamic_NoCollision", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SetDynamic_NoCollision, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("SetDynamic_QueryableOnly_FlagsAfter", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SetDynamic_QueryableOnly_FlagsAfter, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("SetDynamic_NoCollision_FlagsAfter", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SetDynamic_NoCollision_FlagsAfter, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("Mass_CollidableOnly", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_Mass_CollidableOnly, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("Mass_QueryableOnly", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_Mass_QueryableOnly, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("Mass_NoCollision", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_Mass_NoCollision, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 2.0f);
					});

				It("NoPhysicsBody_UntilDynamic", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_NoPhysicsBody_UntilDynamic, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 1.0f);
					});

				It("NoPhysicsBody_UntilCollidable", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_NoPhysicsBody_UntilCollidable, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 1.0f);
					});
			});

		// Server bodies were kept awake forever before SceneGraph.Physics.DynamicPartsNeverSleep existed.
		Describe("sleep", [this]()
			{
				It("DynamicPartAtRestSleeps_ServerAndClient", [this]()
					{
						IConsoleVariable* NeverSleepConsoleVariable = FindNeverSleepConsoleVariable();
						if (NeverSleepConsoleVariable == nullptr)
						{
							return;
						}
						const int32 PreviousNeverSleep = NeverSleepConsoleVariable->GetInt();
						ON_SCOPE_EXIT{ NeverSleepConsoleVariable->SetWithCurrentPriority(PreviousNeverSleep); };
						NeverSleepConsoleVariable->SetWithCurrentPriority(0);

						verse::test_physics_sphere_mesh_component* ServerSphereMesh = nullptr;
						{
							SERVER_SCOPE();
							ServerSphereMesh = SpawnRestingDynamicServerSphere();
						}
						if (ServerSphereMesh == nullptr)
						{
							return;
						}

						// The default physics material's sleep counter is a handful of frames; the budget leaves room for the
						// replicated dynamic state to reach the client and its body to settle too.
						const bool bServerSlept = TestWorld->TickAllUntil([ServerSphereMesh]() { return IsMeshBodySleeping(ServerSphereMesh); }, 0.0166f, 120);
						TestTrue(TEXT("A dynamic sphere at rest should sleep on the server"), bServerSlept);

						verse::test_physics_sphere_mesh_component* ClientSphereMesh = FindClientSphere(ServerSphereMesh);
						if (ClientSphereMesh == nullptr)
						{
							return;
						}

						// The client body at rest sleeps by its own material too, so the received state is checked as well:
						// the server must keep sending while asleep, with the sleeping flag set.
						const bool bClientSlept = TestWorld->TickAllUntil([ClientSphereMesh]() { return IsMeshBodySleeping(ClientSphereMesh); }, 0.0166f, 120);
						TestTrue(TEXT("The client sphere should sleep"), bClientSlept);

						const bool bClientReceivedSleep = TestWorld->TickAllUntil([ClientSphereMesh]() { return HasClientReceivedSleepingState(ClientSphereMesh); }, 0.0166f, 30);
						TestTrue(TEXT("The client should receive the server's sleeping state"), bClientReceivedSleep);

						// The sleeping states that keep arriving must not wake the client body again.
						TestWorld->TickAll(30);
						TestTrue(TEXT("The client sphere should stay asleep while sleeping states arrive"), IsMeshBodySleeping(ClientSphereMesh));
					});

				It("DynamicPartsNeverSleep_KeepsBodiesAwake", [this]()
					{
						IConsoleVariable* NeverSleepConsoleVariable = FindNeverSleepConsoleVariable();
						if (NeverSleepConsoleVariable == nullptr)
						{
							return;
						}
						const int32 PreviousNeverSleep = NeverSleepConsoleVariable->GetInt();
						ON_SCOPE_EXIT{ NeverSleepConsoleVariable->SetWithCurrentPriority(PreviousNeverSleep); };
						NeverSleepConsoleVariable->SetWithCurrentPriority(1);

						verse::test_physics_sphere_mesh_component* ServerSphereMesh = nullptr;
						{
							SERVER_SCOPE();
							ServerSphereMesh = SpawnRestingDynamicServerSphere();
						}
						if (ServerSphereMesh == nullptr)
						{
							return;
						}

						TestWorld->TickAll(60);
						TestTrue(TEXT("A never-sleep sphere at rest should stay awake on the server"), IsMeshBodyAwakeAndDynamic(ServerSphereMesh));

						verse::test_physics_sphere_mesh_component* ClientSphereMesh = FindClientSphere(ServerSphereMesh);
						if (ClientSphereMesh == nullptr)
						{
							return;
						}
						TestTrue(TEXT("A never-sleep sphere at rest should stay awake on the client"), IsMeshBodyAwakeAndDynamic(ClientSphereMesh));
						// Awake alone could come from the server's corrections; the client body must carry the type itself.
						TestTrue(TEXT("The client body should carry NeverSleep"), GetClientSleepType(ClientSphereMesh) == Eue_phys_sleep_type::NeverSleep);

						// A CCD toggle pushes the game-thread property group that carries the sleep type. A sleep type
						// written only on the physics thread would be lost here.
						{
							SERVER_SCOPE();
							TInterfaceInstance<verse::has_ue_physics_properties>(ServerSphereMesh->Body)->SetUseCCD(verse::FExecutionContext::GetActiveContext(), true);
						}

						TestWorld->TickAll(60);
						TestTrue(TEXT("A never-sleep sphere should stay awake after a property push"), IsMeshBodyAwakeAndDynamic(ServerSphereMesh));
					});

				It("CreatorSleepTypeWinsOverDefault", [this]()
					{
						IConsoleVariable* NeverSleepConsoleVariable = FindNeverSleepConsoleVariable();
						if (NeverSleepConsoleVariable == nullptr)
						{
							return;
						}
						const int32 PreviousNeverSleep = NeverSleepConsoleVariable->GetInt();
						ON_SCOPE_EXIT{ NeverSleepConsoleVariable->SetWithCurrentPriority(PreviousNeverSleep); };
						NeverSleepConsoleVariable->SetWithCurrentPriority(1);

						verse::test_physics_sphere_mesh_component* ServerSphereMesh = nullptr;
						{
							SERVER_SCOPE();
							ServerSphereMesh = SpawnServerSphere();
							if (ServerSphereMesh != nullptr)
							{
								// Set before the body becomes dynamic, so the body's default write comes after it and must lose.
								TInterfaceInstance<verse::has_ue_physics_properties>(ServerSphereMesh->Body)->SetSleepType(verse::FExecutionContext::GetActiveContext(), Eue_phys_sleep_type::MaterialSleep);
								TInterfaceInstance<verse::has_dynamics>(ServerSphereMesh->Body)->SetDynamic(verse::FExecutionContext::GetActiveContext(), true);
								TInterfaceInstance<verse::has_ue_physics_properties>(ServerSphereMesh->Body)->SetGravityEnabled(verse::FExecutionContext::GetActiveContext(), false);
							}
						}
						if (ServerSphereMesh == nullptr)
						{
							return;
						}

						const bool bServerSlept = TestWorld->TickAllUntil([ServerSphereMesh]() { return IsMeshBodySleeping(ServerSphereMesh); }, 0.0166f, 120);
						TestTrue(TEXT("An explicit MaterialSleep should win over the never-sleep default on the server"), bServerSlept);

						verse::test_physics_sphere_mesh_component* ClientSphereMesh = FindClientSphere(ServerSphereMesh);
						if (ClientSphereMesh == nullptr)
						{
							return;
						}

						const bool bClientSlept = TestWorld->TickAllUntil([ClientSphereMesh]() { return IsMeshBodySleeping(ClientSphereMesh); }, 0.0166f, 120);
						TestTrue(TEXT("An explicit MaterialSleep should reach the client and let its body sleep"), bClientSlept);
						// Sleep alone could come from the server's sleeping state; the client body must carry the explicit type.
						TestTrue(TEXT("The client body should carry the explicit MaterialSleep"), GetClientSleepType(ClientSphereMesh) == Eue_phys_sleep_type::MaterialSleep);
					});
			});

		Describe("has_collision", [this]()
			{
				It("CollisionEvents", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_CollisionEvents, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("SameFrameMoveVisibleToOverlapQuery", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SameFrameMoveVisibleToOverlapQuery, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("SameFrameMoveVisibleToSweepQuery", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SameFrameMoveVisibleToSweepQuery, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("SameFrameAddVisibleToOverlapQuery", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SameFrameAddVisibleToOverlapQuery, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("SameFrameAddVisibleToSweepQuery", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SameFrameAddVisibleToSweepQuery, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("SameFrameAddedChildVisibleToOverlapQuery", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SameFrameAddedChildVisibleToOverlapQuery, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("SameFrameRemoveVisibleToOverlapQuery", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SameFrameRemoveVisibleToOverlapQuery, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("SameFrameRemoveVisibleToSweepQuery", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SameFrameRemoveVisibleToSweepQuery, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("FindOverlapHits_UsesQueryScale", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindOverlapHits_UsesQueryScale, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("FindOverlapHits_QueryScaleReplacesEntityScale", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindOverlapHits_QueryScaleReplacesEntityScale, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("FindSweepHits_UsesQueryScale", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindSweepHits_UsesQueryScale, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("OverlapRigidBody_KeepsBodyTransformRelativeToOwner", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_OverlapRigidBody_KeepsBodyTransformRelativeToOwner, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("FindOverlapHits_VolumeUsesQueryScale", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindOverlapHits_VolumeUsesQueryScale, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("FindOverlapHits_BoxVolumeUsesExtentsAlongLeft", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindOverlapHits_BoxVolumeUsesExtentsAlongLeft, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("FindOverlapHits_CapsuleVolumeUsesQueryScale", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindOverlapHits_CapsuleVolumeUsesQueryScale, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("FindOverlapHits_CapsuleVolumeRadiusScaleKeepsHalfHeight", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindOverlapHits_CapsuleVolumeRadiusScaleKeepsHalfHeight, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("FindOverlapHits_CapsuleVolumeLengthExcludesEndCaps", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindOverlapHits_CapsuleVolumeLengthExcludesEndCaps, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("FindSweepHits_VolumeUsesQueryScale", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindSweepHits_VolumeUsesQueryScale, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("FindOverlapHits_NonUniformEntityScale", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindOverlapHits_NonUniformEntityScale, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("EntityScaleChange_ScalesSphereBody", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_EntityScaleChange_ScalesSphereBody, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("EntityScaleChange_ScalesCubeBody", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_EntityScaleChange_ScalesCubeBody, true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 4.0f);
					});

				It("StationaryListenerIgnoresSameFrameAddedAndMovedMover", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_StationaryListenerIgnoresSameFrameAddedAndMovedMover, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 6.0f);
					});

				It("OverlapListenerIgnoresSameFrameAddedAndMovedMover", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_OverlapListenerIgnoresSameFrameAddedAndMovedMover, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 6.0f);
					});

				It("MoverSeesOwnSameFrameAddedExit", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_MoverSeesOwnSameFrameAddedExit, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 6.0f);
					});

				It("StationaryListenerSeesPlacedMoverExit", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_StationaryListenerSeesPlacedMoverExit, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 6.0f);
					});

				It("LateListenerSeesPlacedMoverExit", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_LateListenerSeesPlacedMoverExit, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 6.0f);
					});

				// These three had no spec entry, so they had never run in automation despite being
				// live tests. Their bodies wait on a cond_rest_timeout of 5s, hence the longer budgets.
				It("AssociationNOOP", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_AssociationNOOP, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 5.0f);
					});

				It("CollisionEventMeshPartFiltering", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_CollisionEventMeshPartFiltering, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 8.0f);
					});

				It("CollisionEventNOOP", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_CollisionEventNOOP, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 8.0f);
					});

				It("OverlapEnteredEventFires", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_OverlapEnteredEventFires, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("OverlapExitedEventFires", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_OverlapExitedEventFires, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("OverlapPerMeshPartScoping", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_OverlapPerMeshPartScoping, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 5.0f);
					});

				It("OverlapHitPayload", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_OverlapHitPayload, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("FindOverlapHits_MeshParts", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindOverlapHits_MeshParts, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("FindOverlapHits_DynamicMeshPart_Single", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindOverlapHits_DynamicMeshPart_Single, /*bDoCleanup=*/ true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 15.0f);
					});

				It("FindOverlapHits_DynamicMeshParts_Multiple", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindOverlapHits_DynamicMeshParts_Multiple, /*bDoCleanup=*/ true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 15.0f);
					});

				It("FindOverlapHits_DynamicMeshPart_AfterRemoval", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindOverlapHits_DynamicMeshPart_AfterRemoval, /*bDoCleanup=*/ true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 15.0f);
					});

				It("CollisionEventsStopAfterRemoveFromParent", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_CollisionEventsStopAfterRemoveFromParent, /*bDoCleanup=*/ true, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 15.0f);
					});

				// UE-382969: the far end of a contact may be an actor with no entity. Two static cubes 60 apart
				// are spawned here; the Verse side drops a sphere into the gap and checks what the events report.
				It("CollisionEvents_ActorTarget", [this]()
					{
						SERVER_SCOPE();

						UWorld* World = ServerContext.World;
						UStaticMesh* CubeMesh = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
						if (!TestNotNull(TEXT("The cube mesh should load"), CubeMesh))
						{
							return;
						}
						FStaticMeshCompilingManager::Get().FinishAllCompilation();

						// Set up before registration, since a registered static component refuses a new mesh.
						auto SpawnStaticCube = [World, CubeMesh](const FVVector3& Location) -> AActor*
						{
							AActor* CubeActor = World->SpawnActor<AActor>();
							if (CubeActor == nullptr)
							{
								return nullptr;
							}
							UStaticMeshComponent* CubeComponent = NewObject<UStaticMeshComponent>(CubeActor, NAME_None, RF_Transient);
							CubeComponent->SetStaticMesh(CubeMesh);
							CubeComponent->SetMobility(EComponentMobility::Static);
							CubeComponent->SetRelativeLocation(VerseSpatialMath::ToFVector(Location));
							CubeActor->SetRootComponent(CubeComponent);
							CubeComponent->RegisterComponent();
							return CubeActor;
						};

						// The Verse test places its sphere relative to this origin, between the two cubes.
						const FVVector3 TestOrigin{ 0.0, 0.0, 0.0 };
						FVVector3 RightCubeOrigin = TestOrigin;
						RightCubeOrigin.Left += 160.0;
						AActor* LeftCube = SpawnStaticCube(TestOrigin);
						AActor* RightCube = SpawnStaticCube(RightCubeOrigin);
						ON_SCOPE_EXIT
						{
							for (AActor* CubeActor : { LeftCube, RightCube })
							{
								if (CubeActor != nullptr)
								{
									CubeActor->Destroy();
								}
							}
						};
						if (!TestNotNull(TEXT("The left cube actor should spawn"), LeftCube) || !TestNotNull(TEXT("The right cube actor should spawn"), RightCube))
						{
							return;
						}

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_CollisionEvents_ActorTarget, /*bDoCleanup=*/ true, TOptional<FVVector3>(TestOrigin));
						TEST_PHYS_TASK(Task, 15.0f);
					});

				It("FindSweepHits_MeshParts", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_FindSweepHits_MeshParts, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				// Longer budget than the static sweep cases: two cubes have to fall and settle first.
				It("FindSweepHits_DynamicMeshParts", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_FindSweepHits_DynamicMeshParts(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 30.0f);
					});

				It("SourceMeshPart_UnsetForComponentQuery", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_SourceMeshPart_UnsetForComponentQuery(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("SourceMeshPart_SetForMeshPartOverlapEvent", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_SourceMeshPart_SetForMeshPartOverlapEvent(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("SourceMeshPart_SetForMeshPartCollisionEvent", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_SourceMeshPart_SetForMeshPartCollisionEvent(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 5.0f);
					});

				It("SourceMeshPart_UnsetForMeshComponentCollisionEvent", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_SourceMeshPart_UnsetForMeshComponentCollisionEvent(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 5.0f);
					});

				It("TargetMeshPart_UnsetForOverlapQuery", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_TargetMeshPart_UnsetForOverlapQuery(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("TargetMeshParts_MultipleHits", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_TargetMeshParts_MultipleHits(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("TargetMeshPart_CollisionExitIsPerPart", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_TargetMeshPart_CollisionExitIsPerPart(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 8.0f);
					});

				// GC reaches retained overlap_hits' handles only through reflection; pins that VNI reflects them.
				It("OverlapHitReflectsMeshHitProperties", [this]()
					{
						const UStruct* OverlapHitStruct = StaticStruct<verse::overlap_hit>();
						ENTITY_TEST_NOT_NULL(TEXT("overlap_hit has no reflected UStruct"), OverlapHitStruct);

						int32 NumMeshHitObjectProperties = 0;
						TStringBuilder<512> FoundProperties;
						for (const FProperty* Property = OverlapHitStruct->PropertyLink; Property != nullptr; Property = Property->PropertyLinkNext)
						{
							FoundProperties << Property->GetName() << TEXT(" ");
							// Reflected names come from the Verse fields in CollisionQuery.native.verse, which are
							// SourceMeshHandle/TargetMeshHandle (renamed from SourceMeshPart/TargetMeshPart), so this
							// matches both mesh_part_handle properties.
							if (Property->IsA<FObjectPropertyBase>() && Property->GetName().Contains(TEXT("MeshHandle")))
							{
								++NumMeshHitObjectProperties;
							}
						}

						// SourceMeshHandle and TargetMeshHandle.
						TestEqual(*FString::Printf(TEXT("overlap_hit should reflect 2 mesh_part_handle object properties. Found: %s"), FoundProperties.ToString()), NumMeshHitObjectProperties, 2);
					});

				// With SceneGraph.GenerateMeshHits off, all hits share one dummy handle and allocate none once warm.
				It("SharedMeshHitWhenGenerationDisabled", [this]()
					{
						SERVER_SCOPE();

						// Handles are opaque natively, so read them through reflection.
						TArray<const FObjectPropertyBase*> MeshHitProperties;
						const UStruct* CollisionHitStruct = StaticStruct<verse::collision_hit>();
						ENTITY_TEST_NOT_NULL(TEXT("collision_hit has no reflected UStruct"), CollisionHitStruct);
						for (const FProperty* Property = CollisionHitStruct->PropertyLink; Property != nullptr; Property = Property->PropertyLinkNext)
						{
							const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property);
							// Reflected names come from the Verse fields in CollisionQuery.native.verse, which are
							// SourceMeshHandle/TargetMeshHandle (renamed from SourceMeshPart/TargetMeshPart), so this
							// matches both mesh_part_handle properties.
							if (ObjectProperty != nullptr && Property->GetName().Contains(TEXT("MeshHandle")))
							{
								MeshHitProperties.Add(ObjectProperty);
							}
						}
						ENTITY_TEST_TRUE(TEXT("collision_hit should reflect 2 mesh_part_handle object properties"), MeshHitProperties.Num() == 2);

						verse::transform_component* SourceComponent = UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::transform_component>(ServerEntity.Entity);
						ENTITY_TEST_NOT_NULL(TEXT("Unable to create source transform_component"), SourceComponent);
						verse::component* TargetComponent = ServerEntity.ReplicationComponent;
						ENTITY_TEST_NOT_NULL(TEXT("Unable to find target component"), TargetComponent);

						verse::mesh_part_handle_data TargetMeshPartHandleData;
						TargetMeshPartHandleData.Entity = ServerEntity.Entity;

						verse::physics_scene_component* PhysicsSceneComponent = verse::physics_scene_component::GetForEntity(ServerEntity.Entity);
						ENTITY_TEST_NOT_NULL(TEXT("Unable to find physics_scene_component"), PhysicsSceneComponent);
						verse::FVersePhysicsScene* PhysicsScene = PhysicsSceneComponent->GetPhysicsScene();
						ENTITY_TEST_NOT_NULL(TEXT("physics_scene_component has no physics scene"), PhysicsScene);
						const verse::FHitPlaceholders HitPlaceholders = PhysicsScene->GetHitPlaceholders();

						// Every distinct mesh_part_handle across N hits and both ends of each.
						auto GatherMeshHits = [&](int32 NumHits, TSet<UObject*>& OutDistinct)
						{
							for (int32 HitIndex = 0; HitIndex < NumHits; ++HitIndex)
							{
								TOptional<verse::collision_hit> Hit = verse::MakeCollisionExitHit(SourceComponent, verse::FCollisionTargetKey{ verse::FCollisionTargetId{ TObjectKey<UObject>(TargetComponent), TObjectKey<UObject>(TargetComponent) }, TargetMeshPartHandleData }, HitPlaceholders);
								if (!Hit.IsSet())
								{
									AddError(TEXT("MakeCollisionExitHit returned nothing; the fixture is wrong, not the cvar"));
									return;
								}
								for (const FObjectPropertyBase* MeshHitProperty : MeshHitProperties)
								{
									OutDistinct.Add(MeshHitProperty->GetObjectPropertyValue_InContainer(&Hit.GetValue()));
								}
							}
						};

						IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("SceneGraph.GenerateMeshHits"));
						ENTITY_TEST_NOT_NULL(TEXT("SceneGraph.GenerateMeshHits is not registered"), CVar);
						// SetWithCurrentPriority: plain Set is ignored if the cvar was console-set.
						const bool bPreviousValue = CVar->GetBool();
						ON_SCOPE_EXIT{ CVar->SetWithCurrentPriority(bPreviousValue); };

						UClass* MeshHitClass = MeshHitProperties[0]->PropertyClass;
						ENTITY_TEST_NOT_NULL(TEXT("mesh_part_handle property has no PropertyClass"), MeshHitClass);

						constexpr int32 NumHits = 8;

						CVar->SetWithCurrentPriority(false);

						// Count from after a first batch, so any one-time setup stays out of the count.
						TSet<UObject*> SharedMeshHits;
						GatherMeshHits(NumHits, SharedMeshHits);

						TArray<UObject*> BeforeObjects;
						GetObjectsOfClass(MeshHitClass, BeforeObjects);
						GatherMeshHits(NumHits, SharedMeshHits);
						TArray<UObject*> AfterObjects;
						GetObjectsOfClass(MeshHitClass, AfterObjects);

						// Null-check first: an all-null set would also have one entry.
						TestFalse(TEXT("With generation off, the shared mesh_part_handle is not null"), SharedMeshHits.Contains(nullptr));
						TestEqual(TEXT("With generation off, every end of every hit shares one mesh_part_handle"), SharedMeshHits.Num(), 1);
						// Global count; drop this check if it proves noisy.
						TestEqual(TEXT("With generation off, no mesh_part_handle is allocated after the first"), AfterObjects.Num() - BeforeObjects.Num(), 0);

						// No forced GC: CollectGarbage here asserts in the entity registry.

						// With generation on, each end gets its own handle.
						CVar->SetWithCurrentPriority(true);
						TSet<UObject*> PerHitMeshHits;
						GatherMeshHits(NumHits, PerHitMeshHits);
						TestEqual(TEXT("With generation on, each end of each hit gets its own mesh_part_handle"), PerHitMeshHits.Num(), NumHits * MeshHitProperties.Num());
					});

				// Non-mesh ends must still be reported. In C++ because no Verse fixture can make a non-mesh end.
				It("NonMeshEndsAreReported", [this]()
					{
						SERVER_SCOPE();

						verse::transform_component* SourceComponent = UE::SceneGraphAPI::GetOrCreateTransientComponentByType<verse::transform_component>(ServerEntity.Entity);
						ENTITY_TEST_NOT_NULL(TEXT("Unable to create source transform_component"), SourceComponent);

						verse::component* TargetComponent = ServerEntity.ReplicationComponent;
						ENTITY_TEST_NOT_NULL(TEXT("Unable to find target component"), TargetComponent);

						// What a non-mesh end records: the entity, with mesh and mesh_part unset.
						verse::mesh_part_handle_data TargetMeshPartHandleData;
						TargetMeshPartHandleData.Entity = ServerEntity.Entity;

						verse::physics_scene_component* PhysicsSceneComponent = verse::physics_scene_component::GetForEntity(ServerEntity.Entity);
						ENTITY_TEST_NOT_NULL(TEXT("Unable to find physics_scene_component"), PhysicsSceneComponent);
						verse::FVersePhysicsScene* PhysicsScene = PhysicsSceneComponent->GetPhysicsScene();
						ENTITY_TEST_NOT_NULL(TEXT("physics_scene_component has no physics scene"), PhysicsScene);

						TOptional<verse::collision_hit> ExitHit = verse::MakeCollisionExitHit(SourceComponent, verse::FCollisionTargetKey{ verse::FCollisionTargetId{ TObjectKey<UObject>(TargetComponent), TObjectKey<UObject>(TargetComponent) }, TargetMeshPartHandleData }, PhysicsScene->GetHitPlaceholders());

						// The hit's target identity is only readable from Verse; the Verse tests cover it.
						TestTrue(TEXT("A collision exit between two non-mesh components should be reported"), ExitHit.IsSet());
						if (ExitHit.IsSet())
						{
							TestEqual(TEXT("A collision exit carries no contact points"), ExitHit->ContactPoints.Num(), 0);
						}
					});

				It("SetCollidableReplicates", [this]() {
					TestPropertyReplication<verse::has_collision>(
						{ true, false },
						&verse::has_collision::GetCollidable,
						&verse::has_collision::SetCollidable);
					});

				It("SetCollisionMaterialReplicates", [this]()
					{

						const verse::collision_material TestCollisionMaterial(/*StaticFriction=*/ 111.f, /*DynamicFriction=*/ 222.f, /*Restitution=*/ 333.f);

						TestPropertyReplication<verse::has_collision, verse::collision_material>(
							{ TestCollisionMaterial },
							&verse::has_collision::GetCollisionMaterial,
							&verse::has_collision::SetCollisionMaterial);
					});
				It("CollisionMaterial", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_UE_Collision_Material, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 5.0f);
					});
				It("CollisionMaterialPublicAPI", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_UE_Collision_Material_PublicAPI_Interaction, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 5.0f);
					});
			});

		// Construction and accessors only; access-denied paths can't be authored yet.
		Describe("Handles", [this]()
			{
				It("EntityHandle", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_Handles_EntityHandle(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("MakeEntityHandle", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_Handles_MakeEntityHandle(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("ComponentHandle", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_Handles_ComponentHandle(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("MeshPartHandle", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_Handles_MeshPartHandle(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("MakeMeshPartHandle", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_Handles_MakeMeshPartHandle(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("DummyMeshPartHandle", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_Handles_DummyMeshPartHandle(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("FromSweepQuery", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_Handles_FromSweepQuery(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 3.0f);
					});
			});

		// The Verse tests drive the public accessor the way a creator would; the native one asserts the value
		// reaches the rigid body and the collision settings fragment that navigation relevance is gated on.
		Describe("CanAffectNavigation", [this]()
			{
				It("SettableFromVerseAtRuntime", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_CanAffectNavigation(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("IsIndependentOfCollidableFromVerse", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_CanAffectNavigationIsIndependentOfCollidable(verse::FExecutionContext::GetActiveContext());
						TEST_PHYS_TASK(Task, 3.0f);
					});

				// The point of the flag: a toggle after the mesh is in the scene has to land on the rigid body and
				// be re-authored into the collision settings fragment, otherwise navigation never sees the change.
				It("ToggleReachesRigidBodyAndCollisionSettingsFragment", [this]()
					{
						SERVER_SCOPE();

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
						if (!TestNotNull(TEXT("Unable to create sphere mesh on server"), SphereMesh))
						{
							return;
						}

						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();
						if (!TestNotNull(TEXT("Sphere mesh has no rigid body"), RigidBody))
						{
							return;
						}

						ENTITY_TEST_TRUE(TEXT("CanAffectNavigation should default to true"), SphereMesh->CanAffectNavigation());
						ENTITY_TEST_TRUE(TEXT("Rigid body should default to affecting navigation"), RigidBody->GetCanAffectNavigation());
						ENTITY_TEST_EQUAL(TEXT("Collision settings fragment should default to affecting navigation"), GetFragmentCanAffectNavigation(SphereMesh), TOptional<bool>{true});

						SphereMesh->SetCanAffectNavigation(Eaccessor{}, false);

						ENTITY_TEST_FALSE(TEXT("CanAffectNavigation should be false"), SphereMesh->CanAffectNavigation());
						ENTITY_TEST_FALSE(TEXT("Rigid body should no longer affect navigation"), RigidBody->GetCanAffectNavigation());
						ENTITY_TEST_EQUAL(TEXT("Collision settings fragment should have been re-authored to false"), GetFragmentCanAffectNavigation(SphereMesh), TOptional<bool>{false});

						SphereMesh->SetCanAffectNavigation(Eaccessor{}, true);

						ENTITY_TEST_TRUE(TEXT("CanAffectNavigation should be true again"), SphereMesh->CanAffectNavigation());
						ENTITY_TEST_TRUE(TEXT("Rigid body should affect navigation again"), RigidBody->GetCanAffectNavigation());
						ENTITY_TEST_EQUAL(TEXT("Collision settings fragment should have been re-authored back to true"), GetFragmentCanAffectNavigation(SphereMesh), TOptional<bool>{true});
					});
			});

		// FMassNavigationRelevantFragment owns its element: released only through Release, when the fragment leaves the entity
		// or relevance is lost, never on a collision settings or mesh swap, which updates the element in place.
		Describe("NavigationElement", [this]()
			{
				It("CollidableToggleUpdatesTheElementInPlace", [this]()
					{
						SERVER_SCOPE();

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
						if (!TestNotNull(TEXT("Unable to create sphere mesh on server"), SphereMesh))
						{
							return;
						}

						verse::entity* Entity = SphereMesh->GetEntity();
						UWorld* World = ServerContext.World;

						// The sentinel below is refreshed by the throttled update path only.
						IConsoleVariable* ThrottleConsoleVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.navigation.ThrottleDirtyUpdates"));
						if (!TestNotNull(TEXT("mass.navigation.ThrottleDirtyUpdates should be registered"), ThrottleConsoleVariable))
						{
							return;
						}
						const bool bPreviousThrottle = ThrottleConsoleVariable->GetBool();
						ON_SCOPE_EXIT{ ThrottleConsoleVariable->SetWithCurrentPriority(bPreviousThrottle); };
						ThrottleConsoleVariable->SetWithCurrentPriority(true);

						// Registered by the producer rather than seeded, so the toggle has a real registration to preserve;
						// RequireNavigationRelevantSphere makes that first tick deterministic.
						if (!RequireNavigationRelevantSphere(Entity))
						{
							return;
						}
						TestWorld->TickAll();

						const FMassEntityView RegisteredView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						FMassNavigationRelevantFragment* RegisteredFragment = RegisteredView.IsValid()
							? RegisteredView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()
							: nullptr;
						const int32 NumElementsRegistered = CountRegisteredNavigationElements(World);
						TestNotNull(TEXT("The producer should have registered the relevant sphere"), RegisteredFragment);
						if (RegisteredFragment == nullptr || NumElementsRegistered == INDEX_NONE)
						{
							return;
						}
						const FNavigationElementHandle RegisteredHandle = RegisteredFragment->GetHandle();
						if (!TestTrue(TEXT("The producer should have registered a valid element"), RegisteredHandle.IsValid()))
						{
							return;
						}

						// The in-place update is observable through the throttle bookkeeping it refreshes.
						const FTransform SentinelTransform(FVector(12345.0, 0.0, 0.0));
						RegisteredFragment->LastDirtiedTransform = SentinelTransform;

						ResetEnsureState();
						FEnsureScope RepositoryEnsures(&IsNavigationRepositoryEnsure);

						// The writer raises CollisionSettingsChanged synchronously; the update processor consumes it on the next tick.
						SphereMesh->SetCollidable(Eaccessor{}, false);
						SphereMesh->SetCollidable(Eaccessor{}, true);
						TestWorld->TickAll();

						const FMassEntityView UpdatedView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						const FMassNavigationRelevantFragment* UpdatedFragment = UpdatedView.IsValid()
							? UpdatedView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()
							: nullptr;
						TestNotNull(TEXT("A settings change must keep the navigation fragment"), UpdatedFragment);
						if (UpdatedFragment == nullptr)
						{
							return;
						}
						TestTrue(TEXT("A settings change must keep the registered element"), UpdatedFragment->GetHandle() == RegisteredHandle);
						TestFalse(TEXT("A settings change must update the element in place"), UpdatedFragment->LastDirtiedTransform.Equals(SentinelTransform));
						TestEqual(TEXT("A settings change must register no other element"), CountRegisteredNavigationElements(World), NumElementsRegistered);
						TestEqual(TEXT("A settings change must not release or double-register"), RepositoryEnsures.GetCount(), 0);
					});

				// The signals a spawn raises are consumed before the navigation fragment is added at the stage's flush, so they update nothing.
				// An update for the spawn's TransformChanged would arm a settle check on the new element.
				// The test pins that outcome, not the order of the two processors in the stage.
				It("SpawnRegistersTheElementWithoutAnUpdate", [this]()
					{
						SERVER_SCOPE();

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
						if (!TestNotNull(TEXT("Unable to create sphere mesh on server"), SphereMesh))
						{
							return;
						}

						verse::entity* Entity = SphereMesh->GetEntity();

						// The settle check is armed by the throttled update path only.
						IConsoleVariable* ThrottleConsoleVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.navigation.ThrottleDirtyUpdates"));
						if (!TestNotNull(TEXT("mass.navigation.ThrottleDirtyUpdates should be registered"), ThrottleConsoleVariable))
						{
							return;
						}
						const bool bPreviousThrottle = ThrottleConsoleVariable->GetBool();
						ON_SCOPE_EXIT{ ThrottleConsoleVariable->SetWithCurrentPriority(bPreviousThrottle); };
						ThrottleConsoleVariable->SetWithCurrentPriority(true);

						if (!RequireNavigationRelevantSphere(Entity))
						{
							return;
						}
						// The server world runs the Mass end-of-frame pass at the end of its tick.
						TestWorld->TickAll();

						const FMassEntityView RegisteredView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						const FMassNavigationRelevantFragment* RegisteredFragment = RegisteredView.IsValid()
							? RegisteredView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()
							: nullptr;
						TestNotNull(TEXT("The producer should have registered the relevant sphere"), RegisteredFragment);
						if (RegisteredFragment == nullptr)
						{
							return;
						}
						TestTrue(TEXT("The producer should have registered a valid element"), RegisteredFragment->IsRegistered());
						TestFalse(TEXT("The spawn's signals must not update the new element"), RegisteredFragment->bSettleCheckScheduled);
					});

				// Only the motion hold-out defers a re-add to the settle check; an entity released for irrelevance that moved
				// earlier registers on the tick its settings make it relevant again.
				It("IrrelevanceReleaseAfterAMoveDoesNotHoldOutTheReAdd", [this]()
					{
						SERVER_SCOPE();

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
						if (!TestNotNull(TEXT("Unable to create sphere mesh on server"), SphereMesh))
						{
							return;
						}

						verse::entity* Entity = SphereMesh->GetEntity();
						UWorld* World = ServerContext.World;

						IConsoleVariable* ThrottleConsoleVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.navigation.ThrottleDirtyUpdates"));
						if (!TestNotNull(TEXT("mass.navigation.ThrottleDirtyUpdates should be registered"), ThrottleConsoleVariable))
						{
							return;
						}
						const bool bPreviousThrottle = ThrottleConsoleVariable->GetBool();
						ON_SCOPE_EXIT{ ThrottleConsoleVariable->SetWithCurrentPriority(bPreviousThrottle); };
						ThrottleConsoleVariable->SetWithCurrentPriority(true);

						if (!RequireNavigationRelevantSphere(Entity))
						{
							return;
						}
						TestWorld->TickAll();

						const FMassEntityView RegisteredView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						const FMassNavigationRelevantFragment* RegisteredFragment = RegisteredView.IsValid()
							? RegisteredView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()
							: nullptr;
						const int32 NumElementsRegistered = CountRegisteredNavigationElements(World);
						TestNotNull(TEXT("The producer should have registered the relevant sphere"), RegisteredFragment);
						if (RegisteredFragment == nullptr
							|| !TestTrue(TEXT("The producer should have registered a valid element"), RegisteredFragment->IsRegistered())
							|| NumElementsRegistered == INDEX_NONE)
						{
							return;
						}

						// A move arms the settle check; the irrelevance release then keeps the entity out with the check still in flight.
						UE::SceneGraphAPI::Mass::Signal(Entity, UE::Mass::Signals::TransformChanged);
						TestWorld->TickAll();
						SphereMesh->SetCanAffectNavigation(Eaccessor{}, false);
						TestWorld->TickAll();

						const FMassEntityView ReleasedView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						const FMassNavigationRelevantFragment* ReleasedFragment = ReleasedView.IsValid()
							? ReleasedView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()
							: nullptr;
						TestNotNull(TEXT("Becoming irrelevant must keep the navigation fragment"), ReleasedFragment);
						if (ReleasedFragment == nullptr
							|| !TestFalse(TEXT("Becoming irrelevant must release the element"), ReleasedFragment->IsRegistered())
							|| !TestTrue(TEXT("The settle check armed by the move must still be in flight"), ReleasedFragment->bSettleCheckScheduled))
						{
							return;
						}

						SphereMesh->SetCanAffectNavigation(Eaccessor{}, true);
						TestWorld->TickAll();

						const FMassEntityView ReAddedView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						const FMassNavigationRelevantFragment* ReAddedFragment = ReAddedView.IsValid()
							? ReAddedView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()
							: nullptr;
						TestNotNull(TEXT("Becoming relevant again must keep the navigation fragment"), ReAddedFragment);
						if (ReAddedFragment == nullptr)
						{
							return;
						}
						TestTrue(TEXT("Becoming relevant again must re-add the element without waiting for the settle check"), ReAddedFragment->IsRegistered());
						TestEqual(TEXT("Exactly one element is registered"), CountRegisteredNavigationElements(World), NumElementsRegistered);
					});

				It("SettingsChangeOnIrrelevantEntityUnregistersOnce", [this]()
					{
						SERVER_SCOPE();

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
						if (!TestNotNull(TEXT("Unable to create sphere mesh on server"), SphereMesh))
						{
							return;
						}

						verse::entity* Entity = SphereMesh->GetEntity();
						UWorld* World = ServerContext.World;

						// Off before the seeding: the registered state then reads as "was relevant, no longer is". The tick drains the
						// spawn's initialization signals, so only the settings change can reach the update processor afterwards.
						SphereMesh->SetCanAffectNavigation(Eaccessor{}, false);
						TestWorld->TickAll();

						const int32 NumElementsBeforeSeeding = CountRegisteredNavigationElements(World);
						if (NumElementsBeforeSeeding == INDEX_NONE || !SeedNavigationRegistration(Entity, World).IsValid())
						{
							return;
						}

						ResetEnsureState();
						FEnsureScope RepositoryEnsures(&IsNavigationRepositoryEnsure);

						// The writer raises CollisionSettingsChanged synchronously; the update processor consumes it on the next tick.
						SphereMesh->SetCollidable(Eaccessor{}, false);
						SphereMesh->SetCollidable(Eaccessor{}, true);
						TickUntilNavigationElementCount(World, NumElementsBeforeSeeding, /*MaxTicks*/ 3);

						const FMassEntityView UpdatedView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						const FMassNavigationRelevantFragment* UpdatedFragment = UpdatedView.IsValid()
							? UpdatedView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()
							: nullptr;
						TestNotNull(TEXT("A settings change must keep the navigation fragment"), UpdatedFragment);
						if (UpdatedFragment == nullptr)
						{
							return;
						}
						TestFalse(TEXT("An irrelevant entity must end up with no element"), UpdatedFragment->IsRegistered());
						TestEqual(TEXT("The seeded element must be released"), CountRegisteredNavigationElements(World), NumElementsBeforeSeeding);

						SphereMesh->SetCollidable(Eaccessor{}, false);
						SphereMesh->SetCollidable(Eaccessor{}, true);
						TestWorld->TickAll();
						TestWorld->TickAll();
						TestEqual(TEXT("Further settings changes must not release again"), RepositoryEnsures.GetCount(), 0);
						TestEqual(TEXT("Further settings changes must register nothing"), CountRegisteredNavigationElements(World), NumElementsBeforeSeeding);
					});

				It("SettingsChangeOnIrrelevantEntityRegistersInPlace", [this]()
					{
						SERVER_SCOPE();

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
						if (!TestNotNull(TEXT("Unable to create sphere mesh on server"), SphereMesh))
						{
							return;
						}

						verse::entity* Entity = SphereMesh->GetEntity();
						UWorld* World = ServerContext.World;

						// Not relevant when the producer first sees it, so it is tagged as evaluated without a fragment.
						SphereMesh->SetCanAffectNavigation(Eaccessor{}, false);
						FStaticMeshCompilingManager::Get().FinishAllCompilation();
						TestWorld->TickAll();

						const FMassEntityView EvaluatedView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						if (!TestTrue(TEXT("Sphere entity should have a Mass representation"), EvaluatedView.IsValid()))
						{
							return;
						}
						if (!TestTrue(TEXT("The producer should have evaluated the sphere"), EvaluatedView.HasTag<FMassNavigationEvaluatedTag>())
							|| !TestNull(TEXT("An irrelevant sphere should have no navigation fragment"), EvaluatedView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()))
						{
							return;
						}
						const int32 NumElementsBeforeChange = CountRegisteredNavigationElements(World);
						if (NumElementsBeforeChange == INDEX_NONE)
						{
							return;
						}

						// The writer raises CollisionSettingsChanged synchronously; the update processor consumes it on the next tick.
						SphereMesh->SetCanAffectNavigation(Eaccessor{}, true);
						TestWorld->TickAll();

						const FMassEntityView RegisteredView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						const FMassNavigationRelevantFragment* RegisteredFragment = RegisteredView.IsValid()
							? RegisteredView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()
							: nullptr;
						TestNotNull(TEXT("Becoming relevant must add the navigation fragment"), RegisteredFragment);
						if (RegisteredFragment == nullptr)
						{
							return;
						}
						TestTrue(TEXT("Becoming relevant must register an element"), RegisteredFragment->IsRegistered());
						TestTrue(TEXT("The entity stays evaluated, no producer round trip"), RegisteredView.HasTag<FMassNavigationEvaluatedTag>());
						TestEqual(TEXT("Exactly one element is registered"), CountRegisteredNavigationElements(World), NumElementsBeforeChange + 1);
					});

				// The collision settings swap is silent, so the body instance re-initialization request has to come from the
				// same signal the navigation update consumes.
				It("CollisionSettingsChangeRequestsBodyInstanceReInitialization", [this]()
					{
						SERVER_SCOPE();

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
						if (!TestNotNull(TEXT("Unable to create sphere mesh on server"), SphereMesh))
						{
							return;
						}

						verse::entity* Entity = SphereMesh->GetEntity();

						// The spawn's own collision settings authoring raises the signal too; drain it before seeding the tag.
						TestWorld->TickAll();
						UE::SceneGraphAPI::Mass::AddTag<FMassPhysicsBodyInstanceInitializedTag>(Entity);
						TestWorld->TickAll();

						const FMassEntityView TaggedView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						if (!TestTrue(TEXT("Sphere entity should have a Mass representation"), TaggedView.IsValid()))
						{
							return;
						}
						if (!TestTrue(TEXT("The body instance should read as initialized before the change"), TaggedView.HasTag<FMassPhysicsBodyInstanceInitializedTag>()))
						{
							return;
						}

						SphereMesh->SetCollidable(Eaccessor{}, false);
						TestWorld->TickAll();

						const FMassEntityView ChangedView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						if (!TestTrue(TEXT("Sphere entity should survive the change"), ChangedView.IsValid()))
						{
							return;
						}
						TestFalse(TEXT("A collision settings change must request a re-initialization"), ChangedView.HasTag<FMassPhysicsBodyInstanceInitializedTag>());
					});

				// Losing a relevance fragment drops the navigation fragment one phase later and the releaser frees its element.
				// No signal can interfere in between: the update processor requires all three relevance fragments.
				It("LosingCollisionSettingsReleasesOnce", [this]()
					{
						SERVER_SCOPE();

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
						if (!TestNotNull(TEXT("Unable to create sphere mesh on server"), SphereMesh))
						{
							return;
						}

						verse::entity* Entity = SphereMesh->GetEntity();
						UWorld* World = ServerContext.World;

						const int32 NumElementsBeforeSeeding = CountRegisteredNavigationElements(World);
						if (NumElementsBeforeSeeding == INDEX_NONE || !SeedNavigationRegistration(Entity, World).IsValid())
						{
							return;
						}

						ResetEnsureState();
						FEnsureScope RepositoryEnsures(&IsNavigationRepositoryEnsure);

						UE::SceneGraphAPI::Mass::RemoveConstFragmentToShare<FMassPhysicsCollisionSettingsFragment>(Entity);
						TestWorld->TickAll();

						const FMassEntityView FlushedView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						if (!TestTrue(TEXT("Sphere entity should survive the flush"), FlushedView.IsValid()))
						{
							return;
						}
						TestNull(TEXT("Losing the collision settings must drop the navigation fragment"), FlushedView.GetFragmentDataPtr<FMassNavigationRelevantFragment>());
						TestEqual(TEXT("Dropping the fragment must release its element"), CountRegisteredNavigationElements(World), NumElementsBeforeSeeding);
						TestEqual(TEXT("The element must be released exactly once"), RepositoryEnsures.GetCount(), 0);
					});

				// An evaluated, non-relevant entity that loses a relevance fragment is evaluated again by the producer once it holds
				// all three, so it registers if it comes back relevant.
				It("LosingCollisionSettingsWhileIrrelevantClearsTheEvaluation", [this]()
					{
						SERVER_SCOPE();

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
						if (!TestNotNull(TEXT("Unable to create sphere mesh on server"), SphereMesh))
						{
							return;
						}

						verse::entity* Entity = SphereMesh->GetEntity();
						UWorld* World = ServerContext.World;

						SphereMesh->SetCanAffectNavigation(Eaccessor{}, false);
						FStaticMeshCompilingManager::Get().FinishAllCompilation();
						TestWorld->TickAll();

						const FMassEntityView EvaluatedView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						if (!TestTrue(TEXT("Sphere entity should have a Mass representation"), EvaluatedView.IsValid())
							|| !TestTrue(TEXT("The producer should have evaluated the sphere"), EvaluatedView.HasTag<FMassNavigationEvaluatedTag>())
							|| !TestNull(TEXT("An irrelevant sphere should have no navigation fragment"), EvaluatedView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()))
						{
							return;
						}
						const int32 NumElementsWhileIrrelevant = CountRegisteredNavigationElements(World);
						if (NumElementsWhileIrrelevant == INDEX_NONE)
						{
							return;
						}

						UE::SceneGraphAPI::Mass::RemoveConstFragmentToShare<FMassPhysicsCollisionSettingsFragment>(Entity);
						TestWorld->TickAll();

						const FMassEntityView ClearedView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						if (!TestTrue(TEXT("Sphere entity should survive the flush"), ClearedView.IsValid()))
						{
							return;
						}
						TestFalse(TEXT("Losing the collision settings must clear the evaluation"), ClearedView.HasTag<FMassNavigationEvaluatedTag>());

						// The writer adds the collision settings back with navigation enabled; the producer evaluates the untagged entity.
						SphereMesh->SetCanAffectNavigation(Eaccessor{}, true);
						TestWorld->TickAll();

						const FMassEntityView RegisteredView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
						const FMassNavigationRelevantFragment* RegisteredFragment = RegisteredView.IsValid()
							? RegisteredView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()
							: nullptr;
						TestNotNull(TEXT("Coming back relevant must add the navigation fragment"), RegisteredFragment);
						if (RegisteredFragment == nullptr)
						{
							return;
						}
						TestTrue(TEXT("Coming back relevant must register an element"), RegisteredFragment->IsRegistered());
						TestEqual(TEXT("Exactly one element is registered"), CountRegisteredNavigationElements(World), NumElementsWhileIrrelevant + 1);
					});

				It("EntityRemovalReleasesTheElement", [this]()
					{
						SERVER_SCOPE();

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
						if (!TestNotNull(TEXT("Unable to create sphere mesh on server"), SphereMesh))
						{
							return;
						}

						verse::entity* Entity = SphereMesh->GetEntity();
						UWorld* World = ServerContext.World;

						const int32 NumElementsBeforeSeeding = CountRegisteredNavigationElements(World);
						if (NumElementsBeforeSeeding == INDEX_NONE || !SeedNavigationRegistration(Entity, World).IsValid())
						{
							return;
						}

						ResetEnsureState();
						FEnsureScope RepositoryEnsures(&IsNavigationRepositoryEnsure);

						Entity->RemoveFromParent();
						TickUntilNavigationElementCount(World, NumElementsBeforeSeeding, /*MaxTicks*/ 10);

						TestEqual(TEXT("Removing the entity must release its element"), CountRegisteredNavigationElements(World), NumElementsBeforeSeeding);
						TestEqual(TEXT("The element must be released exactly once"), RepositoryEnsures.GetCount(), 0);
					});

				// Both registration paths add the navigation fragment from the Add group and register the element from a command that runs last in the flush.
				// The add drops an entity destroyed ahead of it, and the registration must skip an entity destroyed after the add.
				// An element registered on either path would never reach UMassNavigationElementReleaser.
				// A companion sphere goes through the same flush untouched and must come out registered, which proves the path under test ran.
				enum class ERegistrationPath : uint8
				{
					Producer,
					SignalEntities,
				};
				enum class EDestroyTiming : uint8
				{
					BeforeTheFragmentAdd,
					AfterTheFragmentAdd,
				};
				const auto DestroyDuringTheFlushRegistersNoElement = [this](const ERegistrationPath RegistrationPath, const EDestroyTiming DestroyTiming)
					{
						SERVER_SCOPE();

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
						verse::test_physics_sphere_mesh_component* CompanionMesh = SpawnServerSphere();
						if (!TestNotNull(TEXT("Unable to create sphere mesh on server"), SphereMesh)
							|| !TestNotNull(TEXT("Unable to create companion sphere mesh on server"), CompanionMesh))
						{
							return;
						}

						verse::entity* Entity = SphereMesh->GetEntity();
						verse::entity* CompanionEntity = CompanionMesh->GetEntity();
						UWorld* World = ServerContext.World;

						// Nothing has ticked yet, so no producer has evaluated the spheres.
						if (!RequireNavigationRelevantSphere(Entity) || !RequireNavigationRelevantSphere(CompanionEntity))
						{
							return;
						}

						UMassEntitySubsystem* EntitySubsystem = UWorld::GetSubsystem<UMassEntitySubsystem>(World);
						if (!TestNotNull(TEXT("Server world should have a Mass entity subsystem"), EntitySubsystem))
						{
							return;
						}
						FMassEntityManager& EntityManager = EntitySubsystem->GetMutableEntityManager();

						const FMassEntityHandle EntityHandle = UE::SceneGraphAPI::Mass::GetEntityView(Entity).GetEntity();
						if (!TestTrue(TEXT("Sphere entity should have a Mass representation right after spawning")
							, EntityManager.IsEntityActive(EntityHandle)))
						{
							return;
						}

						if (RegistrationPath == ERegistrationPath::SignalEntities)
						{
							// Not relevant when the producer first sees them, so both are tagged as evaluated without a fragment.
							// The settings change below then routes them through SignalEntities instead of the producer.
							SphereMesh->SetCanAffectNavigation(Eaccessor{}, false);
							CompanionMesh->SetCanAffectNavigation(Eaccessor{}, false);
							TestWorld->TickAll();

							const FMassEntityView EvaluatedView = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
							if (!TestTrue(TEXT("Sphere entity should survive the producer tick"), EvaluatedView.IsValid())
								|| !TestTrue(TEXT("The producer should have evaluated the sphere"), EvaluatedView.HasTag<FMassNavigationEvaluatedTag>())
								|| !TestNull(TEXT("An irrelevant sphere should have no navigation fragment"), EvaluatedView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()))
							{
								return;
							}
						}

						const int32 NumElementsBeforeTick = CountRegisteredNavigationElements(World);
						if (NumElementsBeforeTick == INDEX_NONE)
						{
							return;
						}

						// Both navigation processors run from the Mass end-of-frame pass, which flushes the pending commands ahead of its stages.
						// An instance run by hand shares its flush with the destroy command below, as with a command deferred in its own stage.
						// Outered to the world, as the update processor subscribes to its signals through GetWorld.
						UClass* ProcessorClass = FindObject<UClass>(nullptr, RegistrationPath == ERegistrationPath::SignalEntities
							? TEXT("/Script/MassEngine.MassDirtyNavigationRelevantUpdateProcessor")
							: TEXT("/Script/MassEngine.MassNavigationElementProcessor"));
						if (!TestNotNull(TEXT("The navigation processor class should exist"), ProcessorClass))
						{
							return;
						}
						UMassProcessor* Processor = NewObject<UMassProcessor>(World, ProcessorClass, NAME_None, RF_Transient);
						Processor->CallInitialize(World, EntityManager.AsShared());

						if (RegistrationPath == ERegistrationPath::SignalEntities)
						{
							// The writer raises CollisionSettingsChanged synchronously.
							// The update processor consumes it in the run below.
							SphereMesh->SetCanAffectNavigation(Eaccessor{}, true);
							CompanionMesh->SetCanAffectNavigation(Eaccessor{}, true);
						}

						const auto DestroyEntity = [this, Entity, EntityHandle, DestroyTiming](FMassEntityManager& FlushingEntityManager)
							{
								if (!TestTrue(TEXT("The entity must still be alive when the destroy command runs"), FlushingEntityManager.IsEntityActive(EntityHandle)))
								{
									return;
								}

								// Pins the case to the side of the fragment add it is named for.
								const bool bFragmentAdded
									= FlushingEntityManager.GetFragmentDataPtr<FMassNavigationRelevantFragment>(EntityHandle) != nullptr;
								TestEqual(TEXT("The destroy must run on the side of the fragment add the case names")
									, bFragmentAdded, DestroyTiming == EDestroyTiming::AfterTheFragmentAdd);

								// Hands the handle back to the scene graph first so it keeps no stale one.
								// The scene graph only queues a destroy, which lands in the next buffer and runs after the registration.
								// The entity is therefore destroyed synchronously here.
								UE::SceneGraphAPI::Mass::DestroyMassEntity(Entity);
								FlushingEntityManager.DestroyEntity(EntityHandle);
							};

						// The Create group runs before the fragment add.
						// The ChangeComposition group runs between that add and the registration.
						if (DestroyTiming == EDestroyTiming::BeforeTheFragmentAdd)
						{
							EntityManager.Defer().PushCommand<FMassDeferredCreateCommand>(DestroyEntity);
						}
						else
						{
							EntityManager.Defer().PushCommand<FMassDeferredChangeCompositionCommand>(DestroyEntity);
						}

						ResetEnsureState();
						FEnsureScope RepositoryEnsures(&IsNavigationRepositoryEnsure);

						{
							UE::Mass::FProcessingContext ProcessingContext(EntityManager, /*InDeltaSeconds*/0.f, /*bInFlushCommandBuffer*/true);
							UMassProcessor* Processors[] = {Processor};
							UE::Mass::Executor::RunProcessorsView(Processors, ProcessingContext);
						}

						TestFalse(TEXT("The entity must be destroyed by the flush"), EntityManager.IsEntityActive(EntityHandle));

						const FMassEntityView CompanionView = UE::SceneGraphAPI::Mass::GetEntityView(CompanionEntity);
						const FMassNavigationRelevantFragment* CompanionFragment = CompanionView.IsValid()
							? CompanionView.GetFragmentDataPtr<FMassNavigationRelevantFragment>()
							: nullptr;
						TestNotNull(TEXT("The companion must get its navigation fragment from the same flush"), CompanionFragment);
						if (CompanionFragment != nullptr)
						{
							TestTrue(TEXT("The companion must be registered by the same flush"), CompanionFragment->IsRegistered());
						}
						TestEqual(TEXT("Only the companion must have registered an element")
							, CountRegisteredNavigationElements(World), NumElementsBeforeTick + 1);
						TestEqual(TEXT("The flush must neither double-register nor double-release"), RepositoryEnsures.GetCount(), 0);
					};

				It("EntityDestroyedBeforeTheProducerFragmentAddRegistersNoElement", [DestroyDuringTheFlushRegistersNoElement]()
					{
						DestroyDuringTheFlushRegistersNoElement(ERegistrationPath::Producer, EDestroyTiming::BeforeTheFragmentAdd);
					});

				It("EntityDestroyedAfterTheProducerFragmentAddRegistersNoElement", [DestroyDuringTheFlushRegistersNoElement]()
					{
						DestroyDuringTheFlushRegistersNoElement(ERegistrationPath::Producer, EDestroyTiming::AfterTheFragmentAdd);
					});

				It("EntityDestroyedBeforeTheSignalFragmentAddRegistersNoElement", [DestroyDuringTheFlushRegistersNoElement]()
					{
						DestroyDuringTheFlushRegistersNoElement(ERegistrationPath::SignalEntities, EDestroyTiming::BeforeTheFragmentAdd);
					});

				It("EntityDestroyedAfterTheSignalFragmentAddRegistersNoElement", [DestroyDuringTheFlushRegistersNoElement]()
					{
						DestroyDuringTheFlushRegistersNoElement(ERegistrationPath::SignalEntities, EDestroyTiming::AfterTheFragmentAdd);
					});

				// The non-throttled update path unregisters an entity that stopped being navigation-relevant; the handle it leaves
				// behind must not send the next signal through the same removal.
				It("NonThrottledUpdateUnregistersANoLongerRelevantEntityOnce", [this]()
					{
						SERVER_SCOPE();

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnServerSphere();
						if (!TestNotNull(TEXT("Unable to create sphere mesh on server"), SphereMesh))
						{
							return;
						}

						verse::entity* Entity = SphereMesh->GetEntity();
						UWorld* World = ServerContext.World;

						IConsoleVariable* ThrottleConsoleVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("mass.navigation.ThrottleDirtyUpdates"));
						if (!TestNotNull(TEXT("mass.navigation.ThrottleDirtyUpdates should be registered"), ThrottleConsoleVariable))
						{
							return;
						}
						const bool bPreviousThrottle = ThrottleConsoleVariable->GetBool();
						ON_SCOPE_EXIT{ ThrottleConsoleVariable->SetWithCurrentPriority(bPreviousThrottle); };
						ThrottleConsoleVariable->SetWithCurrentPriority(false);

						// Not relevant before the registration is seeded, so the first signal takes the removal branch.
						SphereMesh->SetCanAffectNavigation(Eaccessor{}, false);

						const int32 NumElementsBeforeSeeding = CountRegisteredNavigationElements(World);
						if (NumElementsBeforeSeeding == INDEX_NONE || !SeedNavigationRegistration(Entity, World).IsValid())
						{
							return;
						}

						ResetEnsureState();
						FEnsureScope DoubleUnregisterEnsures([](const FEnsureHandlerArgs& Args)
							{
								return Args.Message != nullptr && FCString::Strstr(Args.Message, TEXT("Navigation element can't be removed")) != nullptr;
							});

						UE::SceneGraphAPI::Mass::Signal(Entity, UE::Mass::Signals::MeshChanged);
						TestWorld->TickAll();
						TestEqual(TEXT("The first signal should unregister the entity"), CountRegisteredNavigationElements(World), NumElementsBeforeSeeding);

						UE::SceneGraphAPI::Mass::Signal(Entity, UE::Mass::Signals::MeshChanged);
						TestWorld->TickAll();
						TestEqual(TEXT("The second signal must not unregister the entity again"), DoubleUnregisterEnsures.GetCount(), 0);
					});
			});

		// BH-RULE: Each case asserts the path it takes (the direct path where async body creation is on); replication cases check the server seed.
		// Bodies that SceneGraph.Mass.BodyInstancesInitialization.Enabled hands to the Mass batch initializer, which creates the
		// physics body in the next tick's processors. UE-406244: such a body must then behave like one InitBodyInstance created.
		Describe("MassBodyInitialization", [this]()
			{
				It("CompletesBodyRegistersProxyAndRaisesCreated", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();
						FBodyEventCounter Events(*RigidBody);

						TestWorld->TickAll();

						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}
						TestEqual(TEXT("Completing the body must raise BodyInstanceCreated once"), Events.NumCreated, 1);
						TestEqual(TEXT("Completing the body must not raise BodyInstanceDestroying"), Events.NumDestroying, 0);
						TestTrue(TEXT("The proxy must be registered with the Verse physics scene"), RigidBody->GetPhysicsScene()->IsValidProxy(RigidBody->GetPhysicsProxy()));
						TestNotNull(TEXT("The body instance must know its owner, so its creation-time materials and its world come from the entity's rigid body"), RigidBody->GetBodyInstance().BodyInstanceOwner);
						TestTrue(TEXT("The body instance must name the mesh component as its source object, so its shape filter carries the component's id"), RigidBody->GetBodyInstance().SourceObject.Get() == RigidBody->GetOwner());

						const FMassEntityView EntityView = UE::SceneGraphAPI::Mass::GetEntityView(SphereMesh->GetEntity());
						if (TestTrue(TEXT("Sphere entity should have a Mass representation"), EntityView.IsValid()))
						{
							TestTrue(TEXT("The body should read as initialized"), EntityView.HasTag<FMassPhysicsBodyInstanceInitializedTag>());
							TestTrue(TEXT("The body should be owner managed"), EntityView.HasTag<FMassPhysicsBodyInstanceOwnerManagedTag>());
						}
					});

				// Without the owner-managed tag every tag or collision change re-initializes the body: a new particle, no
				// BodyInstanceDestroying, and a stale handle everywhere the old one was cached.
				It("KeepsBodyAcrossCollisionAndDynamicChanges", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();
						TestWorld->TickAll();
						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}

						const IPhysicsProxyBase* ProxyBefore = RigidBody->GetPhysicsProxy();
						FBodyEventCounter Events(*RigidBody);

						TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetDynamic(verse::FExecutionContext::GetActiveContext(), true);
						TestWorld->TickAll();
						SphereMesh->SetCollidable(Eaccessor{}, false);
						TestWorld->TickAll();
						SphereMesh->SetCollidable(Eaccessor{}, true);
						TestWorld->TickAll();

						TestTrue(TEXT("The body must keep its physics body"), RigidBody->HasPhysicsBody());
						TestTrue(TEXT("Collision and dynamic changes must keep the same physics proxy"), RigidBody->GetPhysicsProxy() == ProxyBefore);
						TestEqual(TEXT("No change may destroy the body"), Events.NumDestroying, 0);
						TestEqual(TEXT("No change may create a body"), Events.NumCreated, 0);

						const FMassEntityView EntityView = UE::SceneGraphAPI::Mass::GetEntityView(SphereMesh->GetEntity());
						if (TestTrue(TEXT("Sphere entity should survive the changes"), EntityView.IsValid()))
						{
							TestTrue(TEXT("The body must still read as initialized, so Mass does not batch it again"), EntityView.HasTag<FMassPhysicsBodyInstanceInitializedTag>());
						}
					});

				It("RaisesDestroyingOnceOnRemoval", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();
						TestWorld->TickAll();
						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}

						FBodyEventCounter Events(*RigidBody);

						SphereMesh->GetEntity()->RemoveFromParent();
						TestWorld->TickAll();

						TestEqual(TEXT("Removing the entity must raise BodyInstanceDestroying once"), Events.NumDestroying, 1);
						TestEqual(TEXT("Removing the entity must not create a body"), Events.NumCreated, 0);
					});

				// A creator's write made before the body exists must survive the begin-simulation seeding of the replicated values.
				It("AppliesGravityDisabledBeforeMassCreatesTheBody", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();

						TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetDynamic(verse::FExecutionContext::GetActiveContext(), true);
						TInterfaceInstance<verse::has_ue_physics_properties>(SphereMesh->Body)->SetGravityEnabled(verse::FExecutionContext::GetActiveContext(), false);
						TestWorld->TickAll();

						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}
						TestFalse(TEXT("A gravity write made before Mass created the body must reach the body"), RigidBody->GetBodyInstance().bEnableGravity != 0);

						const TIfNoRuntimeError<bool> GravityEnabled = TInterfaceInstance<verse::has_ue_physics_properties>(SphereMesh->Body)->GetGravityEnabled(verse::FExecutionContext::GetActiveContext());
						if (TestTrue(TEXT("GetGravityEnabled should succeed"), GravityEnabled.GetNativeCallResult() == EVerseNativeCallResult::Valid))
						{
							TestFalse(TEXT("The replicated value must keep the creator's write"), GravityEnabled.GetValue());
						}
					});

				// Disabling the component while the body waits for Mass takes the body out of the scene, and enabling it hands the
				// body to Mass again. The begin-simulation seeding must wait for that body too and keep the creator's write.
				It("KeepsGravityDisabledWhenTheBodyLeavesAndReturnsWhileMassCreatesIt", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();

						TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetDynamic(verse::FExecutionContext::GetActiveContext(), true);
						TInterfaceInstance<verse::has_ue_physics_properties>(SphereMesh->Body)->SetGravityEnabled(verse::FExecutionContext::GetActiveContext(), false);
						SphereMesh->Disable();
						if (!TestFalse(TEXT("Disabling the component must take the body out of the scene"), RigidBody->IsInScene()))
						{
							return;
						}
						SphereMesh->Enable();
						if (!TestTrue(TEXT("Enabling the component must hand the body to Mass again"), RigidBody->IsInScene() && RigidBody->IsPhysicsBodyPendingInMass()))
						{
							return;
						}
						TestWorld->TickAll();

						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}
						TestFalse(TEXT("A gravity write made before the body left and returned must reach the body"), RigidBody->GetBodyInstance().bEnableGravity != 0);

						const TIfNoRuntimeError<bool> GravityEnabled = TInterfaceInstance<verse::has_ue_physics_properties>(SphereMesh->Body)->GetGravityEnabled(verse::FExecutionContext::GetActiveContext());
						if (TestTrue(TEXT("GetGravityEnabled should succeed"), GravityEnabled.GetNativeCallResult() == EVerseNativeCallResult::Valid))
						{
							TestFalse(TEXT("The replicated value must keep the creator's write across the leave and return"), GravityEnabled.GetValue());
						}
					});

				// Disabling the component while the body waits for Mass takes the body out of the scene before it has shapes to read
				// a material from. The begin-simulation seeding must wait for the body the part gets next, as the writes do: a seed
				// taken meanwhile would replicate the default material to the clients while the server's shapes keep the asset's.
				It("SeedsTheReplicatedMaterialFromTheBodyThatReturnsThroughMass", [this]()
					{
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* ServerSphereMesh = nullptr;
						verse::collision_material ServerCollisionMaterial;
						{
							SERVER_SCOPE();
							ServerSphereMesh = SpawnMassInitializedServerSphere();
							if (ServerSphereMesh == nullptr)
							{
								return;
							}
							verse::FVerseRigidBody* RigidBody = ServerSphereMesh->GetVerseRigidBody();

							ServerSphereMesh->Disable();
							ServerSphereMesh->Enable();
							if (!TestTrue(TEXT("Enabling the component must hand the body to Mass again"), RigidBody->IsInScene() && RigidBody->IsPhysicsBodyPendingInMass()))
							{
								return;
							}
							TestWorld->TickAll();
							if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
							{
								return;
							}

							const EVerseNativeCallResult Result = TInterfaceInstance<verse::has_collision>(ServerSphereMesh->Body)->GetCollisionMaterial(verse::FExecutionContext::GetActiveContext(), ServerCollisionMaterial);
							if (!TestTrue(TEXT("GetCollisionMaterial should succeed on the server"), Result == EVerseNativeCallResult::Valid))
							{
								return;
							}
						}

						// The entity and the material the server seeded reach the client.
						TestWorld->TickAll(10);
						verse::test_physics_sphere_mesh_component* ClientSphereMesh = FindClientSphere(ServerSphereMesh);
						if (ClientSphereMesh == nullptr)
						{
							return;
						}
						{
							CLIENT_SCOPE();
							verse::collision_material ClientCollisionMaterial;
							const EVerseNativeCallResult Result = TInterfaceInstance<verse::has_collision>(ClientSphereMesh->Body)->GetCollisionMaterial(verse::FExecutionContext::GetActiveContext(), ClientCollisionMaterial);
							if (TestTrue(TEXT("GetCollisionMaterial should succeed on the client"), Result == EVerseNativeCallResult::Valid))
							{
								TestTrue(FString::Printf(TEXT("The client material must match the server's shapes: client (%g, %g, %g), server (%g, %g, %g)")
									, ClientCollisionMaterial.StaticFriction, ClientCollisionMaterial.DynamicFriction, ClientCollisionMaterial.Restitution
									, ServerCollisionMaterial.StaticFriction, ServerCollisionMaterial.DynamicFriction, ServerCollisionMaterial.Restitution)
									, ClientCollisionMaterial == ServerCollisionMaterial);
							}
						}
					});

				// has_collision seeds its replicated material from the shapes at begin simulation. With Mass there are none yet,
				// and a material written before then waited for a physics actor that begin simulation did not bring.
				It("AppliesCollisionMaterialSetBeforeMassCreatesTheBody", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();

						const verse::collision_material TestCollisionMaterial(/*StaticFriction=*/ 0.25, /*DynamicFriction=*/ 0.5, /*Restitution=*/ 0.75);
						TInterfaceInstance<verse::has_collision>(SphereMesh->Body)->SetCollisionMaterial(verse::FExecutionContext::GetActiveContext(), TestCollisionMaterial);
						TestWorld->TickAll();

						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}

						verse::collision_material CollisionMaterial;
						const EVerseNativeCallResult Result = TInterfaceInstance<verse::has_collision>(SphereMesh->Body)->GetCollisionMaterial(verse::FExecutionContext::GetActiveContext(), CollisionMaterial);
						if (TestTrue(TEXT("GetCollisionMaterial should succeed"), Result == EVerseNativeCallResult::Valid))
						{
							TestTrue(TEXT("A material written before Mass created the body must be on its shapes"), CollisionMaterial == TestCollisionMaterial);
						}
					});

				// A body that stops needing physics before Mass creates it keeps the body Mass makes, as a body made directly is
				// kept. Terminating it would leave the entity initialized for Mass with no body, so no later change could make one.
				It("KeepsBodyWhenCollisionIsDisabledBeforeMassCreatesIt", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();
						FBodyEventCounter Events(*RigidBody);

						SphereMesh->SetCollidable(Eaccessor{}, false);
						SphereMesh->SetQueryable(Eaccessor{}, false);
						if (!TestTrue(TEXT("The sphere should have no collision"), RigidBody->GetCollisionEnabled() == ECollisionEnabled::NoCollision)
							|| !TestTrue(TEXT("Disabling collision must leave the body pending in Mass"), RigidBody->IsPhysicsBodyPendingInMass()))
						{
							return;
						}
						TestWorld->TickAll();

						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}
						TestFalse(TEXT("A created body must no longer read as pending"), RigidBody->IsPhysicsBodyPendingInMass());
						TestTrue(TEXT("The body must carry the collision setting written while it was pending"), RigidBody->GetCollisionEnabled() == ECollisionEnabled::NoCollision);
						TestEqual(TEXT("Completing the body must raise BodyInstanceCreated once"), Events.NumCreated, 1);

						SphereMesh->SetCollidable(Eaccessor{}, true);
						TestWorld->TickAll();

						TestTrue(TEXT("Enabling collision again must find the body"), RigidBody->HasPhysicsBody());
						TestTrue(TEXT("Enabling collision again must write to the body"), RigidBody->GetCollisionEnabled() != ECollisionEnabled::NoCollision);
						TestEqual(TEXT("Enabling collision again must not create a body"), Events.NumCreated, 1);
						TestEqual(TEXT("No change may destroy the body"), Events.NumDestroying, 0);
					});

				// has_collision writes collidability per shape. A write while the body waits for Mass must reach the shapes Mass
				// creates, as a write to a body made directly reaches its live shapes.
				It("AppliesTheCollidableWrittenWhileTheBodyWaitsToTheShapesMassCreates", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();

						TInterfaceInstance<verse::has_collision>(SphereMesh->Body)->SetCollidable(verse::FExecutionContext::GetActiveContext(), false);
						if (!TestTrue(TEXT("The write must leave the body pending in Mass"), RigidBody->IsPhysicsBodyPendingInMass()))
						{
							return;
						}
						TestWorld->TickAll();

						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}
						const FBodyInstance& Body = RigidBody->GetBodyInstance();
						TestFalse(TEXT("The instance must record the shape as not collidable"), CollisionEnabledHasPhysics(Body.GetShapeCollisionEnabled(0)));

						const FPhysicsActorHandle Actor = Body.GetPhysicsActor();
						if (!TestNotNull(TEXT("The created body must have a physics actor"), Actor))
						{
							return;
						}
						const Chaos::FShapesArray& Shapes = Actor->GetGameThreadAPI().ShapesArray();
						if (TestTrue(TEXT("The created body must have shapes"), Shapes.Num() > 0))
						{
							for (const TUniquePtr<Chaos::FPerShapeData>& Shape : Shapes)
							{
								TestFalse(TEXT("A shape of a body written non-collidable while it waited must not simulate collision"), Shape->GetSimEnabled());
							}
						}
					});

				// A body that leaves and returns while it waits gets a fresh instance (TermBodyInstance). The collidable written before
				// must survive it, as the replicated value does.
				It("KeepsTheCollidableWrittenWhileTheBodyWaitsAcrossALeaveAndReturn", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();

						TInterfaceInstance<verse::has_collision>(SphereMesh->Body)->SetCollidable(verse::FExecutionContext::GetActiveContext(), false);
						SphereMesh->Disable();
						SphereMesh->Enable();
						if (!TestTrue(TEXT("Enabling the component must hand the body to Mass again"), RigidBody->IsInScene() && RigidBody->IsPhysicsBodyPendingInMass()))
						{
							return;
						}
						TestWorld->TickAll();

						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}
						const FBodyInstance& Body = RigidBody->GetBodyInstance();
						TestFalse(TEXT("The fresh instance must keep the shape not collidable"), CollisionEnabledHasPhysics(Body.GetShapeCollisionEnabled(0)));

						const FPhysicsActorHandle Actor = Body.GetPhysicsActor();
						if (!TestNotNull(TEXT("The created body must have a physics actor"), Actor))
						{
							return;
						}
						const Chaos::FShapesArray& Shapes = Actor->GetGameThreadAPI().ShapesArray();
						if (TestTrue(TEXT("The created body must have shapes"), Shapes.Num() > 0))
						{
							for (const TUniquePtr<Chaos::FPerShapeData>& Shape : Shapes)
							{
								TestFalse(TEXT("A shape of a body written non-collidable before it left and returned must not simulate collision"), Shape->GetSimEnabled());
							}
						}
					});

				// The Mass batch initializer skips a body whose transform FBodyInstance::ValidateTransform rejects and never
				// retries it, so such a body is created directly. A uniform scale below UE_KINDA_SMALL_NUMBER reads as nearly zero
				// there, while the zero-scale repair, which tests each axis against UE_SMALL_NUMBER, leaves it as it is.
				It("CreatesBodyDirectlyWhenMassWouldSkipItsTransform", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);
						// The server logs it in the deferral pre-check and on the direct path, the client body once more; async physics
						// state creation skips the pre-check.
						AddExpectedMessagePlain(TEXT("Scale3D is (nearly) zero"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, FPhysScene::SupportsAsyncPhysicsStateCreation() ? 2 : 3);

						constexpr double TinyScale = 0.00005;
						auto SphereContent = ServerTestPhysicsComponent->Init_Sphere(verse::FExecutionContext::GetActiveContext(), ServerSimulationEntity
							, FVVector3{ 0.0, 0.0, 0.0 }, TOptional<FVVector3>(FVVector3{ TinyScale, TinyScale, TinyScale }));
						if (!TestTrue(TEXT("Init_Sphere reported a runtime error"), SphereContent.IsSet()))
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereContent->Get()->GetVerseRigidBody();

						TestFalse(TEXT("A body Mass would skip must not wait for Mass"), RigidBody->IsPhysicsBodyPendingInMass());
						TestTrue(TEXT("A body Mass would skip must be created directly"), RigidBody->HasPhysicsBody());
					});

				// Enabling the component again hands the body to Mass again. A write made in that frame finds no physics actor,
				// so the writes that waited must be replayed after every body creation, not only the first.
				It("ReplaysGravityDisabledWrittenWhileTheBodyReturnsThroughMass", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();
						TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetDynamic(verse::FExecutionContext::GetActiveContext(), true);
						TestWorld->TickAll();
						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}
						TestTrue(TEXT("The body must start with gravity on"), RigidBody->GetBodyInstance().bEnableGravity != 0);

						SphereMesh->Disable();
						SphereMesh->Enable();
						if (!TestTrue(TEXT("Enabling the component must hand the body to Mass again"), RigidBody->IsInScene() && RigidBody->IsPhysicsBodyPendingInMass()))
						{
							return;
						}
						TInterfaceInstance<verse::has_ue_physics_properties>(SphereMesh->Body)->SetGravityEnabled(verse::FExecutionContext::GetActiveContext(), false);
						TestWorld->TickAll();

						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body again"), RigidBody->HasPhysicsBody()))
						{
							return;
						}
						TestFalse(TEXT("A gravity write made while the body waited for Mass again must reach the body"), RigidBody->GetBodyInstance().bEnableGravity != 0);

						const TIfNoRuntimeError<bool> GravityEnabled = TInterfaceInstance<verse::has_ue_physics_properties>(SphereMesh->Body)->GetGravityEnabled(verse::FExecutionContext::GetActiveContext());
						if (TestTrue(TEXT("GetGravityEnabled should succeed"), GravityEnabled.GetNativeCallResult() == EVerseNativeCallResult::Valid))
						{
							TestFalse(TEXT("GetGravityEnabled must read the write"), GravityEnabled.GetValue());
						}
					});

				// has_dynamics changes only bodies that have a physics body. A velocity set in the spawn frame, while Mass still has
				// to create the body, must wait for the body instead of being dropped.
				It("AppliesLinearVelocitySetBeforeMassCreatesTheBody", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();

						const FVVector3 Velocity{ 1.0, 2.0, 3.0 };
						TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetDynamic(verse::FExecutionContext::GetActiveContext(), true);
						TInterfaceInstance<verse::has_ue_physics_properties>(SphereMesh->Body)->SetGravityEnabled(verse::FExecutionContext::GetActiveContext(), false);
						TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetLinearVelocity(verse::FExecutionContext::GetActiveContext(), Velocity);
						TestWorld->TickAll();

						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}
						TestTrue(TEXT("The body must be dynamic"), RigidBody->GetIsDynamic());

						FVVector3 ReadVelocity;
						const EVerseNativeCallResult Result = TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->GetLinearVelocity(verse::FExecutionContext::GetActiveContext(), ReadVelocity);
						if (TestTrue(TEXT("GetLinearVelocity should succeed"), Result == EVerseNativeCallResult::Valid))
						{
							const bool bMatches = FMath::IsNearlyEqual(ReadVelocity.Forward, Velocity.Forward, 0.05)
								&& FMath::IsNearlyEqual(ReadVelocity.Left, Velocity.Left, 0.05)
								&& FMath::IsNearlyEqual(ReadVelocity.Up, Velocity.Up, 0.05);
							TestTrue(FString::Printf(TEXT("A velocity set while the body waited for Mass must reach the body: got (%g, %g, %g)"), ReadVelocity.Forward, ReadVelocity.Left, ReadVelocity.Up), bMatches);
						}
					});

				// SetPhysicsTransform moves the physics body alone, through a physics command. Written in the spawn frame it has no
				// physics actor to go to, and the body Mass creates would start at the scene graph transform.
				It("AppliesPhysicsTransformSetBeforeMassCreatesTheBody", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();

						const double Height = 250.0;
						TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetDynamic(verse::FExecutionContext::GetActiveContext(), true);
						TInterfaceInstance<verse::has_ue_physics_properties>(SphereMesh->Body)->SetGravityEnabled(verse::FExecutionContext::GetActiveContext(), false);
						TInterfaceInstance<verse::has_ue_physics_properties>(SphereMesh->Body)->SetPhysicsTransform(verse::FExecutionContext::GetActiveContext(), FVVector3{ 0.0, 0.0, Height }, FVRotation{});
						TestWorld->TickAll();

						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}
						// The write is a physics command. With async physics the game thread sees the new pose a few steps later, interpolated.
						const bool bReachedHeight = TestWorld->TickAllUntil([RigidBody, Height]()
							{
								return FMath::IsNearlyEqual(RigidBody->GetBodyInstance().GetUnrealWorldTransform().GetTranslation().Z, Height, 1.0);
							}, 0.0166f, 60);

						const FVector Translation = RigidBody->GetBodyInstance().GetUnrealWorldTransform().GetTranslation();
						TestTrue(FString::Printf(TEXT("A physics transform set while the body waited for Mass must reach the body: got Z=%g"), Translation.Z), bReachedHeight);
					});

				// A body that leaves the scene while it waits for Mass gets a new body when it returns, which starts from the entity
				// transform, as a body made directly does. The motion written for the first body is dropped with it. A property write
				// (gravity here) stays on the body instance and reaches the new body.
				It("DropsMotionWritesWhenTheBodyLeavesWhileItWaitsForMass", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();

						TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetDynamic(verse::FExecutionContext::GetActiveContext(), true);
						TInterfaceInstance<verse::has_ue_physics_properties>(SphereMesh->Body)->SetGravityEnabled(verse::FExecutionContext::GetActiveContext(), false);
						TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetLinearVelocity(verse::FExecutionContext::GetActiveContext(), FVVector3{ 1.0, 2.0, 3.0 });
						SphereMesh->Disable();
						if (!TestFalse(TEXT("Disabling the component must take the body out of the scene"), RigidBody->IsInScene()))
						{
							return;
						}
						SphereMesh->Enable();
						if (!TestTrue(TEXT("Enabling the component must hand the body to Mass again"), RigidBody->IsInScene() && RigidBody->IsPhysicsBodyPendingInMass()))
						{
							return;
						}
						TestWorld->TickAll();

						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}
						TestTrue(TEXT("The body must be dynamic"), RigidBody->GetIsDynamic());
						TestFalse(TEXT("A gravity write made before the body left must reach the new body"), RigidBody->GetBodyInstance().bEnableGravity != 0);

						FVVector3 ReadVelocity;
						const EVerseNativeCallResult Result = TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->GetLinearVelocity(verse::FExecutionContext::GetActiveContext(), ReadVelocity);
						if (TestTrue(TEXT("GetLinearVelocity should succeed"), Result == EVerseNativeCallResult::Valid))
						{
							const bool bAtRest = FMath::IsNearlyZero(ReadVelocity.Forward, 0.05) && FMath::IsNearlyZero(ReadVelocity.Left, 0.05) && FMath::IsNearlyZero(ReadVelocity.Up, 0.05);
							TestTrue(FString::Printf(TEXT("A velocity written for the body that left must not reach the new body: got (%g, %g, %g)"), ReadVelocity.Forward, ReadVelocity.Left, ReadVelocity.Up), bAtRest);
						}
					});

				// On the direct path a velocity set on a kinematic body changes nothing. A body that waits for Mass while it is kinematic
				// must drop the write the same way, even where the body becomes dynamic before Mass creates it.
				It("IgnoresMotionWrittenToAKinematicBodyWhileItWaitsForMass", [this]()
					{
						SERVER_SCOPE();
						SceneGraphTestFixtures::FScopedBoolCVar MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true);

						verse::test_physics_sphere_mesh_component* SphereMesh = SpawnMassInitializedServerSphere();
						if (SphereMesh == nullptr)
						{
							return;
						}
						verse::FVerseRigidBody* RigidBody = SphereMesh->GetVerseRigidBody();

						TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetDynamic(verse::FExecutionContext::GetActiveContext(), false);
						if (!TestFalse(TEXT("The body must be kinematic while the velocity is written"), RigidBody->GetIsDynamic()))
						{
							return;
						}
						TInterfaceInstance<verse::has_ue_physics_properties>(SphereMesh->Body)->SetGravityEnabled(verse::FExecutionContext::GetActiveContext(), false);
						TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetLinearVelocity(verse::FExecutionContext::GetActiveContext(), FVVector3{ 1.0, 2.0, 3.0 });
						TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->SetDynamic(verse::FExecutionContext::GetActiveContext(), true);
						TestWorld->TickAll();

						if (!TestTrue(TEXT("The Mass batch initializer should have created the physics body"), RigidBody->HasPhysicsBody()))
						{
							return;
						}
						TestTrue(TEXT("The body must be dynamic"), RigidBody->GetIsDynamic());

						FVVector3 ReadVelocity;
						const EVerseNativeCallResult Result = TInterfaceInstance<verse::has_dynamics>(SphereMesh->Body)->GetLinearVelocity(verse::FExecutionContext::GetActiveContext(), ReadVelocity);
						if (TestTrue(TEXT("GetLinearVelocity should succeed"), Result == EVerseNativeCallResult::Valid))
						{
							const bool bAtRest = FMath::IsNearlyZero(ReadVelocity.Forward, 0.05) && FMath::IsNearlyZero(ReadVelocity.Left, 0.05) && FMath::IsNearlyZero(ReadVelocity.Up, 0.05);
							TestTrue(FString::Printf(TEXT("A velocity written to the kinematic body must not reach it: got (%g, %g, %g)"), ReadVelocity.Forward, ReadVelocity.Left, ReadVelocity.Up), bAtRest);
						}
					});
			});

		Describe("has_ue_physics_properties", [this]()
			{
				It("Gravity", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_Gravity, /*bDoCleanup=*/ false, TOptional<FVVector3>());
						TEST_PHYS_TASK(Task, 0.5f);
					});

				It("GravityGroupIndex", [this]()
					{
						Chaos::FPhysicsSolver* Solver = TestWorld->Server.GetWorld()->GetPhysicsScene()->GetSolver();
						Solver->GetEvolution()->GetGravityForces().SetAcceleration(FVector{ 0.0, 10.0, 0.0 }, 1);

						{
							SERVER_SCOPE();

							FVerseTask Task = ServerTestPhysicsComponent->Test_GravityGroupIndex(verse::FExecutionContext::GetActiveContext());
							TEST_PHYS_TASK(Task, 0.5f);
						}
					});

				It("SetGravityEnabled before init", [this]()
					{
						SERVER_SCOPE();

						FVerseTask Task = ServerTestPhysicsComponent->Test_SetGravityEnabledBeforeInit(verse::FExecutionContext::GetActiveContext());
						// Longer than the test's own wait for the body (PhysicsResultTimeoutSeconds), so its failure message wins
						TEST_PHYS_TASK(Task, 3.0f);
					});

				It("MaxAngularVelocity", [this]()
					{
						{
							SERVER_SCOPE();

							FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_MaxAngularVelocity, /*bDoCleanup=*/ false, TOptional<FVVector3>());
							TEST_PHYS_TASK(Task, 2.0f);
						}
					});

				It("Test_SleepType", [this]()
					{
						{
							SERVER_SCOPE();

							FVerseTask Task = ServerTestPhysicsComponent->RunTest(verse::FExecutionContext::GetActiveContext(), Ephysics_test::Test_SleepType, /*bDoCleanup=*/ false, TOptional<FVVector3>());
							TEST_PHYS_TASK(Task, 1.0f);
						}
					});


				It("SetGravityEnabled = false, then true Replicates", [this]() {
					TestPropertyReplication<verse::has_ue_physics_properties>(
						{ false, true },
						&verse::has_ue_physics_properties::GetGravityEnabled,
						&verse::has_ue_physics_properties::SetGravityEnabled); });

				It("SetGravityEnabled = true, then false Replicates", [this]() {
					TestPropertyReplication<verse::has_ue_physics_properties>(
						{ true, false },
						&verse::has_ue_physics_properties::GetGravityEnabled,
						&verse::has_ue_physics_properties::SetGravityEnabled); });

				It("GravityGroupIndex Replicates", [this]() {
					TestPropertyReplication<verse::has_ue_physics_properties>(
						{ 1, 2, 3, 4, 5 },
						&verse::has_ue_physics_properties::GetGravityGroupIndex,
						&verse::has_ue_physics_properties::SetGravityGroupIndex); });

				It("SleepType Replicates", [this]() {
					TestPropertyReplication<verse::has_ue_physics_properties>(
						{ Eue_phys_sleep_type::NeverSleep, Eue_phys_sleep_type::MaterialSleep },
						&verse::has_ue_physics_properties::GetSleepType,
						&verse::has_ue_physics_properties::SetSleepType); });

				It("LinearEtherDrag Replicates", [this]() {
					TestPropertyReplication<verse::has_ue_physics_properties>(
						{ 10.0, 100.0 },
						&verse::has_ue_physics_properties::GetLinearEtherDrag,
						&verse::has_ue_physics_properties::SetLinearEtherDrag); });

				It("StartAwake Replicates", [this]() {
					TestPropertyReplication<verse::has_ue_physics_properties>(
						{ true, false },
						&verse::has_ue_physics_properties::GetStartAwake,
						&verse::has_ue_physics_properties::SetStartAwake); });

				It("MassOverride Replicates", [this]() {
					TestPropertyReplication<verse::has_ue_physics_properties>(
						{ 1.0, 10.0, 100.0 },
						&verse::has_ue_physics_properties::GetMassOverride,
						&verse::has_ue_physics_properties::SetMassOverride); });

				It("MaxAngularVelocity Replicates", [this]() {
					TestPropertyReplication<verse::has_ue_physics_properties, double>(
						{ 10.0, 100.0 },
						&verse::has_ue_physics_properties::GetMaxAngularVelocityDegs,
						&verse::has_ue_physics_properties::SetMaxAngularVelocityDegs,
						[](const double& A, const double& B) -> bool { return FMath::Abs(A - B) < 0.001; }); });

				It("OverridesMaxAngularVelocity Replicates", [this]() {
					TestPropertyReplication<verse::has_ue_physics_properties>(
						{ false, true },
						&verse::has_ue_physics_properties::GetOverridesMaxAngularVelocity,
						&verse::has_ue_physics_properties::SetOverridesMaxAngularVelocity); });

				It("UseCCD Replicates", [this]() {
					TestPropertyReplication<verse::has_ue_physics_properties>(
						{ false, true, false, true },
						&verse::has_ue_physics_properties::GetUseCCD,
						&verse::has_ue_physics_properties::SetUseCCD); });

				// Disabled until Coro pulls from Main and gets 49045701
#if false
				// Not specifically relating to physics yet, but just to test that <predicts> works 
				It("<predicts> signals on client", [this]()
					{
						IConsoleVariable* PredictsConsoleVariable = IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"));
						ENTITY_TEST_NOT_NULL(TEXT("Failed to get Verse.Predicts.Enabled cvar"), PredictsConsoleVariable);
						bool bPredictsEnabled = PredictsConsoleVariable->GetBool();
						if (!bPredictsEnabled)
						{
							FString Warning = TEXT("Verse.Predicts.Enabled cvar is false. This test cannot run unless this cvar was true when the editor started. Use -DPCVars=\"Verse.Predicts.Enabled = 1\". Skipping test.");
							FAutomationTestFramework::Get().GetCurrentTest()->AddWarning(Warning);
							return;
						}

						verse::entity* ServerTestPhysicsPredictsEntity = nullptr;
						verse::entity* ClientTestPhysicsPredictsEntity = nullptr;
						verse::test_physics_predicts_component* ServerTestPhysicsPredictsComp = nullptr;
						verse::test_physics_predicts_component* ClientTestPhysicsPredictsComp = nullptr;

						// Predicts setup
						{
							SERVER_SCOPE();

							TIfNoRuntimeError<TNonNullPtr<verse::test_physics_predicts_component>> SetupTestPredicts = ServerTestPhysicsComponent->SetupTestPredicts(verse::FExecutionContext::GetActiveContext(), ServerSimulationEntity);
							ENTITY_TEST_TRUE(TEXT("SetupTestPredicts failed"), SetupTestPredicts.IsSet());

							ServerTestPhysicsPredictsComp = SetupTestPredicts.GetValue();
							ENTITY_TEST_NOT_NULL(TEXT("SetupTestPredicts failed to create test_physics_predicts_component on the server"), ServerTestPhysicsPredictsComp);

							ServerTestPhysicsPredictsEntity = ServerTestPhysicsPredictsComp->Entity;
							ENTITY_TEST_NOT_NULL(TEXT("SetupTestPredicts failed to create a test entity on the server"), ServerTestPhysicsPredictsEntity);
						}
						PredictsTickAll(5); // Predicts requires a few ticks to get set up
						{
							CLIENT_SCOPE();

							ClientTestPhysicsPredictsEntity = Cast<verse::entity>(TestWorld->FindReplicatedObjectOnClient(ServerTestPhysicsPredictsEntity, ClientId));
							ENTITY_TEST_NOT_NULL(TEXT("SetupTestPredicts failed to create a test entity on the client"), ClientTestPhysicsPredictsEntity);

							ClientTestPhysicsPredictsComp = ClientTestPhysicsPredictsEntity->GetComponentByType<verse::test_physics_predicts_component>();
							ENTITY_TEST_NOT_NULL(TEXT("SetupTestPredicts failed to create test_physics_predicts_component on the client"), ClientTestPhysicsPredictsComp);
						}

						PredictsTickAll();

						{
							CLIENT_SCOPE();

							TNotNull<verse::subscribable_event_intrnl*> PredictsEvent = CastChecked<verse::subscribable_event_intrnl>(ClientTestPhysicsPredictsComp->PredictsEvent.Get().GetObject().Get());
							PredictsEvent->Signal(FVerseValue(verse::tuple<>{}));
							ENTITY_TEST_TRUE(TEXT("PredictsEvent didn't signal on the client"), ClientTestPhysicsPredictsComp->Cpp_Marker == 1);
							ENTITY_TEST_TRUE(TEXT("PredictsEvent wasn't predictive. It was only supposed to signal on the client"), ServerTestPhysicsPredictsComp->Cpp_Marker == 0);
						}

						PredictsTickAll();

						{
							SERVER_SCOPE();

							TNotNull<verse::subscribable_event_intrnl*> PredictsEvent = CastChecked<verse::subscribable_event_intrnl>(ServerTestPhysicsPredictsComp->PredictsEvent.Get().GetObject().Get());
							PredictsEvent->Signal(FVerseValue(verse::tuple<>{}));
							ENTITY_TEST_TRUE(TEXT("PredictsEvent didn't signal on the server"), ServerTestPhysicsPredictsComp->Cpp_Marker == 1);
						}
					});
#endif
			});
	}
}

#undef TEST_PHYS_TASK
#undef SERVER_SCOPE
#undef CLIENT_SCOPE

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
