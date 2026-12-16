// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UbaBinaryReaderWriter.h"
#include "UbaConfig.h"
#include "UbaEnvironment.h"
#include "UbaFile.h"
#include "UbaFileAccessor.h"
#include "UbaNetworkMessage.h"
#include "UbaNetworkServer.h"
#include "UbaProcess.h"
#include "UbaScheduler.h"
#include "UbaSessionServer.h"
#include "UbaTest.h"

UBA_DEFINE_TEST_GROUP(Scheduler, 140)

namespace uba
{
	static bool WriteUtf8TestFile(Logger& logger, const tchar* fileName, StringView contents)
	{
		Vector<u8> data;
		data.resize(GetUtf8WrittenBytes(contents.data, contents.count));
		BinaryWriter writer(data.data(), 0, data.size());
		writer.WriteUtf8String(contents.data, contents.count);

		FileAccessor file(logger, fileName);
		if (!file.CreateMemoryWrite(false, DefaultAttributes(), data.size()))
			return false;
		memcpy(file.GetData(), data.data(), data.size());
		return file.Close();
	}

	// Exercise real scheduler callbacks without depending on a network outage or
	// memory pressure to cancel the local copy at exactly the wrong moment.
	struct SchedulerTestAccess
	{
		enum ReturnOrder { LocalFirst, RemoteFirst, Overlapping };

		// Read after Stop, where the shutdown check has run
		static u64 GetLeakedMemGroupProcessCounts(Scheduler& scheduler) { return scheduler.m_memoryWatchdog.GetLeakedProcessCounts(); }
		static u64 GetKilledPeakReserve(Scheduler& scheduler) { return scheduler.m_memoryWatchdog.GetKilledPeakReserve(); }
		static void SetKilledPeakReserve(Scheduler& scheduler, u64 reserve)
		{
			auto& watchdog = scheduler.m_memoryWatchdog;
			watchdog.m_killedPeakHold = reserve;
			watchdog.m_killedPeakHoldBase = watchdog.m_localFreedTotal;
		}
		static SchedulerStats& Stats(Scheduler& scheduler) { return scheduler.m_stats; }

		class ReturningProcess final : public Process
		{
		public:
			ReturningProcess(Scheduler& scheduler, const ProcessStartInfo& info, bool remote, ManualResetEvent* atTransfer = nullptr, ManualResetEvent* allowTransfer = nullptr, u64 peakMemory = 0)
			: m_scheduler(scheduler), m_info(info), m_remote(remote), m_atTransfer(atTransfer), m_allowTransfer(allowTransfer), m_peakMemory(peakMemory) {}

			const ProcessStartInfo& GetStartInfo() const override { return m_info; }
			u64 GetPeakMemory() const override { return m_peakMemory; }
			const Vector<ProcessLogLine>& GetLogLines() const override { return m_logLines; }
			const Vector<u8>& GetTrackedInputs() const override { return m_files; }
			const Vector<u8>& GetTrackedOutputs() const override { return m_files; }
			u32 GetExitCode() override { return ProcessCancelExitCode; }
			bool HasExited() override
			{
				if (m_watchedRefCount)
					m_refCountAtExitCheck = *m_watchedRefCount;
				return m_exited;
			}
			bool IsRemote() const override
			{
				// ProcessExited queries IsRemote a second time after decrementing
				// processCount, just before taking m_racingProcessesLock.
				if (m_remote && ++m_remoteQueries == 2 && m_atTransfer)
				{
					m_atTransfer->Set();
					m_allowTransfer->IsSet();
				}
				return m_remote;
			}
			// LocalProcessExit reads ProcessImpl stats off any local handle that is not FromCache or Skipped, and this is not a ProcessImpl
			ProcessExecutionType GetExecutionType() const override { return m_remote ? ProcessExecutionType_Remote : ProcessExecutionType_Skipped; }
			bool Cancel() override
			{
				// A remote cancellation calls back inline. A local cancellation
				// completes after ProcessReturned releases m_wasReturnedLock.
				if (m_remote)
					Complete();
				return true;
			}
			bool WaitForExit(u32) override { Complete(); return true; }
			void SetExited() { m_exited = true; }
			void WatchRefCount(const Atomic<u32>& refCount) { m_watchedRefCount = &refCount; }
			u32 GetRefCountAtExitCheck() const { return m_refCountAtExitCheck; }

		private:
			void Complete()
			{
				if (m_exited)
					return;
				ProcessHandle handle(this);
				m_scheduler.ProcessExited((Scheduler::ExitProcessInfo*)m_info.userData, handle);
				m_exited = true;
			}

			Scheduler& m_scheduler;
			ProcessStartInfo m_info;
			bool m_remote;
			bool m_exited = false;
			mutable u32 m_remoteQueries = 0;
			ManualResetEvent* m_atTransfer;
			ManualResetEvent* m_allowTransfer;
			u64 m_peakMemory;
			const Atomic<u32>* m_watchedRefCount = nullptr;
			u32 m_refCountAtExitCheck = 0;
			Vector<ProcessLogLine> m_logLines;
			Vector<u8> m_files;
		};

		static bool RunReturnedRace(LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, ReturnOrder order)
		{
			SchedulerCreateInfo createInfo(session);
			createInfo.memWatchdog = false;
			createInfo.maxRacingPercent = 0;
			Scheduler scheduler(createInfo);

			ProcessStartInfo processInfo;
			processInfo.application = GetSystemApplication();
			processInfo.arguments = GetSystemArguments();
			processInfo.workingDir = workingDir;
			processInfo.description = TC("Disconnect racing regression");
			constexpr u64 Gb = 1024ull * 1024 * 1024;
			EnqueueProcessInfo enqueueInfo(processInfo);
			enqueueInfo.predictedMemoryUsage = 1 * Gb;
			u32 index = scheduler.EnqueueProcess(enqueueInfo);
			auto& entry = scheduler.m_processEntries[index];
			scheduler.EraseFromQueue(scheduler.GetReadyToRunQueue(entry), index);
			entry.runStatus = Scheduler::RunStatus_Running;
			scheduler.TransitionStats(entry, Scheduler::StatsState_Active, 1.0f);
			scheduler.StatsRunning(scheduler.m_stats, Scheduler::Category_Remote, 1, 1.0f);
			scheduler.m_activeRacingProcessWeight = 1.0f;

			// Keep one reference ourselves, in addition to the two exit callbacks.
			Scheduler::ExitProcessInfo exitInfo;
			exitInfo.scheduler = &scheduler;
			exitInfo.startInfo = entry.info;
			exitInfo.refCount = 3;
			exitInfo.processIndex = index;
			exitInfo.processCount = 2;
			exitInfo.runningCategory = Scheduler::Category_Remote;
			processInfo.userData = &exitInfo;

			// Make a RED failure report normally instead of asserting during Stop.
			auto cleanup = MakeGuard([&]() { entry.runStatus = Scheduler::RunStatus_Skipped; });
			ManualResetEvent atTransfer(EventCreate);
			ManualResetEvent allowTransfer(EventCreate);
			auto localProcess = new ReturningProcess(scheduler, processInfo, false, nullptr, nullptr, 3 * Gb);
			auto remoteProcess = new ReturningProcess(scheduler, processInfo, true,
				order == Overlapping ? &atTransfer : nullptr, &allowTransfer);
			ProcessHandle local(localProcess);
			ProcessHandle remote(remoteProcess);

			bool localReturned = false;
			bool remoteReturned = false;
			if (order == Overlapping)
			{
				// The memory/racing watchdog holds this lock until local
				// ProcessReturned finishes. Pause the disconnect's first exit
				// callback while the local callback consumes the last process.
				SCOPED_FUTEX(scheduler.m_racingProcessesLock, lock);
				Thread disconnect([&]() { remoteReturned = scheduler.ProcessReturned(*remoteProcess, false); return 0; }, TC("UbaTestDisconnect"));
				atTransfer.IsSet();
				localReturned = scheduler.ProcessReturned(*localProcess, true);
				lock.Leave();
				allowTransfer.Set();
				disconnect.Wait();
			}
			else if (order == LocalFirst)
			{
				localReturned = scheduler.ProcessReturned(*localProcess, true);
				remoteReturned = scheduler.ProcessReturned(*remoteProcess, false);
			}
			else
			{
				remoteReturned = scheduler.ProcessReturned(*remoteProcess, false);
				localReturned = scheduler.ProcessReturned(*localProcess, true);
			}

			CHECK_TRUE(localReturned && remoteReturned);
			CHECK_TRUE(exitInfo.processCount == 0);
			CHECK_TRUE(exitInfo.refCount == 1);
			CHECK_TRUE(entry.runStatus == Scheduler::RunStatus_QueuedForRun);
			CHECK_TRUE(scheduler.GetQueueCount(scheduler.GetReadyToRunQueue(entry)) == 1);
			CHECK_TRUE(Scheduler::GetMemoryAction(entry.info).predictedMemoryUsage == 3 * Gb); // Whichever copy owned the requeue
			CHECK_TRUE(scheduler.m_activeLocalProcessWeight == 0.0f);
			CHECK_TRUE(scheduler.m_activeRacingProcessWeight == 0.0f);
			CHECK_TRUE(scheduler.m_stats.runningLocalCount == 0);
			CHECK_TRUE(scheduler.m_stats.runningRemoteCount == 0);
			CHECK_TRUE(scheduler.m_stats.runningLocalWeight == 0.0f);
			CHECK_TRUE(scheduler.m_stats.runningRemoteWeight == 0.0f);
			CHECK_TRUE(scheduler.m_updateThreadWakeup.IsSet(0));
			scheduler.m_updateThreadWakeup.Set(); // Restore the auto-reset wakeup consumed by the check.

			// Finally run the returned entry for real and require exactly one
			// completion, rather than merely checking an internal queue flag.
			cleanup.Cancel();
			ManualResetEvent finished(EventCreate);
			Atomic<u32> completionCount = 0;
			scheduler.SetProcessFinishedCallback([&](u32, const ProcessHandle&) { ++completionCount; finished.Set(); });
			scheduler.Start();
			finished.IsSet();
			scheduler.Stop();
			CHECK_TRUE(completionCount == 1);
			CHECK_TRUE(scheduler.m_finishedProcesses == 1);
			return true;
		}

		// A local return is a memory kill. Rerunning with the old prediction starts the process straight back into the shortage that killed it
		static bool RunLocalReturnRaisesPrediction(LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir)
		{
			constexpr u64 Gb = 1024ull * 1024 * 1024;
			SchedulerCreateInfo createInfo(session);
			createInfo.memWatchdog = false;
			Scheduler scheduler(createInfo);

			StringBuffer<> testApp;
			GetTestAppPath(logger, testApp);

			ProcessStartInfo processInfo;
			processInfo.application = testApp.data;
			processInfo.arguments = TC("sleep=10");
			processInfo.workingDir = workingDir;
			processInfo.description = TC("Memory kill return");
			EnqueueProcessInfo enqueueInfo(processInfo);
			enqueueInfo.predictedMemoryUsage = 1 * Gb;
			u32 index = scheduler.EnqueueProcess(enqueueInfo);
			auto& entry = scheduler.m_processEntries[index];
			scheduler.EraseFromQueue(scheduler.GetReadyToRunQueue(entry), index);
			entry.runStatus = Scheduler::RunStatus_Running;
			scheduler.TransitionStats(entry, Scheduler::StatsState_Active, 1.0f);
			scheduler.StatsRunning(scheduler.m_stats, Scheduler::Category_Local, 1, 1.0f);
			scheduler.m_activeLocalProcessWeight = 1.0f;

			// One reference is ours, the other belongs to the exit callback
			Scheduler::ExitProcessInfo exitInfo;
			exitInfo.scheduler = &scheduler;
			exitInfo.startInfo = entry.info;
			exitInfo.refCount = 2;
			exitInfo.processIndex = index;
			exitInfo.runningCategory = Scheduler::Category_Local;
			processInfo.userData = &exitInfo;

			// The rerun's start would ask the callback again if the raise had not already, and its answer would replace the peak
			Atomic<u32> predictionQueries = 0;
			scheduler.SetPredictedMemoryCallback([&](void*) { ++predictionQueries; return 1 * Gb; });

			auto cleanup = MakeGuard([&]() { entry.runStatus = Scheduler::RunStatus_Skipped; });
			auto localProcess = new ReturningProcess(scheduler, processInfo, false, nullptr, nullptr, 3 * Gb);
			ProcessHandle local(localProcess);

			CHECK_TRUE(scheduler.ProcessReturned(*localProcess, true));
			CHECK_TRUE(exitInfo.refCount == 1);
			CHECK_TRUE(entry.runStatus == Scheduler::RunStatus_QueuedForRun);
			CHECK_TRUE(Scheduler::GetMemoryAction(entry.info).predictedMemoryUsage == 3 * Gb);
			CHECK_TRUE(predictionQueries == 1);

			cleanup.Cancel();
			ManualResetEvent finished(EventCreate);
			Atomic<u32> completionCount = 0;
			Atomic<u32> completionExitCode = ~0u;
			scheduler.SetProcessFinishedCallback([&](u32, const ProcessHandle& ph) { completionExitCode = ph.GetExitCode(); ++completionCount; finished.Set(); });
			scheduler.Start();
			finished.IsSet();
			scheduler.Stop();
			CHECK_TRUE(completionCount == 1);
			CHECK_TRUE(completionExitCode == 0);
			CHECK_TRUE(predictionQueries == 1);
			return true;
		}

		// A memory or racing kill can pick a local process whose exit callback already deleted its ExitProcessInfo, which
		// the start info still points at. Taking a reference on it frees it a second time
		static bool RunReturnExitedLocalProcess(LoggerWithWriter& logger, SessionServer& session)
		{
			SchedulerCreateInfo createInfo(session);
			createInfo.memWatchdog = false;
			Scheduler scheduler(createInfo);

			// Stands in for the freed memory, with contents that would let the return go through
			Scheduler::ExitProcessInfo exitInfo;
			exitInfo.scheduler = &scheduler;
			exitInfo.processIndex = 0;
			exitInfo.processCount = 0;
			exitInfo.runningCategory = Scheduler::Category_Remote;

			ProcessStartInfo processInfo;
			processInfo.userData = &exitInfo;
			auto localProcess = new ReturningProcess(scheduler, processInfo, false);
			ProcessHandle local(localProcess);
			localProcess->SetExited();
			localProcess->WatchRefCount(exitInfo.refCount);

			CHECK_TRUE(!scheduler.ProcessReturned(*localProcess, true));
			CHECK_TRUE(localProcess->GetRefCountAtExitCheck() == 1); // No reference may be taken before the exit check
			CHECK_TRUE(exitInfo.refCount == 1);
			CHECK_TRUE(!exitInfo.wasReturned);
			return true;
		}

		// A racing local copy that loses exits cancelled without being returned, and frees memory a memory kill holds spawns back for
		static bool RunLostLocalRace(LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir)
		{
			SchedulerCreateInfo createInfo(session);
			createInfo.memWatchdog = false;
			createInfo.maxRacingPercent = 0;
			Scheduler scheduler(createInfo);

			StringBuffer<> testApp;
			GetTestAppPath(logger, testApp);

			ProcessStartInfo processInfo;
			processInfo.application = testApp.data;
			processInfo.arguments = TC("sleep=10");
			processInfo.workingDir = workingDir;
			processInfo.description = TC("Lost local race");
			EnqueueProcessInfo enqueueInfo(processInfo);
			u32 index = scheduler.EnqueueProcess(enqueueInfo);
			auto& entry = scheduler.m_processEntries[index];
			scheduler.EraseFromQueue(scheduler.GetReadyToRunQueue(entry), index);
			entry.runStatus = Scheduler::RunStatus_Running;
			scheduler.TransitionStats(entry, Scheduler::StatsState_Active, 1.0f);
			scheduler.StatsRunning(scheduler.m_stats, Scheduler::Category_Remote, 1, 1.0f);
			scheduler.m_activeRacingProcessWeight = 1.0f;

			// Keep one reference ourselves, in addition to the two exit callbacks.
			Scheduler::ExitProcessInfo exitInfo;
			exitInfo.scheduler = &scheduler;
			exitInfo.startInfo = entry.info;
			exitInfo.refCount = 3;
			exitInfo.processIndex = index;
			exitInfo.processCount = 2;
			exitInfo.runningCategory = Scheduler::Category_Remote;

			auto cleanup = MakeGuard([&]() { entry.runStatus = Scheduler::RunStatus_Skipped; });
			constexpr u64 Reserve = 1ull << 50;
			SetKilledPeakReserve(scheduler, Reserve);

			// The local copy must be running natively when it loses, or it frees nothing
			ManualResetEvent created(EventCreate);
			session.SetNativeProcessCreatedFunc([&](ProcessImpl&) { created.Set(); });
			auto createdGuard = MakeGuard([&]() { session.SetNativeProcessCreatedFunc({}); });

			ProcessStartInfo localInfo = processInfo;
			localInfo.arguments = TC("sleep=30000");
			localInfo.userData = &exitInfo;
			localInfo.exitedFunc = [](void* userData, const ProcessHandle& handle, ProcessExitedResponse&)
				{
					auto ei = (Scheduler::ExitProcessInfo*)userData;
					ei->scheduler->ProcessExited(ei, handle);
				};
			ProcessHandle local = session.RunProcess(localInfo, true, true);
			auto localGuard = MakeGuard([&]() { local.Cancel(); local.WaitForExit(60'000); }); // Its exit callback points at exitInfo
			CHECK_TRUE(created.IsSet(60'000));
			CHECK_TRUE(local.Cancel());
			CHECK_TRUE(local.WaitForExit(60'000));
			createdGuard.Execute(); // Only now has the process thread left the callback
			CHECK_TRUE(exitInfo.processCount == 1);
			CHECK_TRUE(local.GetPeakMemory() != 0);
			CHECK_TRUE(GetKilledPeakReserve(scheduler) == Reserve - local.GetPeakMemory());

			// The remote copy still owns the action. Returning it requeues the entry, which then runs for real
			processInfo.userData = &exitInfo;
			auto remoteProcess = new ReturningProcess(scheduler, processInfo, true);
			ProcessHandle remote(remoteProcess);
			CHECK_TRUE(scheduler.ProcessReturned(*remoteProcess, false));
			CHECK_TRUE(exitInfo.processCount == 0);
			CHECK_TRUE(exitInfo.refCount == 1);
			CHECK_TRUE(entry.runStatus == Scheduler::RunStatus_QueuedForRun);
			CHECK_TRUE(scheduler.m_activeRacingProcessWeight == 0.0f);

			cleanup.Cancel();
			ManualResetEvent finished(EventCreate);
			Atomic<u32> completionCount = 0;
			Atomic<u32> completionExitCode = ~0u;
			scheduler.SetProcessFinishedCallback([&](u32, const ProcessHandle& ph) { completionExitCode = ph.GetExitCode(); ++completionCount; finished.Set(); });
			scheduler.Start();
			finished.IsSet();
			scheduler.Stop();
			CHECK_TRUE(completionCount == 1);
			CHECK_TRUE(completionExitCode == 0);
			return true;
		}

		static bool RunWeightReturnsToZero(LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, bool remote)
		{
			SchedulerCreateInfo info(session);
			info.maxLocalProcessors = remote ? 0 : 2;
			info.memWatchdog = false;
			// Declared first: the scheduler's destructor can still call the finished callback
			constexpr u32 ProcessCount = 3;
			ManualResetEvent done(EventCreate);
			Atomic<u32> finished = 0;
			Scheduler scheduler(info);

			ProcessStartInfo processInfo;
			processInfo.application = GetSystemApplication();
			processInfo.arguments = GetSystemArguments();
			processInfo.workingDir = workingDir;

			scheduler.SetProcessFinishedCallback([&](u32, const ProcessHandle&) { if (++finished == ProcessCount) done.Set(); });
			for (u32 i = 0; i != ProcessCount; ++i)
			{
				EnqueueProcessInfo epi(processInfo);
				epi.weight = 2.0f;
				epi.canExecuteRemotely = remote;
				scheduler.EnqueueProcess(epi);
			}

			float total, crossArchitecture, crossPlatform, crossArchAndPlatform;
			scheduler.GetProcessWeightRemainingRemotely(total, crossArchitecture, crossPlatform, crossArchAndPlatform);
			CHECK_TRUE(total == (remote ? 6.0f : 0.0f));

			scheduler.Start();
			if (!done.IsSet(60'000))
			{
				scheduler.Cancel();
				return logger.Error(TC("Weighted processes did not finish (%u of %u)"), u32(finished), ProcessCount);
			}

			scheduler.GetProcessWeightRemainingRemotely(total, crossArchitecture, crossPlatform, crossArchAndPlatform);
			CHECK_TRUE(total == 0.0f);
			CHECK_TRUE(scheduler.m_stats.runningLocalCount == 0 && scheduler.m_stats.runningRemoteCount == 0);
			CHECK_TRUE(scheduler.m_stats.runningLocalWeight == 0.0f);
			CHECK_TRUE(scheduler.m_stats.runningRemoteWeight == 0.0f);

			if (remote)
				session.GetServer().DisconnectClients();
			scheduler.Stop();
			return true;
		}

		// Pops are driven directly, so no helper has to connect and the scheduler is never started
		static bool RunHostExcludedRouting(LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir)
		{
			SchedulerCreateInfo info(session);
			info.forceRemote = true;
			Scheduler scheduler(info);

			// A pop leaves the entry running, which Stop asserts on, and nothing here ever runs it
			auto finishPopped = MakeGuard([&scheduler]()
				{
					SCOPED_FUTEX(scheduler.m_processEntriesLock, lock);
					for (auto& entry : scheduler.m_processEntries)
						if (entry.runStatus == Scheduler::RunStatus_Running)
							entry.runStatus = Scheduler::RunStatus_Skipped;
				});

			StringBuffer<> testApp;
			GetTestAppPath(logger, testApp);
			StringBuffer<> testAppDir;
			testAppDir.AppendDir(testApp);

			// Another operating system is never a kind the host can launch, whatever the host is
			OperatingSystem otherOs = IsWindows ? OperatingSystem::Linux : OperatingSystem::Windows;
			CHECK_TRUE(session.RegisterCrossArchitectureMapping(testAppDir.data, testAppDir.data, otherOs, HostProcessorArchitecture));

			ProcessStartInfo processInfo;
			processInfo.application = testApp.data;
			processInfo.workingDir = workingDir;

			CrossCapabilities hostBit = MakeCrossCapability(HostOperatingSystem, HostProcessorArchitecture);
			CrossCapabilities otherBit = MakeCrossCapability(otherOs, HostProcessorArchitecture);
			auto enqueue = [&](CrossCapabilities caps)
				{
					EnqueueProcessInfo epi(processInfo);
					epi.crossCapabilities = caps;
					return scheduler.EnqueueProcess(epi);
				};
			auto pop = [&](bool isLocal, OperatingSystem os)
				{
					SCOPED_FUTEX(scheduler.m_processEntriesLock, lock);
					Scheduler::RunStatus prevStatus;
					bool memoryBlocked;
					Scheduler::ProcessLink* skipFirstDependent = nullptr;
					return scheduler.PopProcessNoLock(isLocal, os, HostProcessorArchitecture, prevStatus, 0, memoryBlocked, skipFirstDependent);
				};

			u32 legacy = enqueue(0);
			u32 shared = enqueue(hostBit | otherBit);
			u32 excluded = enqueue(otherBit);
			CHECK_TRUE(&scheduler.GetReadyToRunQueue(scheduler.m_processEntries[excluded]) == &scheduler.m_readyToRunHostExcluded);

			CHECK_TRUE(pop(false, HostOperatingSystem) == legacy);
			CHECK_TRUE(pop(false, HostOperatingSystem) == shared);
			CHECK_TRUE(pop(false, HostOperatingSystem) == ~0u);
			CHECK_TRUE(pop(false, otherOs) == excluded);

			// Under force remote the host only takes what no helper that has asked for work can run
			scheduler.m_hadMatchingSystemRequest = true;
			scheduler.m_requestedHelperCaps = hostBit;
			u32 unreachable = enqueue(otherBit);
			CHECK_TRUE(pop(true, HostOperatingSystem) == unreachable);

			scheduler.m_requestedHelperCaps = hostBit | otherBit;
			enqueue(otherBit);
			CHECK_TRUE(pop(true, HostOperatingSystem) == ~0u);
			return true;
		}

		enum RerunFrom { RerunFrom_Download, RerunFrom_Drain, RerunFrom_RemoteRun, RerunFrom_LocalRun };

		static bool RunRerunRouting(LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, RerunFrom from, bool cancelInCallback = false)
		{
			bool fromCache = from == RerunFrom_Download || from == RerunFrom_Drain;

			SchedulerCreateInfo info(session);
			info.memWatchdog = false;
			Scheduler scheduler(info);
			auto& stats = scheduler.m_stats;

			auto finishAll = MakeGuard([&scheduler]()
				{
					SCOPED_FUTEX(scheduler.m_processEntriesLock, lock);
					for (auto& entry : scheduler.m_processEntries)
						if (entry.runStatus <= Scheduler::RunStatus_Running)
							entry.runStatus = Scheduler::RunStatus_Skipped;
				});

			ProcessStartInfo processInfo;
			processInfo.application = GetSystemApplication();
			processInfo.arguments = GetSystemArguments();
			processInfo.workingDir = workingDir;
			processInfo.userData = cancelInCallback ? &scheduler : nullptr;
			processInfo.exitedFunc = [](void* userData, const ProcessHandle&, ProcessExitedResponse& response)
				{
					if (userData)
						((Scheduler*)userData)->Cancel();
					response = ProcessExitedResponse_RerunLocal;
				};
			EnqueueProcessInfo enqueueInfo(processInfo);
			u32 index = scheduler.EnqueueProcess(enqueueInfo);

			auto pop = [&](bool isLocal)
				{
					SCOPED_FUTEX(scheduler.m_processEntriesLock, lock);
					Scheduler::RunStatus prevStatus;
					bool memoryBlocked;
					Scheduler::ProcessLink* skipFirstDependent = nullptr;
					return scheduler.PopProcessNoLock(isLocal, HostOperatingSystem, HostProcessorArchitecture, prevStatus, 0, memoryBlocked, skipFirstDependent);
				};

			Scheduler::ExitProcessInfo exitInfo;
			exitInfo.scheduler = &scheduler;
			exitInfo.startInfo = scheduler.m_processEntries[index].info;
			exitInfo.processIndex = index;

			if (fromCache)
			{
				auto& entry = scheduler.m_processEntries[index];
				scheduler.EraseFromQueue(scheduler.GetReadyToRunQueue(entry), index);
				scheduler.TransitionStats(entry, Scheduler::StatsState_Pending, 1.0f);
				if (from == RerunFrom_Download)
				{
					entry.cacheStatus = Scheduler::CacheStatus_Downloading;
					stats.activeCacheQueries = 1;
				}
				else
				{
					// A speculative hit whose dependencies have all finished
					entry.cacheStatus = Scheduler::CacheStatus_PendingCompletion;
					Scheduler::GetCacheFetchInfo(*entry.info) = scheduler.CreateCacheFetchInfo(*entry.info, NormalPriority);
					scheduler.AddToQueue(scheduler.m_readyToCompleteFromCache, index);
				}
			}
			else
			{
				bool ranRemote = from == RerunFrom_RemoteRun;
				CHECK_TRUE(pop(!ranRemote) == index);
				scheduler.TransitionStats(scheduler.m_processEntries[index], Scheduler::StatsState_Active, 1.0f);
				exitInfo.runningCategory = ranRemote ? Scheduler::Category_Remote : Scheduler::Category_Local;
				scheduler.StatsRunning(stats, exitInfo.runningCategory, 1, 1.0f);
			}

			if (from == RerunFrom_Drain)
				CHECK_TRUE(scheduler.DrainCompleteFromCache());
			else
			{
				auto process = new ReturningProcess(scheduler, processInfo, from == RerunFrom_RemoteRun);
				ProcessHandle processHandle(process);
				scheduler.ExitProcess(exitInfo, *process, fromCache ? 0 : 1, fromCache);
			}

			auto& entry = scheduler.m_processEntries[index];
			CHECK_TRUE(entry.runStatus == Scheduler::RunStatus_QueuedForRun);
			CHECK_TRUE(entry.cacheStatus == Scheduler::CacheStatus_Failed);
			CHECK_TRUE(entry.info && !Scheduler::GetCacheFetchInfo(*entry.info));
			CHECK_TRUE(stats.pendingRemoteCount == 0 && stats.activeRemoteCount == 0);
			CHECK_TRUE(stats.runningLocalCount == 0 && stats.runningRemoteCount == 0);
			CHECK_TRUE(stats.activeCacheQueries == 0);
			CHECK_TRUE(scheduler.m_activeLocalProcessWeight == 0.0f);
			CHECK_TRUE(scheduler.GetQueueCount(scheduler.m_readyToCompleteFromCache) == 0);

			float remoteWeight, crossArch, crossPlatform;
			scheduler.GetProcessWeightThatCanRunRemotelyNow(remoteWeight, crossArch, crossPlatform);
			if (cancelInCallback)
			{
				CHECK_TRUE(scheduler.GetQueueCount(scheduler.m_readyToSkip) == 1);
				CHECK_TRUE(stats.readyLocalCount == 0 && stats.readyRemoteCount == 0 && stats.pendingLocalCount == 0);
				CHECK_TRUE(remoteWeight == 0.0f);
				CHECK_TRUE(pop(true) == index);
				CHECK_TRUE(entry.runStatus == Scheduler::RunStatus_Skipped);
			}
			else if (from != RerunFrom_RemoteRun)
			{
				// A rejected hit, or a host run asked to rerun, keeps its category so a helper can take it
				CHECK_TRUE(entry.category == Scheduler::Category_Remote);
				CHECK_TRUE(stats.readyRemoteCount == 1 && stats.readyLocalCount == 0);
				CHECK_TRUE(remoteWeight == 1.0f);
				CHECK_TRUE(pop(false) == index);
			}
			else
			{
				CHECK_TRUE(entry.category == Scheduler::Category_Local);
				CHECK_TRUE(stats.readyLocalCount == 1 && stats.readyRemoteCount == 0);
				CHECK_TRUE(remoteWeight == 0.0f);
				CHECK_TRUE(pop(false) == ~0u);
				CHECK_TRUE(pop(true) == index);
			}
			return true;
		}
	};

	UBA_TEST(Scheduler, RejectedCacheHitStaysRemote)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunRerunRouting(logger, session, workingDir, SchedulerTestAccess::RerunFrom_Download); });
	}

	UBA_TEST(Scheduler, RejectedSpeculativeCacheHitStaysRemote)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunRerunRouting(logger, session, workingDir, SchedulerTestAccess::RerunFrom_Drain); });
	}

	UBA_TEST(Scheduler, RemoteFailureRerunsLocal)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunRerunRouting(logger, session, workingDir, SchedulerTestAccess::RerunFrom_RemoteRun); });
	}

	UBA_TEST(Scheduler, LocalFailureRerunStaysRemote)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunRerunRouting(logger, session, workingDir, SchedulerTestAccess::RerunFrom_LocalRun); });
	}

	UBA_TEST(Scheduler, RejectedCacheHitCancelledInCallbackIsSkipped)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunRerunRouting(logger, session, workingDir, SchedulerTestAccess::RerunFrom_Download, true); });
	}

	UBA_TEST(Scheduler, RejectedSpeculativeCacheHitCancelledInCallbackIsSkipped)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunRerunRouting(logger, session, workingDir, SchedulerTestAccess::RerunFrom_Drain, true); });
	}

	UBA_TEST(Scheduler, RemoteFailureRerunCancelledInCallbackIsSkipped)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunRerunRouting(logger, session, workingDir, SchedulerTestAccess::RerunFrom_RemoteRun, true); });
	}

	UBA_TEST(Scheduler, HostExcludedRouting)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunHostExcludedRouting(logger, session, workingDir); });
	}

	UBA_TEST(Scheduler, DisconnectRacingLocalFirst)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunReturnedRace(logger, session, workingDir, SchedulerTestAccess::LocalFirst); });
	}

	UBA_TEST(Scheduler, DisconnectRacingRemoteFirst)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunReturnedRace(logger, session, workingDir, SchedulerTestAccess::RemoteFirst); });
	}

	UBA_TEST(Scheduler, DisconnectRacingOverlapping)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunReturnedRace(logger, session, workingDir, SchedulerTestAccess::Overlapping); });
	}

	UBA_TEST(Scheduler, MemoryKillReturnRaisesPrediction)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunLocalReturnRaisesPrediction(logger, session, workingDir); });
	}

	UBA_TEST(Scheduler, ReturnExitedLocalProcess)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar*, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunReturnExitedLocalProcess(logger, session); });
	}

	UBA_TEST(Scheduler, LostLocalRaceFreesKilledPeakHold)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunLostLocalRace(logger, session, workingDir); });
	}

	UBA_TEST(Scheduler, RemainingRemoteWeightAfterRemoteRun)
	{
		return RunRemote(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunWeightReturnsToZero(logger, session, workingDir, true); });
	}

	UBA_TEST(Scheduler, RunningWeightAfterLocalRun)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{ return SchedulerTestAccess::RunWeightReturnsToZero(logger, session, workingDir, false); });
	}

	UBA_TEST(Scheduler, RemainingRemoteWeight)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{
				SchedulerCreateInfo info(session);
				Scheduler scheduler(info);

				ProcessStartInfo processInfo;
				processInfo.application = GetSystemApplication();
				processInfo.workingDir = workingDir;
				processInfo.arguments = GetSystemArguments();

				EnqueueProcessInfo ready(processInfo);
				ready.weight = 2.0f;
				u32 readyIndex = scheduler.EnqueueProcess(ready);

				EnqueueProcessInfo blocked(processInfo);
				blocked.weight = 3.0f;
				blocked.dependencies = &readyIndex;
				blocked.dependencyCount = 1;
				scheduler.EnqueueProcess(blocked);

				EnqueueProcessInfo localOnly(processInfo);
				localOnly.weight = 5.0f;
				localOnly.canExecuteRemotely = false;
				scheduler.EnqueueProcess(localOnly);

				EnqueueProcessInfo crossPlatform(processInfo);
				crossPlatform.weight = 7.0f;
				crossPlatform.canCrossPlatform = true;
				scheduler.EnqueueProcess(crossPlatform);

				float total, crossArchitecture, crossPlatformWeight, crossArchAndPlatform;
				scheduler.GetProcessWeightThatCanRunRemotelyNow(total, crossArchitecture, crossPlatformWeight, crossArchAndPlatform);
				CHECK_TRUE(total == 9.0f);
				CHECK_TRUE(crossPlatformWeight == 7.0f);

				scheduler.GetProcessWeightRemainingRemotely(total, crossArchitecture, crossPlatformWeight, crossArchAndPlatform);
				CHECK_TRUE(total == 12.0f);
				CHECK_TRUE(crossPlatformWeight == 7.0f);
				CHECK_TRUE(crossArchitecture == 0.0f);
				CHECK_TRUE(crossArchAndPlatform == 0.0f);

				// Float residue and negative weights read as zero
				CHECK_TRUE(SchedulerTestAccess::Stats(scheduler).pendingRemoteCrossArchCount == 0);
				SchedulerTestAccess::Stats(scheduler).pendingRemoteCrossArchWeight = 2.4e-7f;
				SchedulerTestAccess::Stats(scheduler).readyRemoteCrossPlatformWeight = -0.5f;
				scheduler.GetProcessWeightRemainingRemotely(total, crossArchitecture, crossPlatformWeight, crossArchAndPlatform);
				CHECK_TRUE(crossArchitecture == 0.0f);
				CHECK_TRUE(crossPlatformWeight == 0.0f);
				CHECK_TRUE(total == 5.0f);

				session.DisableRemoteExecution();
				scheduler.GetProcessWeightRemainingRemotely(total, crossArchitecture, crossPlatformWeight, crossArchAndPlatform);
				CHECK_TRUE(total == 0.0f);
				return true;
			});
	}

	UBA_TEST(Scheduler, Local)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction& runProcess, uintptr_t extraData)
			{
				SchedulerCreateInfo info(session);
				Scheduler scheduler(info);

				ProcessStartInfo processInfo;
				processInfo.application = GetSystemApplication();
				processInfo.workingDir = workingDir;
				processInfo.arguments = GetSystemArguments();

				EnqueueProcessInfo epi(processInfo);
				scheduler.EnqueueProcess(epi);
				scheduler.Start();

				u32 queued, activeLocal, activeRemote, finished;
				do { scheduler.GetStats(queued, activeLocal, activeRemote, finished); } while (finished != 1);

				scheduler.Stop();
				return true;
			});
	}

	UBA_TEST(Scheduler, EnqueueFromFileKnownInputs)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{
				StringBuffer<> knownInputsFile;
				knownInputsFile.Append(workingDir).EnsureEndsWithSlash().Append(TCV("KnownInputs.txt"));
				CHECK_TRUE(WriteUtf8TestFile(logger, knownInputsFile.data, TCV("First.h\nSecond.hpp\n")));
				StringBuffer<> commonKnownInputsFile;
				commonKnownInputsFile.Append(workingDir).EnsureEndsWithSlash().Append(TCV("CommonKnownInputs.txt"));
				StringBuffer<> commonKnownInputs;
				commonKnownInputs.Append(knownInputsFile).Append('\n');
				CHECK_TRUE(WriteUtf8TestFile(logger, commonKnownInputsFile.data, commonKnownInputs));

				StringBuffer<> yamlFile;
				yamlFile.Append(workingDir).EnsureEndsWithSlash().Append(TCV("Actions.yaml"));
				StringBuffer<16 * 1024> yaml;
				yaml.Append(TCV("knowninputsfile: ")).Append(commonKnownInputsFile).Append('\n');
				yaml.Append(TCV("processes:\n"));
				for (u32 i = 0; i != 2; ++i)
				{
					yaml.Appendf(TC("  - id: %u\n"), i);
					yaml.Append(TCV("    app: ")).Append(GetSystemApplication()).Append('\n');
					yaml.Append(TCV("    dir: ")).Append(workingDir).Append('\n');
					yaml.Append(TCV("    knowninputsfile: ")).Append(knownInputsFile).Append('\n');
				}
				CHECK_TRUE(WriteUtf8TestFile(logger, yamlFile.data, yaml));

				SchedulerCreateInfo info(session);
				Scheduler scheduler(info);
				u32 enqueueCount = 0;
				bool callbackSucceeded = true;
				CHECK_TRUE(scheduler.EnqueueFromFile(yamlFile.data, [&](EnqueueProcessInfo& epi)
					{
						callbackSucceeded &= epi.knownInputsCount == 2;
						callbackSucceeded &= epi.knownInputsBytes == (TStrlen(TC("First.h")) + TStrlen(TC("Second.hpp")) + 3) * sizeof(tchar);
						const tchar* knownInput = (const tchar*)epi.knownInputs;
						callbackSucceeded &= knownInput && Equals(knownInput, TC("First.h"));
						if (knownInput)
						{
							knownInput += TStrlen(knownInput) + 1;
							callbackSucceeded &= Equals(knownInput, TC("Second.hpp"));
							knownInput += TStrlen(knownInput) + 1;
							callbackSucceeded &= *knownInput == 0;
						}

						// Changing the source list after the first action proves that the second
						// action reuses the already parsed list instead of reading the file again.
						if (enqueueCount++ == 0)
							callbackSucceeded &= WriteUtf8TestFile(logger, knownInputsFile.data, TCV("Changed.h\n"));
					}));
				CHECK_TRUE(callbackSucceeded);
				CHECK_TRUE(enqueueCount == 2);
				scheduler.Cancel();
				return true;
			});
	}

	UBA_TEST(Scheduler, EnqueueFromFileOverlays)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{
				StringBuffer<> overlayDirs;
				overlayDirs.Append(workingDir).EnsureEndsWithSlash().Append(TCV("Hidden/A;")).Append(workingDir).EnsureEndsWithSlash().Append(TCV("Hidden/B"));
				StringBuffer<> overlayFiles;
				overlayFiles.Append(workingDir).EnsureEndsWithSlash().Append(TCV("Hidden/A/In.txt"));

				StringBuffer<> yamlFile;
				yamlFile.Append(workingDir).EnsureEndsWithSlash().Append(TCV("Actions.yaml"));
				StringBuffer<16 * 1024> yaml;
				yaml.Append(TCV("processes:\n"));
				for (u32 i = 0; i != 2; ++i)
				{
					yaml.Appendf(TC("  - id: %u\n"), i);
					yaml.Append(TCV("    app: ")).Append(GetSystemApplication()).Append('\n');
					yaml.Append(TCV("    dir: ")).Append(workingDir).Append('\n');
					if (i == 0)
					{
						yaml.Append(TCV("    overlaydirs: ")).Append(overlayDirs).Append('\n');
						yaml.Append(TCV("    overlayfiles: ")).Append(overlayFiles).Append('\n');
					}
				}
				CHECK_TRUE(WriteUtf8TestFile(logger, yamlFile.data, yaml));

				SchedulerCreateInfo info(session);
				Scheduler scheduler(info);
				u32 enqueueCount = 0;
				bool callbackSucceeded = true;
				CHECK_TRUE(scheduler.EnqueueFromFile(yamlFile.data, [&](EnqueueProcessInfo& epi)
					{
						const ProcessStartInfo& si = epi.info;
						if (enqueueCount++ == 0)
						{
							callbackSucceeded &= Equals(si.overlayDirs, overlayDirs.data);
							callbackSucceeded &= Equals(si.overlayFiles, overlayFiles.data);
						}
						else
						{
							callbackSucceeded &= !*si.overlayDirs;
							callbackSucceeded &= !*si.overlayFiles;
						}
					}));
				CHECK_TRUE(callbackSucceeded);
				CHECK_TRUE(enqueueCount == 2);
				scheduler.Cancel();
				return true;
			});
	}

	UBA_TEST(Scheduler, EnqueueFromFileVfs)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{
				#if PLATFORM_WINDOWS
				const tchar* vfsRoot = TC("Z:\\UEVFS\\Test");
				#else
				const tchar* vfsRoot = TC("/UEVFS/Test");
				#endif
				StringBuffer<> localRoot;
				localRoot.Append(workingDir).EnsureEndsWithSlash().Append(TCV("Local"));

				StringBuffer<> yamlFile;
				yamlFile.Append(workingDir).EnsureEndsWithSlash().Append(TCV("Actions.yaml"));
				StringBuffer<16 * 1024> yaml;
				yaml.Append(TCV("vfs:\n"));
				yaml.Append(TCV("  - id: 0\n"));
				yaml.Append(TCV("    virtual: ")).Append(vfsRoot).Append('\n');
				yaml.Append(TCV("    local: ")).Append(localRoot).Append('\n');
				yaml.Append('\n');
				// Keys can come in any order
				yaml.Append(TCV("  - local: ")).Append(workingDir).Append('\n');
				yaml.Append(TCV("    virtual: ")).Append(vfsRoot).Append(TCV("Unused\n"));
				yaml.Append(TCV("    id: 1\n"));
				yaml.Append(TCV("processes:\n"));
				// Without vfs every vfs path is mapped back to local. A longer name sharing the prefix is not a match
				yaml.Append(TCV("  - id: 0\n"));
				yaml.Append(TCV("    app: ")).Append(GetSystemApplication()).Append('\n');
				yaml.Append(TCV("    arg: \"")).Append(vfsRoot).Append(PathSeparator).Append(TCV("Foo.rsp\" ")).Append(vfsRoot).Append(TCV("X")).Append('\n');
				yaml.Append(TCV("    dir: ")).Append(vfsRoot).Append(PathSeparator).Append(TCV("Dir")).Append('\n');
				// A process runs with the roots it lists. The arguments stay virtual
				yaml.Append(TCV("  - id: 1\n"));
				yaml.Append(TCV("    app: ")).Append(GetSystemApplication()).Append('\n');
				yaml.Append(TCV("    arg: \"")).Append(vfsRoot).Append(PathSeparator).Append(TCV("Foo.rsp\"")).Append('\n');
				yaml.Append(TCV("    dir: ")).Append(vfsRoot).Append('\n');
				yaml.Append(TCV("    vfs: [0, 1]\n"));
				CHECK_TRUE(WriteUtf8TestFile(logger, yamlFile.data, yaml));

				StringBuffer<> expectedArg0;
				expectedArg0.Append('"').Append(localRoot).Append(PathSeparator).Append(TCV("Foo.rsp\" ")).Append(vfsRoot).Append(TCV("X"));
				StringBuffer<> expectedDir0;
				expectedDir0.Append(localRoot).Append(PathSeparator).Append(TCV("Dir"));
				StringBuffer<> expectedArg1;
				expectedArg1.Append('"').Append(vfsRoot).Append(PathSeparator).Append(TCV("Foo.rsp\""));

				SchedulerCreateInfo info(session);
				Scheduler scheduler(info);
				u32 enqueueCount = 0;
				bool callbackSucceeded = true;
				CHECK_TRUE(scheduler.EnqueueFromFile(yamlFile.data, [&](EnqueueProcessInfo& epi)
					{
						const ProcessStartInfo& si = epi.info;
						if (enqueueCount++ == 0)
						{
							callbackSucceeded &= Equals(si.arguments, expectedArg0.data);
							callbackSucceeded &= Equals(si.workingDir, expectedDir0.data);
							callbackSucceeded &= si.rootsHandle == 0;
						}
						else
						{
							callbackSucceeded &= Equals(si.arguments, expectedArg1.data);
							callbackSucceeded &= Equals(si.workingDir, localRoot.data);
							callbackSucceeded &= si.rootsHandle != 0;
						}
					}));
				CHECK_TRUE(callbackSucceeded);
				CHECK_TRUE(enqueueCount == 2);
				scheduler.Cancel();
				return true;
			});
	}

	UBA_TEST(Scheduler, EnqueueFromFileVfsRoots)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{
				#if PLATFORM_WINDOWS
				const tchar* vfsRoot = TC("Z:\\UEVFS\\Test");
				#else
				const tchar* vfsRoot = TC("/UEVFS/Test");
				#endif
				// Root 0 and 1 map the same virtual root, to different local directories
				StringBuffer<> localRoot0;
				localRoot0.Append(workingDir).EnsureEndsWithSlash().Append(TCV("Local0"));
				StringBuffer<> localRoot1;
				localRoot1.Append(workingDir).EnsureEndsWithSlash().Append(TCV("Local1"));

				StringBuffer<> yamlFile;
				yamlFile.Append(workingDir).EnsureEndsWithSlash().Append(TCV("Actions.yaml"));
				StringBuffer<16 * 1024> yaml;
				yaml.Append(TCV("vfs:\n"));
				yaml.Append(TCV("  - id: 0\n"));
				yaml.Append(TCV("    virtual: ")).Append(vfsRoot).Append('\n');
				yaml.Append(TCV("    local: ")).Append(localRoot0).Append('\n');
				yaml.Append('\n');
				yaml.Append(TCV("  - id: 1\n"));
				yaml.Append(TCV("    virtual: ")).Append(vfsRoot).Append('\n');
				yaml.Append(TCV("    local: ")).Append(localRoot1).Append('\n');
				yaml.Append(TCV("  - id: 2\n"));
				yaml.Append(TCV("    virtual: ")).Append(vfsRoot).Append(TCV("Extra\n"));
				yaml.Append(TCV("    local: ")).Append(workingDir).Append('\n');
				yaml.Append(TCV("processes:\n"));
				yaml.Append(TCV("  - id: 0\n"));
				yaml.Append(TCV("    app: ")).Append(GetSystemApplication()).Append('\n');
				yaml.Append(TCV("    dir: ")).Append(vfsRoot).Append('\n');
				yaml.Append(TCV("    vfs: [0, 2]\n"));
				yaml.Append(TCV("  - id: 1\n"));
				yaml.Append(TCV("    app: ")).Append(GetSystemApplication()).Append('\n');
				yaml.Append(TCV("    dir: ")).Append(vfsRoot).Append('\n');
				yaml.Append(TCV("    vfs: [1, 2]\n"));
				// Without vfs a virtual root that is in the table twice maps to the first entry's
				yaml.Append(TCV("  - id: 2\n"));
				yaml.Append(TCV("    app: ")).Append(GetSystemApplication()).Append('\n');
				yaml.Append(TCV("    dir: ")).Append(vfsRoot).Append('\n');
				CHECK_TRUE(WriteUtf8TestFile(logger, yamlFile.data, yaml));

				SchedulerCreateInfo info(session);
				Scheduler scheduler(info);
				u32 enqueueCount = 0;
				bool callbackSucceeded = true;
				RootsHandle rootsHandles[2] = {};
				CHECK_TRUE(scheduler.EnqueueFromFile(yamlFile.data, [&](EnqueueProcessInfo& epi)
					{
						const ProcessStartInfo& si = epi.info;
						u32 index = enqueueCount++;
						if (index < 2)
						{
							callbackSucceeded &= Equals(si.workingDir, index == 0 ? localRoot0.data : localRoot1.data);
							callbackSucceeded &= si.rootsHandle != 0;
							rootsHandles[index] = si.rootsHandle;
						}
						else
						{
							callbackSucceeded &= Equals(si.workingDir, localRoot0.data);
							callbackSucceeded &= si.rootsHandle == 0;
						}
					}));
				CHECK_TRUE(callbackSucceeded);
				CHECK_TRUE(enqueueCount == 3);
				CHECK_TRUE(rootsHandles[0] != rootsHandles[1]);
				scheduler.Cancel();

				// An id that is not in the table fails the file
				yaml.Append(TCV("  - id: 3\n"));
				yaml.Append(TCV("    app: ")).Append(GetSystemApplication()).Append('\n');
				yaml.Append(TCV("    dir: ")).Append(vfsRoot).Append('\n');
				yaml.Append(TCV("    vfs: [0, 3]\n"));
				CHECK_TRUE(WriteUtf8TestFile(logger, yamlFile.data, yaml));
				Scheduler scheduler2(info);
				CHECK_TRUE(!scheduler2.EnqueueFromFile(yamlFile.data, [](EnqueueProcessInfo&) {}));
				scheduler2.Cancel();
				return true;
			});
	}

	bool RunSchedulerReuseTest(LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, bool isLocal, bool memWatchdog = false)
	{
		SchedulerCreateInfo info(session);
		info.enableProcessReuse = true;
		info.maxLocalProcessors = isLocal ? 1 : 0;
		info.memWatchdog = memWatchdog;
		// The hand-off is the only window where a record's cached group id outlives its start info. Ticking fast lands a walk inside it rather than leaving that to chance
		info.memWatchdogInfo.sampleIntervalMs = 1;
		info.memWatchdogInfo.sampleIntervalBusyMs = 1;
		Scheduler scheduler(info);

		StringBuffer<> testApp;
		GetTestAppPath(logger, testApp);

		ProcessStartInfo processInfo;
		processInfo.application = testApp.data;
		processInfo.workingDir = workingDir;
		processInfo.arguments = TC("-reuse");
		processInfo.processReuseKey = 1;

		EnqueueProcessInfo epi(processInfo);
		// Without a group the watchdog books nothing in or out, so the accounting the reuse path exists to fix is never reached
		if (memWatchdog)
			epi.memoryGroupId = 0x1234567890abcdefull;
		scheduler.EnqueueProcess(epi);
		scheduler.Start();

		u32 queued, activeLocal, activeRemote, finished;
		bool addSecond = true;
		do
		{
			scheduler.GetStats(queued, activeLocal, activeRemote, finished);
			if (finished == 1 && addSecond)
			{
				Sleep(100);
				scheduler.EnqueueProcess(epi);
				addSecond = false;
			}
		} while (finished != 2);

		if (!isLocal)
			session.GetServer().DisconnectClients();

		scheduler.Stop();

		// Two actions ran through one process, so both were booked in and both must be booked out. Before the hand-off did that, a chain produced one of each
		CHECK_TRUE(SchedulerTestAccess::GetLeakedMemGroupProcessCounts(scheduler) == 0);

		return true;
	}

	UBA_TEST(Scheduler, LocalReuse)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction& runProcess, uintptr_t extraData)
			{
				return RunSchedulerReuseTest(logger, session, workingDir, true);
			});
	}

	// While a process is registered for reuse, only one queued entry with its key is held back for it; further entries with
	// the key must start fresh processes instead of waiting for it.
	static bool RunSchedulerReuseSurplus(LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir)
	{
		SchedulerCreateInfo info(session);
		info.enableProcessReuse = true;
		info.maxLocalProcessors = 2;
		Scheduler scheduler(info);

		ManualResetEvent otherFinished(EventCreate);
		ManualResetEvent allFinished(EventCreate);
		Atomic<u32> finishedCount = 0;
		Atomic<bool> failed = false;
		u32 first = ~0u;
		scheduler.SetProcessFinishedCallback([&](u32 processIndex, const ProcessHandle& process)
		{
			if (process.GetExitCode() != 0)
			{
				failed = true;
				logger.Error(TC("Reuse surplus action exited with %u"), process.GetExitCode());
				for (auto& line : process.GetLogLines())
					logger.Error(line.text.c_str());
			}
			// The first action's process is registered for reuse while this runs, and both dependents are already queued
			if (processIndex == first)
			{
				if (!otherFinished.IsSet(10'000))
				{
					failed = true;
					logger.Error(TC("No surplus action ran while the first action's process was registered for reuse"));
				}
			}
			else
				otherFinished.Set();
			if (++finishedCount == 3)
				allFinished.Set();
		});

		StringBuffer<> testApp;
		GetTestAppPath(logger, testApp);
		StringBuffer<> arguments;
		arguments.Append(TCV("-reuseAny=isdir=")).Append(workingDir);

		ProcessStartInfo processInfo;
		processInfo.application = testApp.data;
		processInfo.workingDir = workingDir;
		processInfo.arguments = arguments.data;
		processInfo.processReuseKey = 1;

		EnqueueProcessInfo epi(processInfo);
		first = scheduler.EnqueueProcess(epi);
		epi.dependencies = &first;
		epi.dependencyCount = 1;
		scheduler.EnqueueProcess(epi);
		scheduler.EnqueueProcess(epi);
		scheduler.Start();

		if (!allFinished.IsSet(30'000))
		{
			scheduler.Cancel();
			return logger.Error(TC("Reuse surplus actions did not finish (%u of 3)"), u32(finishedCount));
		}
		scheduler.Stop();
		CHECK_TRUE(!failed);
		return true;
	}

	UBA_TEST(Scheduler, LocalReuseSurplusStartsProcesses)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{
				return RunSchedulerReuseSurplus(logger, session, workingDir);
			});
	}

	// Keyed work held back for a process registered for reuse keeps its weight free for that process even when nothing else
	// is running, so unkeyed work queued behind it cannot take the slot and the work stays with the registered process.
	static bool RunSchedulerReuseHoldsSlot(LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir)
	{
		SchedulerCreateInfo info(session);
		info.enableProcessReuse = true;
		info.maxLocalProcessors = 1;
		Scheduler scheduler(info);

		StringBuffer<> testApp;
		GetTestAppPath(logger, testApp);
		StringBuffer<> keyedArguments;
		keyedArguments.Append(TCV("-reuseAny=isdir=")).Append(workingDir);
		StringBuffer<> unkeyedArguments;
		unkeyedArguments.Append(TCV("-requestNextOnce=isdir=")).Append(workingDir);

		ProcessStartInfo keyedInfo;
		keyedInfo.application = testApp.data;
		keyedInfo.workingDir = workingDir;
		keyedInfo.arguments = keyedArguments.data;
		keyedInfo.processReuseKey = 1;
		ProcessStartInfo unkeyedInfo(keyedInfo);
		unkeyedInfo.arguments = unkeyedArguments.data;
		unkeyedInfo.processReuseKey = 0;

		ManualResetEvent allFinished(EventCreate);
		ManualResetEvent unkeyedFinished(EventCreate);
		Atomic<u32> finishedCount = 0;
		Atomic<bool> failed = false;
		u32 first = ~0u;
		u32 second = ~0u;
		u32 firstProcessId = 0;
		u32 secondProcessId = 0;
		scheduler.SetProcessFinishedCallback([&](u32 processIndex, const ProcessHandle& process)
		{
			if (process.GetExitCode() != 0)
			{
				failed = true;
				logger.Error(TC("Held slot action exited with %u"), process.GetExitCode());
				for (auto& line : process.GetLogLines())
					logger.Error(line.text.c_str());
			}
			if (processIndex == first)
			{
				// Registered for reuse with nothing running, and the keyed dependent is already queued. Queue unkeyed work
				// behind it, which must not take the slot held for the registered process.
				firstProcessId = process.GetId();
				EnqueueProcessInfo unkeyedEpi(unkeyedInfo);
				scheduler.EnqueueProcess(unkeyedEpi);
				if (unkeyedFinished.IsSet(1'000))
				{
					failed = true;
					logger.Error(TC("Unkeyed work took the slot held for the process registered for reuse"));
				}
			}
			else if (processIndex == second)
				secondProcessId = process.GetId();
			else if (!process.GetStartInfo().processReuseKey)
				unkeyedFinished.Set();
			if (++finishedCount == 3)
				allFinished.Set();
		});

		EnqueueProcessInfo epi(keyedInfo);
		first = scheduler.EnqueueProcess(epi);
		epi.dependencies = &first;
		epi.dependencyCount = 1;
		second = scheduler.EnqueueProcess(epi);
		scheduler.Start();

		if (!allFinished.IsSet(30'000))
		{
			scheduler.Cancel();
			return logger.Error(TC("Held slot actions did not finish (%u of 3)"), u32(finishedCount));
		}
		scheduler.Stop();
		CHECK_TRUE(!failed);
		CHECK_TRUEF(secondProcessId == firstProcessId, TC("Keyed work ran in process %u instead of the registered process %u"), secondProcessId, firstProcessId);
		return true;
	}

	UBA_TEST(Scheduler, LocalReuseHoldsSlotWhenIdle)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{
				return RunSchedulerReuseHoldsSlot(logger, session, workingDir);
			});
	}

	// A process registered for reuse scans only work with its own key, so work held back for it is reachable even when
	// work held back for another key is ahead of it in the queue (at the default scan depth of 1).
	static bool RunSchedulerReuseScansOwnKey(LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir)
	{
		SchedulerCreateInfo info(session);
		info.enableProcessReuse = true;
		info.maxLocalProcessors = 2;
		Scheduler scheduler(info);

		StringBuffer<> testApp;
		GetTestAppPath(logger, testApp);
		StringBuffer<> arguments;
		arguments.Append(TCV("-reuseAny=isdir=")).Append(workingDir);

		ProcessStartInfo key1Info;
		key1Info.application = testApp.data;
		key1Info.workingDir = workingDir;
		key1Info.arguments = arguments.data;
		key1Info.processReuseKey = 1;
		ProcessStartInfo key2Info(key1Info);
		key2Info.processReuseKey = 2;

		ManualResetEvent queued(EventCreate);
		ManualResetEvent key1WorkFinished(EventCreate);
		ManualResetEvent allFinished(EventCreate);
		Atomic<u32> registeredCount = 0;
		Atomic<u32> finishedCount = 0;
		Atomic<bool> failed = false;
		u32 first1 = ~0u;
		u32 first2 = ~0u;
		u32 process1Id = 0;
		u32 process2Id = 0;
		Atomic<u32> work1ProcessId = 0;
		Atomic<u32> work2ProcessId = 0;
		scheduler.SetProcessFinishedCallback([&](u32 processIndex, const ProcessHandle& process)
		{
			if (process.GetExitCode() != 0)
			{
				failed = true;
				logger.Error(TC("Own key scan action exited with %u"), process.GetExitCode());
				for (auto& line : process.GetLogLines())
					logger.Error(line.text.c_str());
			}
			if (processIndex == first1 || processIndex == first2)
			{
				// Both processes are registered for reuse once both callbacks have started. Queue work for key 2 ahead of
				// work for key 1, so the key 1 process has to look past it.
				(processIndex == first1 ? process1Id : process2Id) = process.GetId();
				if (++registeredCount == 2)
				{
					scheduler.EnqueueProcess(EnqueueProcessInfo(key2Info));
					scheduler.EnqueueProcess(EnqueueProcessInfo(key1Info));
					queued.Set();
				}
				if (!queued.IsSet(10'000))
				{
					failed = true;
					logger.Error(TC("Both processes did not reach their finish callbacks"));
				}
				// The key 2 process stays registered, keeping its work held at the head, while the key 1 process scans
				if (processIndex == first2 && !key1WorkFinished.IsSet(10'000))
				{
					failed = true;
					logger.Error(TC("Key 1 work did not run while key 2 work was held ahead of it"));
				}
			}
			else if (process.GetStartInfo().processReuseKey == 1)
			{
				work1ProcessId = process.GetId();
				key1WorkFinished.Set();
			}
			else
				work2ProcessId = process.GetId();
			if (++finishedCount == 4)
				allFinished.Set();
		});

		first1 = scheduler.EnqueueProcess(EnqueueProcessInfo(key1Info));
		first2 = scheduler.EnqueueProcess(EnqueueProcessInfo(key2Info));
		scheduler.Start();

		if (!allFinished.IsSet(30'000))
		{
			scheduler.Cancel();
			return logger.Error(TC("Own key scan actions did not finish (%u of 4)"), u32(finishedCount));
		}
		scheduler.Stop();
		CHECK_TRUE(!failed);
		CHECK_TRUEF(work1ProcessId == process1Id, TC("Key 1 work ran in process %u instead of the registered key 1 process %u"), u32(work1ProcessId), process1Id);
		CHECK_TRUEF(work2ProcessId == process2Id, TC("Key 2 work ran in process %u instead of the registered key 2 process %u"), u32(work2ProcessId), process2Id);
		return true;
	}

	UBA_TEST(Scheduler, LocalReuseScansOwnKey)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{
				return RunSchedulerReuseScansOwnKey(logger, session, workingDir);
			});
	}

	UBA_TEST(Scheduler, LocalReuseRejectsDifferentKey)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{
				SchedulerCreateInfo info(session);
				info.enableProcessReuse = true;
				info.maxLocalProcessors = 1;
				Scheduler scheduler(info);

				StringBuffer<> testApp;
				GetTestAppPath(logger, testApp);

				ProcessStartInfo reusable;
				reusable.application = testApp.data;
				reusable.workingDir = workingDir;
				reusable.arguments = TC("-reuse");
				reusable.processReuseKey = 1;
				scheduler.EnqueueProcess(EnqueueProcessInfo(reusable));
				scheduler.Start();
				// A failure returns early, and the -reuse process only exits once the scheduler stops handing out work
				auto cancelOnFailure = MakeGuard([&]() { scheduler.Cancel(); });

				auto waitForFinished = [&](u32 count)
					{
						u64 startTime = GetTime();
						u32 queued, activeLocal, activeRemote, finished;
						do
						{
							Sleep(1);
							scheduler.GetStats(queued, activeLocal, activeRemote, finished);
							if (TimeToMs(GetTime() - startTime) > 30000)
								return logger.Error(TC("Timed out waiting for %u finished processes (finished: %u)"), count, finished);
						} while (finished != count);
						return true;
					};

				CHECK_TRUE(waitForFinished(1));

				ProcessStartInfo incompatible;
				incompatible.application = testApp.data;
				incompatible.workingDir = workingDir;
				incompatible.arguments = TC("write=reuse-key-output.txt,output");
				incompatible.processReuseKey = 2;
				scheduler.EnqueueProcess(EnqueueProcessInfo(incompatible));

				CHECK_TRUE(waitForFinished(2));

				// Let the original reusable process consume compatible work and exit cleanly.
				scheduler.EnqueueProcess(EnqueueProcessInfo(reusable));
				CHECK_TRUE(waitForFinished(3));

				cancelOnFailure.Cancel();
				scheduler.Stop();

				StringBuffer<> outputPath(workingDir);
				outputPath.EnsureEndsWithSlash().Append(TCV("reuse-key-output.txt"));
				FileAccessor output(logger, outputPath.data);
				CHECK_TRUE(output.OpenMemoryRead());
				CHECK_TRUE(output.GetSize() == 6 && memcmp(output.GetData(), "output", 6) == 0);
				return true;
			});
	}

	UBA_TEST(Scheduler, RemoteReuse)
	{
		return RunRemote(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction& runProcess, uintptr_t extraData)
			{
				return RunSchedulerReuseTest(logger, session, workingDir, false);
			});
	}

	// A keyless process is refused reuse and completes when it exits, so the next-process requests it sends while waiting must keep its outputs
	static bool RunSchedulerKeylessIdleOutputs(LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, bool remote)
	{
		ManualResetEvent done(EventCreate); // Declared before the scheduler, which can still run the callback when it is destroyed after a cancel
		Atomic<bool> ok = false;
		SchedulerCreateInfo info(session);
		info.enableProcessReuse = true;
		info.maxLocalProcessors = remote ? 0 : 1;
		Scheduler scheduler(info);
		scheduler.SetProcessFinishedCallback([&](u32, const ProcessHandle& process)
			{
				bool hasOutput = false;
				process.TraverseOutputFiles([&](StringView file) { hasOutput |= file.EndsWith(TCV("idle-output.txt")); });
				bool hasTrackedOutput = false;
				BinaryReader trackedReader(process.GetTrackedOutputs());
				StringBuffer<MaxPath> trackedOutput;
				while (trackedReader.GetLeft() && trackedReader.TryReadString(trackedOutput.Clear()))
					hasTrackedOutput |= trackedOutput.EndsWith(TCV("idle-output.txt"));
				ok = process.GetExitCode() == 0 && hasOutput && hasTrackedOutput;
				if (!ok)
				{
					logger.Error(TC("Keyless action exited with %u (output reported: %u, output tracked: %u)"), process.GetExitCode(), u32(hasOutput), u32(hasTrackedOutput));
					for (auto& line : process.GetLogLines())
						logger.Error(line.text.c_str());
				}
				done.Set();
			});
		StringBuffer<> testApp;
		GetTestAppPath(logger, testApp);
		ProcessStartInfo processInfo;
		processInfo.application = testApp.data;
		processInfo.workingDir = workingDir;
		processInfo.arguments = TC("-requestNextWait=write=idle-output.txt,output");
		processInfo.processReuseKey = 0;
		processInfo.trackInputs = true;
		EnqueueProcessInfo enqueue(processInfo);
		enqueue.canExecuteRemotely = remote;
		scheduler.EnqueueProcess(enqueue);
		scheduler.Start();
		if (!done.IsSet(30'000))
		{
			scheduler.Cancel();
			return logger.Error(TC("Keyless action did not finish"));
		}
		scheduler.Stop();
		return ok;
	}

	UBA_TEST(Scheduler, KeylessIdleOutputs)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction& runProcess, uintptr_t extraData)
			{
				return RunSchedulerKeylessIdleOutputs(logger, session, workingDir, false);
			});
	}

	UBA_TEST(Scheduler, KeylessIdleOutputsRemote)
	{
		return RunRemote(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction& runProcess, uintptr_t extraData)
			{
				return RunSchedulerKeylessIdleOutputs(logger, session, workingDir, true);
			});
	}

	// A reused remote process reports the outputs and tracked outputs of its current action only
	static bool RunSchedulerRemoteReuseTrackedOutputs(LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir)
	{
		ManualResetEvent allFinished(EventCreate); // Declared before the scheduler, which can still run the callback when it is destroyed after a cancel
		Atomic<u32> finishedCount = 0;
		Atomic<bool> failed = false;
		u32 second = ~0u;
		u32 firstProcessId = 0;
		u32 secondProcessId = 0;
		SchedulerCreateInfo info(session);
		info.enableProcessReuse = true;
		info.maxLocalProcessors = 0;
		Scheduler scheduler(info);
		scheduler.SetProcessFinishedCallback([&](u32 processIndex, const ProcessHandle& process)
			{
				bool isSecond = processIndex == second;
				(isSecond ? secondProcessId : firstProcessId) = process.GetId();
				bool reportsFirst = false;
				bool reportsSecond = false;
				process.TraverseOutputFiles([&](StringView file)
					{
						reportsFirst |= file.EndsWith(TCV("reuse-first.txt"));
						reportsSecond |= file.EndsWith(TCV("reuse-second.txt"));
					});
				bool tracksFirst = false;
				bool tracksSecond = false;
				BinaryReader trackedReader(process.GetTrackedOutputs());
				StringBuffer<MaxPath> trackedOutput;
				while (trackedReader.GetLeft() && trackedReader.TryReadString(trackedOutput.Clear()))
				{
					tracksFirst |= trackedOutput.EndsWith(TCV("reuse-first.txt"));
					tracksSecond |= trackedOutput.EndsWith(TCV("reuse-second.txt"));
				}
				if (process.GetExitCode() != 0 || reportsFirst == isSecond || reportsSecond != isSecond || tracksFirst == isSecond || tracksSecond != isSecond)
				{
					failed = true;
					logger.Error(TC("%s action exited with %u (first output reported: %u, tracked: %u, second output reported: %u, tracked: %u)"), isSecond ? TC("Second") : TC("First"), process.GetExitCode(), u32(reportsFirst), u32(tracksFirst), u32(reportsSecond), u32(tracksSecond));
				}
				if (++finishedCount == 2)
					allFinished.Set();
			});
		StringBuffer<> testApp;
		GetTestAppPath(logger, testApp);
		ProcessStartInfo processInfo;
		processInfo.application = testApp.data;
		processInfo.workingDir = workingDir;
		processInfo.arguments = TC("-reuseAny=write=reuse-first.txt,first");
		processInfo.processReuseKey = 1;
		processInfo.trackInputs = true;
		EnqueueProcessInfo epi(processInfo);
		epi.canExecuteRemotely = true;
		u32 first = scheduler.EnqueueProcess(epi);
		processInfo.arguments = TC("-reuseAny=write=reuse-second.txt,second");
		EnqueueProcessInfo epi2(processInfo);
		epi2.canExecuteRemotely = true;
		epi2.dependencies = &first;
		epi2.dependencyCount = 1;
		second = scheduler.EnqueueProcess(epi2);
		scheduler.Start();
		if (!allFinished.IsSet(30'000))
		{
			scheduler.Cancel();
			return logger.Error(TC("Reused remote actions did not finish (%u of 2)"), u32(finishedCount));
		}
		scheduler.Stop();
		CHECK_TRUE(!failed);
		CHECK_TRUEF(secondProcessId == firstProcessId, TC("Second action ran in process %u instead of reusing process %u"), secondProcessId, firstProcessId);
		return true;
	}

	UBA_TEST(Scheduler, RemoteReuseTrackedOutputs)
	{
		return RunRemote(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction& runProcess, uintptr_t extraData)
			{
				return RunSchedulerRemoteReuseTrackedOutputs(logger, session, workingDir);
			});
	}

	// The only configuration that reaches the group bookkeeping on the hand-off, the id cached on the process record, and the watchdog walk reading both
	UBA_TEST(Scheduler, LocalReuseMemWatchdog)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction& runProcess, uintptr_t extraData)
			{
				return RunSchedulerReuseTest(logger, session, workingDir, true, true);
			});
	}

	// A skipped action is booked into its group before anything decides not to run it, and it reaches the exit path as a Process that is not a ProcessImpl
	UBA_TEST(Scheduler, SkipAsSuccessMemWatchdog)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction& runProcess, uintptr_t extraData)
			{
				SchedulerCreateInfo info(session);
				info.maxLocalProcessors = 1;
				info.memWatchdog = true;
				info.memWatchdogInfo.sampleIntervalMs = 1;
				info.memWatchdogInfo.sampleIntervalBusyMs = 1;
				Scheduler scheduler(info);

				StringBuffer<> testApp;
				GetTestAppPath(logger, testApp);

				ProcessStartInfo processInfo;
				processInfo.application = testApp.data;
				processInfo.workingDir = workingDir;

				EnqueueProcessInfo epi(processInfo);
				epi.memoryGroupId = 0x0fedcba098765432ull;
				epi.skipAsSuccessWhenScheduled = true;
				scheduler.EnqueueProcess(epi);
				scheduler.Start();

				u32 queued, activeLocal, activeRemote, finished;
				do
					scheduler.GetStats(queued, activeLocal, activeRemote, finished);
				while (finished != 1);

				scheduler.Stop();

				CHECK_TRUE(SchedulerTestAccess::GetLeakedMemGroupProcessCounts(scheduler) == 0);

				return true;
			});
	}

	// A skip reports as a local exit, but frees none of the memory a memory kill holds spawns back for
	UBA_TEST(Scheduler, SkipIsNotALocalExit)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction& runProcess, uintptr_t extraData)
			{
				SchedulerCreateInfo info(session);
				info.memWatchdog = false;
				Scheduler scheduler(info);

				ProcessStartInfo processInfo;
				processInfo.application = GetSystemApplication();
				processInfo.arguments = GetSystemArguments();
				processInfo.workingDir = workingDir;

				constexpr u64 Reserve = 1ull << 50;
				SchedulerTestAccess::SetKilledPeakReserve(scheduler, Reserve);

				EnqueueProcessInfo skipped(processInfo);
				skipped.skipAsSuccessWhenScheduled = true;
				scheduler.EnqueueProcess(skipped);
				scheduler.Start();

				u32 queued, activeLocal, activeRemote, finished;
				do
					scheduler.GetStats(queued, activeLocal, activeRemote, finished);
				while (finished != 1);

				session.GetWorkManager().FlushWork(); // The skip runs as work, which still uses the scheduler after the skip counts as finished
				CHECK_TRUE(SchedulerTestAccess::GetKilledPeakReserve(scheduler) == Reserve);

				// The detoured test app reports its peak at exit. A system binary can run without the detour on Mac and report none
				StringBuffer<> testApp;
				GetTestAppPath(logger, testApp);
				processInfo.application = testApp.data;
				processInfo.arguments = TC("sleep=10");
				EnqueueProcessInfo ran(processInfo);
				scheduler.EnqueueProcess(ran);
				do
					scheduler.GetStats(queued, activeLocal, activeRemote, finished);
				while (finished != 2);

				scheduler.Stop();

				CHECK_TRUE(SchedulerTestAccess::GetKilledPeakReserve(scheduler) < Reserve);

				return true;
			});
	}

	static constexpr u64 TestGb = 1024ull * 1024 * 1024;

	// Characterization of the memory watchdog arithmetic. These lock down what the watchdog computes today so that changing the estimate is a visible diff rather than an unmeasurable behaviour change on a full build.
	UBA_TEST(Scheduler, MemTick)
	{
		Vector<MemTickGroup> groups;
		groups.push_back(MemTickGroup{ 8 * TestGb, 4 });
		groups.push_back(MemTickGroup{ 2 * TestGb, 20 });
		groups.push_back(MemTickGroup{ 24 * TestGb, 1 });

		MemTickInput input;
		input.memTotal = 200 * TestGb;
		input.memUsed = 150 * TestGb;
		input.trackedProcessMemory = 60 * TestGb;
		input.untrackedMemory = 5 * TestGb;
		input.groups = &groups;
		input.startWaitPercent = 85;
		input.startKillPercent = 95;

		UBA_SUB_TEST(Thresholds)
		{
			MemTickOutput out = ComputeMemTick(input, MemEstimateMode::Legacy, MemThresholdMode::Legacy);
			CHECK_TRUE(out.waitThreshold == 170 * TestGb);
			CHECK_TRUE(out.killThreshold == 190 * TestGb);
			CHECK_TRUE(out.killThreshold > out.waitThreshold);
		}

		UBA_SUB_TEST(ThresholdsAtHundredPercent)
		{
			MemTickInput full = input;
			full.startWaitPercent = 100;
			full.startKillPercent = 100;
			MemTickOutput out = ComputeMemTick(full, MemEstimateMode::Legacy, MemThresholdMode::Legacy);
			CHECK_TRUE(out.waitThreshold == 200 * TestGb);
			CHECK_TRUE(out.killThreshold == 200 * TestGb);
		}

		// 96 gb of group peaks replace the 60 gb those processes have actually committed, so the estimate lands 41 gb above measured usage and 21 gb above the wait threshold while the machine is 20 gb below it.
		UBA_SUB_TEST(LegacyEstimateExceedsMeasured)
		{
			MemTickOutput out = ComputeMemTick(input, MemEstimateMode::Legacy, MemThresholdMode::Legacy);
			CHECK_TRUE(out.estimatedProcessMemory == 96 * TestGb);
			CHECK_TRUE(out.baseline == 90 * TestGb);
			CHECK_TRUE(out.estimate == 191 * TestGb);
			CHECK_TRUE(out.estimate > out.waitThreshold);
			CHECK_TRUE(input.memUsed < out.waitThreshold);
		}

		// Scheduler::Start and the kill loop both assume the estimate is never optimistic about what is committed.
		UBA_SUB_TEST(EstimateNeverBelowMeasured)
		{
			Vector<MemTickGroup> unlearned;
			unlearned.push_back(MemTickGroup{ 0, 50 });

			MemTickInput noHistory = input;
			noHistory.groups = &unlearned;
			noHistory.untrackedMemory = 0;
			MemTickOutput out = ComputeMemTick(noHistory, MemEstimateMode::Legacy, MemThresholdMode::Legacy);
			CHECK_TRUE(out.estimate == input.memUsed);

			MemTickInput noGroups = input;
			noGroups.groups = nullptr;
			noGroups.untrackedMemory = 0;
			out = ComputeMemTick(noGroups, MemEstimateMode::Legacy, MemThresholdMode::Legacy);
			CHECK_TRUE(out.estimate == input.memUsed);
		}

		return true;
	}

	// Legacy applies both percentages to one base, and that base is the commit limit rather than physical memory, so a kill percent under the ratio between them cannot fire until the machine is already paging. Split gives physical memory and the commit limit a pair each, so every threshold is a fraction of the quantity it is compared against. Percents here are chosen to land on whole gigabytes against both bases so the expectations can be literals.
	UBA_TEST(Scheduler, MemThresholdBases)
	{
		constexpr u64 PhysicalTotal = 250 * TestGb;
		constexpr u64 CommitLimit = 275 * TestGb;

		MemTickInput input;
		input.memTotal = CommitLimit; // What GetMemoryInfo reports when the page file can be queried, since the max it looks for is the size it already is
		input.physicalTotal = PhysicalTotal;
		input.commitLimit = CommitLimit;
		input.memUsed = 200 * TestGb;
		input.physicalUsed = 150 * TestGb;

		UBA_SUB_TEST(LegacyKillsOnlyAfterPagingStarts)
		{
			MemTickInput legacy = input;
			legacy.startWaitPercent = 85;
			legacy.startKillPercent = 95;
			MemTickOutput out = ComputeMemTick(legacy, MemEstimateMode::Legacy, MemThresholdMode::Legacy);
			CHECK_TRUE(out.killThreshold > PhysicalTotal);
			CHECK_TRUE(out.killThreshold <= CommitLimit);
			CHECK_TRUE(out.physicalWaitThreshold == 0); // Legacy has one axis, and a zero threshold is what disables the other
			CHECK_TRUE(out.physicalKillThreshold == 0);
		}

		// The page file guess only reaches the threshold when the query fails and the registry fallback reports a configured maximum instead. Then the base can clear the commit limit and no amount of committing gets there
		UBA_SUB_TEST(LegacyKillThresholdCanBeUnreachable)
		{
			MemTickInput legacy = input;
			legacy.memTotal = PhysicalTotal + 64 * TestGb;
			legacy.startWaitPercent = 85;
			legacy.startKillPercent = 95;
			MemTickOutput out = ComputeMemTick(legacy, MemEstimateMode::Legacy, MemThresholdMode::Legacy);
			CHECK_TRUE(out.killThreshold > CommitLimit);
		}

		UBA_SUB_TEST(SplitMeasuresEachAxisAgainstItsOwnBase)
		{
			MemTickInput split = input;
			split.startWaitPercent = 80;
			split.startKillPercent = 96;
			split.commitWaitPercent = 96;
			split.commitKillPercent = 92;
			MemTickOutput out = ComputeMemTick(split, MemEstimateMode::Legacy, MemThresholdMode::Split);
			CHECK_TRUE(out.physicalWaitThreshold == 200 * TestGb);
			CHECK_TRUE(out.physicalKillThreshold == 240 * TestGb);
			CHECK_TRUE(out.waitThreshold == 264 * TestGb);
			CHECK_TRUE(out.killThreshold == 253 * TestGb);
		}

		// Which axis fires first is a property of the machine, not of the percents, so both orderings have to be reachable
		UBA_SUB_TEST(SplitLetsEitherAxisTripFirst)
		{
			MemTickInput split = input;
			split.startWaitPercent = 80;
			split.startKillPercent = 96;
			split.commitWaitPercent = 96;
			split.commitKillPercent = 92;
			MemTickOutput out = ComputeMemTick(split, MemEstimateMode::Legacy, MemThresholdMode::Split);

			// 240 gb resident on a 250 gb machine while the commit charge is still 13 gb short of its own kill point
			CHECK_TRUE(241 * TestGb > out.physicalKillThreshold);
			CHECK_TRUE(241 * TestGb < out.killThreshold);

			// And the reverse: 254 gb committed with only 200 gb of it resident
			CHECK_TRUE(254 * TestGb > out.killThreshold);
			CHECK_TRUE(200 * TestGb < out.physicalKillThreshold);
		}

		// The commit charge can never exceed the commit limit, which is what makes 100 the value that leaves the axis out
		UBA_SUB_TEST(SplitCommitAxisAtHundredCannotFire)
		{
			MemTickInput split = input;
			split.startWaitPercent = 80;
			split.startKillPercent = 96;
			MemTickOutput out = ComputeMemTick(split, MemEstimateMode::Legacy, MemThresholdMode::Split);
			CHECK_TRUE(out.killThreshold == CommitLimit);
			CHECK_TRUE(out.waitThreshold == CommitLimit);
		}

		// A kill percent of 100 is the loosest a percent can be, not an off switch: physical memory can genuinely be full
		UBA_SUB_TEST(SplitPhysicalKillAtHundredIsStillArmed)
		{
			MemTickInput split = input;
			split.startWaitPercent = 100;
			split.startKillPercent = 100;
			MemTickOutput out = ComputeMemTick(split, MemEstimateMode::Legacy, MemThresholdMode::Split);
			CHECK_TRUE(out.physicalKillThreshold == PhysicalTotal);
			CHECK_TRUE(out.physicalWaitThreshold == PhysicalTotal);
		}

		// Config can produce any pair, including a kill percent below the wait percent. No cell may derive a threshold from the base belonging to the other axis, which is the whole point of the split
		UBA_SUB_TEST(SplitNeverCrossesTheBases)
		{
			struct PercentCell { u8 startWait; u8 startKill; u8 commitWait; u8 commitKill; };
			constexpr PercentCell percentCells[] =
			{
				{ 85, 95, 100, 100 },
				{ 92, 98, 92, 92 },
				{ 100, 100, 100, 100 },
				{ 50, 60, 100, 100 },
				{ 95, 85, 100, 100 }, // Kill below wait, which means killing without ever having throttled
				{ 100, 50, 50, 50 },
				{ 1, 1, 1, 1 },
			};

			for (const PercentCell& cell : percentCells)
			{
				MemTickInput split = input;
				split.startWaitPercent = cell.startWait;
				split.startKillPercent = cell.startKill;
				split.commitWaitPercent = cell.commitWait;
				split.commitKillPercent = cell.commitKill;

				MemTickOutput out = ComputeMemTick(split, MemEstimateMode::Legacy, MemThresholdMode::Split);
				CHECK_TRUE(out.physicalWaitThreshold <= PhysicalTotal);
				CHECK_TRUE(out.physicalKillThreshold <= PhysicalTotal);
				CHECK_TRUE(out.waitThreshold <= CommitLimit);
				CHECK_TRUE(out.killThreshold <= CommitLimit);
				CHECK_TRUE(cell.startWait < cell.startKill || out.physicalWaitThreshold >= out.physicalKillThreshold);
			}
		}

		// An unconfigured wait reserve is the measured error, and the kill reserve floors it. A wait threshold above the kill threshold would let the gate spawn past the line the killer fires at, which makes every kill the set point
		UBA_SUB_TEST(HeadroomUnsetWaitReserveUsesMeasuredError)
		{
			MemTickInput headroom = input;
			headroom.commitKillReserve = 4 * TestGb;
			headroom.physicalKillReserve = 4 * TestGb;

			MemTickOutput exact = ComputeMemTick(headroom, MemEstimateMode::Legacy, MemThresholdMode::Headroom);
			CHECK_TRUE(exact.waitThreshold == CommitLimit - 4 * TestGb); // Floored at kill, never above it
			CHECK_TRUE(exact.killThreshold == CommitLimit - 4 * TestGb);
			CHECK_TRUE(exact.physicalWaitThreshold == PhysicalTotal - 4 * TestGb);

			headroom.commitOvershoot = 9 * TestGb;
			headroom.physicalOvershoot = 1 * TestGb; // Under the floor, so the floor wins
			MemTickOutput measured = ComputeMemTick(headroom, MemEstimateMode::Legacy, MemThresholdMode::Headroom);
			CHECK_TRUE(measured.waitThreshold == CommitLimit - 9 * TestGb);
			CHECK_TRUE(measured.killThreshold == CommitLimit - 4 * TestGb); // The kill line does not move with the error
			CHECK_TRUE(measured.physicalWaitThreshold == PhysicalTotal - 4 * TestGb);

			headroom.commitWaitReserve = 20 * TestGb; // A configured reserve overrides the measurement outright
			CHECK_TRUE(ComputeMemTick(headroom, MemEstimateMode::Legacy, MemThresholdMode::Headroom).waitThreshold == CommitLimit - 20 * TestGb);
		}

		// The kill reserve is the only absolute left in the config, and a few gigabytes is a quarter of a small machine
		UBA_SUB_TEST(HeadroomKillReserveCannotDominateASmallMachine)
		{
			MemTickInput tiny = input;
			tiny.physicalTotal = 16 * TestGb;
			tiny.commitLimit = 20 * TestGb;
			tiny.memTotal = 20 * TestGb;
			tiny.commitKillReserve = 4 * TestGb;
			tiny.physicalKillReserve = 4 * TestGb;

			MemTickOutput out = ComputeMemTick(tiny, MemEstimateMode::Legacy, MemThresholdMode::Headroom);
			CHECK_TRUE(out.killThreshold == 18 * TestGb); // 10% of the limit, not the configured 4gb
			CHECK_TRUE(out.physicalKillThreshold == 16 * TestGb - 16 * TestGb / 10);
			CHECK_TRUE(out.waitThreshold == out.killThreshold); // Still floored at kill rather than inverted

			// The same reserves are already under the cap on a large machine, which sees the configured value untouched
			MemTickInput large = input;
			large.commitKillReserve = 4 * TestGb;
			large.physicalKillReserve = 4 * TestGb;
			MemTickOutput big = ComputeMemTick(large, MemEstimateMode::Legacy, MemThresholdMode::Headroom);
			CHECK_TRUE(big.killThreshold == CommitLimit - 4 * TestGb);

			// The helper derives its own thresholds from the same reserve, so the cap has to live in one place both reach
			CHECK_TRUE(MemCapReserve(4 * TestGb, 16 * TestGb) == 16 * TestGb / 10);
			CHECK_TRUE(MemCapReserve(4 * TestGb, CommitLimit) == 4 * TestGb);
			CHECK_TRUE(MemCapReserve(0, 16 * TestGb) == 0); // An unset reserve stays unset rather than becoming a tenth of the machine
		}

		// A configured wait reserve is as absolute as the kill reserve, so "8gb" would hold half of a 16gb host idle
		UBA_SUB_TEST(HeadroomWaitReserveCannotDominateASmallMachine)
		{
			MemTickInput tiny = input;
			tiny.physicalTotal = 16 * TestGb;
			tiny.commitLimit = 20 * TestGb;
			tiny.memTotal = 20 * TestGb;
			tiny.commitWaitReserve = 8 * TestGb;
			tiny.physicalWaitReserve = 8 * TestGb;
			tiny.commitKillReserve = 4 * TestGb;
			tiny.physicalKillReserve = 4 * TestGb;

			MemTickOutput out = ComputeMemTick(tiny, MemEstimateMode::Legacy, MemThresholdMode::Headroom);
			CHECK_TRUE(out.waitThreshold == 18 * TestGb);
			CHECK_TRUE(out.physicalWaitThreshold == 16 * TestGb - 16 * TestGb / 10);
			CHECK_TRUE(out.waitThreshold == out.killThreshold);

			// The measured error is not configured, so it is not capped
			tiny.commitWaitReserve = 0;
			tiny.commitOvershoot = 8 * TestGb;
			CHECK_TRUE(ComputeMemTick(tiny, MemEstimateMode::Legacy, MemThresholdMode::Headroom).waitThreshold == 12 * TestGb);
		}

		// Without per-process tracking the wait line sits on the kill line, so a spawn after a memory kill lands straight back on it unless the killed peak stays free
		UBA_SUB_TEST(HeadroomKilledPeakHoldsTheWaitLine)
		{
			MemTickInput headroom = input;
			headroom.commitKillReserve = 4 * TestGb;
			headroom.physicalKillReserve = 4 * TestGb;
			headroom.killedPeakReserve = 12 * TestGb;

			MemTickOutput out = ComputeMemTick(headroom, MemEstimateMode::Legacy, MemThresholdMode::Headroom);
			CHECK_TRUE(out.waitThreshold == CommitLimit - 12 * TestGb);
			CHECK_TRUE(out.physicalWaitThreshold == PhysicalTotal - 12 * TestGb);
			CHECK_TRUE(out.killThreshold == CommitLimit - 4 * TestGb); // The kill line does not move

			headroom.commitOvershoot = 20 * TestGb; // A larger measured error still wins
			CHECK_TRUE(ComputeMemTick(headroom, MemEstimateMode::Legacy, MemThresholdMode::Headroom).waitThreshold == CommitLimit - 20 * TestGb);
		}

		// A reserve sized to cover the largest action charges that action twice, because the spawn gate already adds the candidate's own predicted size. On a small machine the same figure is most of what there is
		UBA_SUB_TEST(HeadroomReserveDoesNotScaleWithTheMachine)
		{
			MemTickInput smallMachine = input; // Not "small", which windows.h has already claimed as a typedef
			smallMachine.physicalTotal = 32 * TestGb;
			smallMachine.commitLimit = 40 * TestGb;
			smallMachine.memTotal = 40 * TestGb;
			smallMachine.commitKillReserve = 4 * TestGb;
			smallMachine.physicalKillReserve = 4 * TestGb;

			MemTickOutput out = ComputeMemTick(smallMachine, MemEstimateMode::Legacy, MemThresholdMode::Headroom);
			CHECK_TRUE(out.killThreshold == 36 * TestGb); // 4gb is exactly the cap against a 40gb limit, so it stands
			CHECK_TRUE(out.physicalKillThreshold == 32 * TestGb - 32 * TestGb / 10); // 4gb is over the cap against 32gb, so it is trimmed
			CHECK_TRUE(out.waitThreshold == out.killThreshold); // No measured error yet, so the wait reserve sits on its floor
			CHECK_TRUE(out.physicalWaitThreshold == out.physicalKillThreshold);

			// The reserve is an absolute because the error it covers is one, so a machine seven times the size keeps the same bytes rather than scaling them up. The cap only ever trims downward, and only where the axis is small enough
			MemTickInput large = input;
			large.commitKillReserve = 4 * TestGb;
			large.physicalKillReserve = 4 * TestGb;
			MemTickOutput big = ComputeMemTick(large, MemEstimateMode::Legacy, MemThresholdMode::Headroom);
			CHECK_TRUE(CommitLimit - big.killThreshold == 40 * TestGb - out.killThreshold);
			CHECK_TRUE(PhysicalTotal - big.physicalKillThreshold == 4 * TestGb);
			CHECK_TRUE(32 * TestGb - out.physicalKillThreshold < 4 * TestGb);
		}

		UBA_SUB_TEST(HeadroomSubtractsBytesRatherThanAFraction)
		{
			MemTickInput headroom = input;
			headroom.commitWaitReserve = 20 * TestGb;
			headroom.commitKillReserve = 8 * TestGb;
			headroom.physicalWaitReserve = 24 * TestGb;
			headroom.physicalKillReserve = 10 * TestGb;

			MemTickOutput out = ComputeMemTick(headroom, MemEstimateMode::Legacy, MemThresholdMode::Headroom);
			CHECK_TRUE(out.waitThreshold == 255 * TestGb);
			CHECK_TRUE(out.killThreshold == 267 * TestGb);
			CHECK_TRUE(out.physicalWaitThreshold == 226 * TestGb);
			CHECK_TRUE(out.physicalKillThreshold == 240 * TestGb);

			// The percents are what Split would have read, and Headroom must ignore them outright rather than blend the two
			headroom.startWaitPercent = 1;
			headroom.commitWaitPercent = 1;
			MemTickOutput ignoresPercents = ComputeMemTick(headroom, MemEstimateMode::Legacy, MemThresholdMode::Headroom);
			CHECK_TRUE(ignoresPercents.waitThreshold == out.waitThreshold);
			CHECK_TRUE(ignoresPercents.physicalWaitThreshold == out.physicalWaitThreshold);
		}

		// The measured error is uncapped and nothing stops it exceeding the machine. Wrapping would produce a threshold near u64 max, which reads as unlimited headroom, so the clamp has to land on the armed side rather than off
		UBA_SUB_TEST(HeadroomReserveLargerThanTheMachineStaysArmed)
		{
			MemTickInput headroom = input;
			headroom.commitOvershoot = CommitLimit + TestGb;
			headroom.physicalOvershoot = PhysicalTotal * 2;

			MemTickOutput out = ComputeMemTick(headroom, MemEstimateMode::Legacy, MemThresholdMode::Headroom);
			CHECK_TRUE(out.waitThreshold == 1); // Not 0, which every comparison reads as "axis disabled"
			CHECK_TRUE(out.physicalWaitThreshold == 1);
			CHECK_TRUE(out.killThreshold == CommitLimit); // An unset reserve is no slop rather than no guard
			CHECK_TRUE(out.physicalKillThreshold == PhysicalTotal);

			MemTickInput exact = input;
			exact.commitOvershoot = CommitLimit;
			CHECK_TRUE(ComputeMemTick(exact, MemEstimateMode::Legacy, MemThresholdMode::Headroom).waitThreshold == 1);

			// A configured reserve that large is capped instead
			MemTickInput configured = input;
			configured.commitWaitReserve = CommitLimit + TestGb;
			configured.physicalWaitReserve = PhysicalTotal * 2;
			MemTickOutput capped = ComputeMemTick(configured, MemEstimateMode::Legacy, MemThresholdMode::Headroom);
			CHECK_TRUE(capped.waitThreshold == CommitLimit - MemCapReserve(CommitLimit + TestGb, CommitLimit));
			CHECK_TRUE(capped.physicalWaitThreshold == PhysicalTotal - MemCapReserve(PhysicalTotal * 2, PhysicalTotal));
		}

		return true;
	}

	// The wait reserve is whatever this returns, so its shape decides how much of the machine goes unused. A value that never decays holds the build's single worst moment against every tick after it; one that decays too fast is gone before the burst it was measuring is over.
	UBA_TEST(Scheduler, MemOvershoot)
	{
		UBA_SUB_TEST(RisesToMeasuredError)
		{
			CHECK_TRUE(UpdateMemOvershoot(0, 100 * TestGb, 96 * TestGb) == 4 * TestGb);
			CHECK_TRUE(UpdateMemOvershoot(0, 100 * TestGb, 100 * TestGb) == 0); // An exact estimate needs no reserve at all
			CHECK_TRUE(UpdateMemOvershoot(0, 100 * TestGb, 120 * TestGb) == 0); // Nor does a conservative one, which is what clang produces
		}

		UBA_SUB_TEST(DecaysRatherThanResetting)
		{
			u64 overshoot = UpdateMemOvershoot(0, 100 * TestGb, 96 * TestGb);
			CHECK_TRUE(overshoot == 4 * TestGb);

			// A single quiet tick must not hand the whole reserve back, or the next burst has nothing covering it
			u64 afterOneQuietTick = UpdateMemOvershoot(overshoot, 100 * TestGb, 100 * TestGb);
			CHECK_TRUE(afterOneQuietTick < overshoot);
			CHECK_TRUE(afterOneQuietTick > MemPercentOf(overshoot, 90));

			// It does have to reach zero eventually, or one bad moment prices the rest of the build
			for (u32 i = 0; i != 1000; ++i)
				afterOneQuietTick = UpdateMemOvershoot(afterOneQuietTick, 100 * TestGb, 100 * TestGb);
			CHECK_TRUE(afterOneQuietTick == 0);
		}

		UBA_SUB_TEST(TakesTheWorstOfDecayAndMeasurement)
		{
			// A measurement under the decayed value must not pull the reserve down early, and one over it must win at once
			CHECK_TRUE(UpdateMemOvershoot(100 * TestGb, 10 * TestGb, 9 * TestGb) == MemPercentOf(100 * TestGb, MemOvershootDecayPercent));
			CHECK_TRUE(UpdateMemOvershoot(100 * TestGb, 200 * TestGb, 50 * TestGb) == 150 * TestGb);
		}

		return true;
	}

	// The two axes are fed different measurements, so the expected growth has to be carried from one to the other rather than the estimate being recomputed against resident memory.
	UBA_TEST(Scheduler, MemPhysicalEstimate)
	{
		Vector<MemTickGroup> groups;
		groups.push_back(MemTickGroup{ 8 * TestGb, 12 });

		MemTickInput input;
		input.memTotal = 275 * TestGb;
		input.physicalTotal = 250 * TestGb;
		input.commitLimit = 275 * TestGb;
		input.memUsed = 200 * TestGb;
		input.physicalUsed = 150 * TestGb;
		input.trackedProcessMemory = 60 * TestGb;
		input.groups = &groups;
		input.startWaitPercent = 80;
		input.startKillPercent = 96;

		UBA_SUB_TEST(HeadroomAppliesToBothAxes)
		{
			MemTickOutput out = ComputeMemTick(input, MemEstimateMode::Legacy, MemThresholdMode::Split);
			CHECK_TRUE(out.baseline == 140 * TestGb);
			CHECK_TRUE(out.estimatedProcessMemory == 96 * TestGb);
			CHECK_TRUE(out.estimate == 236 * TestGb); // 36 gb of headroom over the 200 gb committed
			CHECK_TRUE(out.physicalEstimate == 186 * TestGb);
		}

		UBA_SUB_TEST(NoHeadroomLeavesPhysicalEstimateAtMeasured)
		{
			MemTickInput noGroups = input;
			noGroups.groups = nullptr;
			noGroups.trackedProcessMemory = 0;
			MemTickOutput out = ComputeMemTick(noGroups, MemEstimateMode::Legacy, MemThresholdMode::Split);
			CHECK_TRUE(out.estimate == 200 * TestGb);
			CHECK_TRUE(out.physicalEstimate == 150 * TestGb);
		}

		// Shared pages counted once per process, and children attributed to more than one parent, can push the sampled sum past the commit charge. The subtraction is unsigned, so the wrap would produce a 16 exabyte estimate
		UBA_SUB_TEST(BaselineDoesNotUnderflow)
		{
			MemTickInput oversampled = input;
			oversampled.memUsed = 10 * TestGb;
			oversampled.groups = nullptr;
			MemTickOutput out = ComputeMemTick(oversampled, MemEstimateMode::Legacy, MemThresholdMode::Split);
			CHECK_TRUE(out.baseline == 0);
			CHECK_TRUE(out.estimate == 10 * TestGb);
			CHECK_TRUE(out.physicalEstimate == 150 * TestGb);
		}

		return true;
	}

	// Legacy predicts a group's peak once per process the group believes is running, and takes back only what the watchdog managed to sample, so a count that has drifted above reality inflates the estimate by a whole average per stale entry. Measured asks each running process how much of its group's peak it has left to reach, which cannot drift.
	UBA_TEST(Scheduler, MemEstimateNoDoubleCount)
	{
		Vector<MemTickGroup> groups;
		groups.push_back(MemTickGroup{ 4 * TestGb, 2 }); // One process has finished without the count following it down

		Vector<MemTickProcess> processes;
		processes.push_back(MemTickProcess{ 4 * TestGb, 4 * TestGb });

		MemTickInput input;
		input.memTotal = 200 * TestGb;
		input.memUsed = 100 * TestGb;
		input.trackedProcessMemory = 4 * TestGb;
		input.groups = &groups;
		input.processes = &processes;

		MemTickOutput measured = ComputeMemTick(input, MemEstimateMode::Measured, MemThresholdMode::Legacy);
		CHECK_TRUE(measured.estimate == 100 * TestGb);
		CHECK_TRUE(measured.estimatedProcessMemory == 0);

		MemTickOutput legacy = ComputeMemTick(input, MemEstimateMode::Legacy, MemThresholdMode::Legacy);
		CHECK_TRUE(legacy.estimate == 104 * TestGb);

		return true;
	}

	UBA_TEST(Scheduler, MemEstimateHeadroom)
	{
		Vector<MemTickProcess> processes;
		processes.push_back(MemTickProcess{ 4 * TestGb, 1 * TestGb });

		MemTickInput input;
		input.memTotal = 200 * TestGb;
		input.memUsed = 100 * TestGb;
		input.trackedProcessMemory = 1 * TestGb;
		input.processes = &processes;

		UBA_SUB_TEST(OnlyTheGrowthThatIsLeft)
		{
			MemTickOutput out = ComputeMemTick(input, MemEstimateMode::Measured, MemThresholdMode::Legacy);
			CHECK_TRUE(out.estimate == 103 * TestGb);
		}

		// A group average is a peak average, so a process that outgrows its group's history has no headroom left to give
		UBA_SUB_TEST(ScaleCoversProcessesAboveTheirGroupPeak)
		{
			MemTickInput scaled = input;
			scaled.headroomScale = 200;
			MemTickOutput out = ComputeMemTick(scaled, MemEstimateMode::Measured, MemThresholdMode::Legacy);
			CHECK_TRUE(out.estimate == 106 * TestGb);
		}

		// A process spawned since the last walk has no sample, so the whole average is reserved for it instead
		UBA_SUB_TEST(ReservationsCountInFull)
		{
			MemTickInput spawning = input;
			spawning.pendingReserve = 4 * TestGb;
			MemTickOutput out = ComputeMemTick(spawning, MemEstimateMode::Measured, MemThresholdMode::Legacy);
			CHECK_TRUE(out.estimate == 107 * TestGb);
		}

		return true;
	}

	// Scheduler::Start and the kill loop both assume the estimate is never optimistic about what is committed, and a process already past its group's peak must not be allowed to pay for one that is not.
	UBA_TEST(Scheduler, MemEstimateNeverBelowMeasured)
	{
		Vector<MemTickProcess> processes;
		for (u32 i = 0; i != 50; ++i)
			processes.push_back(MemTickProcess{ 0, 2 * TestGb });

		MemTickInput input;
		input.memTotal = 200 * TestGb;
		input.memUsed = 100 * TestGb;
		input.trackedProcessMemory = 100 * TestGb;
		input.processes = &processes;

		MemTickOutput out = ComputeMemTick(input, MemEstimateMode::Measured, MemThresholdMode::Legacy);
		CHECK_TRUE(out.estimate == input.memUsed);

		MemTickInput noProcesses = input;
		noProcesses.processes = nullptr;
		out = ComputeMemTick(noProcesses, MemEstimateMode::Measured, MemThresholdMode::Legacy);
		CHECK_TRUE(out.estimate == input.memUsed);

		return true;
	}

	// The watchdog walk, the exit path and the reuse path all release the same reservation, so the release has to be the one that wins rather than the one that runs. Driven sequentially here because the property is idempotence, not timing.
	UBA_TEST(Scheduler, MemPendingReserveIdempotent)
	{
		Atomic<u64> processReserve = 4 * TestGb;
		Atomic<u64> totalReserve = 10 * TestGb;

		ReleaseMemReserve(processReserve, totalReserve);
		CHECK_TRUE(processReserve == 0);
		CHECK_TRUE(totalReserve == 6 * TestGb);

		ReleaseMemReserve(processReserve, totalReserve);
		ReleaseMemReserve(processReserve, totalReserve);
		CHECK_TRUE(totalReserve == 6 * TestGb);

		return true;
	}

	UBA_TEST(Scheduler, MemConfig)
	{
		UBA_SUB_TEST(ThresholdModeStrings)
		{
			MemThresholdMode mode = MemThresholdMode::Split;
			CHECK_TRUE(TryParseMemThresholdMode(mode, TC("Legacy")) && mode == MemThresholdMode::Legacy);
			CHECK_TRUE(TryParseMemThresholdMode(mode, TC("Split")) && mode == MemThresholdMode::Split);
			CHECK_TRUE(TryParseMemThresholdMode(mode, TC("legacy")) && mode == MemThresholdMode::Legacy); // Equals ignores case, unlike the key names around it

			CHECK_TRUE(TryParseMemThresholdMode(mode, TC("Headroom")) && mode == MemThresholdMode::Headroom);

			CHECK_TRUE(!TryParseMemThresholdMode(mode, TC("Splitt")));
			CHECK_TRUE(!TryParseMemThresholdMode(mode, TC("")));
			CHECK_TRUE(mode == MemThresholdMode::Headroom); // A rejected string must not have moved the mode
		}

		// The thresholds on linux, and under wine through Z:, come from this file rather than from any api
		UBA_SUB_TEST(MemInfoFileParsing)
		{
			StringBuffer<> fileName(testRootDir);
			fileName.EnsureEndsWithSlash().Append(TCV("meminfo"));

			CHECK_TRUE(WriteUtf8TestFile(logger, fileName.data, TCV(
				"MemTotal:       65792044 kB\n"
				"MemFree:          264108 kB\n"
				"MemAvailable:   32896022 kB\n"
				"Buffers:            2048 kB\n"
				"SwapTotal:       4194304 kB\n"
				"SwapFree:        4194000 kB\n"
				"CommitLimit:    37090324 kB\n"
				"Committed_AS:   12345678 kB\n"
				"Hugepagesize:       2048 kB\n")));

			MemInfoValues values;
			CHECK_TRUE(ReadMemInfoFile(values, fileName.data));
			CHECK_TRUE(values.memTotal == 65792044ull*1024);
			CHECK_TRUE(values.memAvailable == 32896022ull*1024);
			CHECK_TRUE(values.swapTotal == 4194304ull*1024);
			CHECK_TRUE(values.swapFree == 4194000ull*1024);
			CHECK_TRUE(values.commitLimit == 37090324ull*1024 && values.committedAs == 12345678ull*1024);

			CHECK_TRUE(WriteUtf8TestFile(logger, fileName.data, TCV(
				"MemTotal:       16777216 kB\n"
				"MemAvailable:    8388608 kB\n"
				"SwapTotal:             0 kB\n"
				"SwapFree:              0 kB\n")));
			MemInfoValues noSwap;
			CHECK_TRUE(ReadMemInfoFile(noSwap, fileName.data));
			CHECK_TRUE(noSwap.memTotal == 16777216ull*1024 && noSwap.swapTotal == 0 && noSwap.swapFree == 0);

			CHECK_TRUE(WriteUtf8TestFile(logger, fileName.data, TCV(
				"MemTotal:       16777216 kB\n"
				"MemAvailable:    8388608 kB")));
			MemInfoValues unterminated;
			CHECK_TRUE(ReadMemInfoFile(unterminated, fileName.data));
			CHECK_TRUE(unterminated.memAvailable == 8388608ull*1024);

			// Without MemAvailable the machine would read as having nothing free, which would gate every spawn
			CHECK_TRUE(WriteUtf8TestFile(logger, fileName.data, TCV(
				"MemTotal:       16777216 kB\n"
				"MemFree:         1048576 kB\n")));
			MemInfoValues tooOld;
			CHECK_TRUE(!ReadMemInfoFile(tooOld, fileName.data));

			// The kernel clamps MemAvailable to zero at real exhaustion, which is the reading the thresholds exist for
			CHECK_TRUE(WriteUtf8TestFile(logger, fileName.data, TCV(
				"MemTotal:       16777216 kB\n"
				"MemAvailable:          0 kB\n")));
			MemInfoValues exhausted;
			CHECK_TRUE(ReadMemInfoFile(exhausted, fileName.data));
			CHECK_TRUE(exhausted.memTotal == 16777216ull*1024 && exhausted.memAvailable == 0);

			StringBuffer<> missing(testRootDir);
			missing.EnsureEndsWithSlash().Append(TCV("meminfo-absent"));
			MemInfoValues absent;
			CHECK_TRUE(!ReadMemInfoFile(absent, missing.data)); // No file at all is how every platform without procfs lands here
		}

		// Every field the thresholds read is derived from those four numbers, and a procfs shim can report any subset of them
		UBA_SUB_TEST(MemInfoDerivation)
		{
			MemInfoValues values;
			values.memTotal = 64 * TestGb;
			values.memAvailable = 40 * TestGb;
			values.swapTotal = 4 * TestGb;
			values.swapFree = 3 * TestGb;

			MemoryInfo info;
			MemoryInfoFromMemInfo(info, values);
			CHECK_TRUE(info.physicalTotal == 64 * TestGb && info.physicalAvailable == 40 * TestGb);
			CHECK_TRUE(info.commitLimit == 68 * TestGb); // Swap belongs to the commit axis, which is what keeps the two axes apart
			CHECK_TRUE(info.pageFileTotal == 4 * TestGb && info.pageFileInUse == 1 * TestGb);
			CHECK_TRUE(info.commitCharge == 25 * TestGb);
			CHECK_TRUE(info.commitAvailable == 43 * TestGb);
			CHECK_TRUE(info.commitCharge + info.commitAvailable == info.commitLimit);

			// SwapFree without SwapTotal would wrap the charge to the top of the range, which reads as a machine that is permanently full
			MemInfoValues freeWithoutTotal;
			freeWithoutTotal.memTotal = 64 * TestGb;
			freeWithoutTotal.memAvailable = 40 * TestGb;
			freeWithoutTotal.swapFree = 3 * TestGb;
			MemoryInfoFromMemInfo(info, freeWithoutTotal);
			CHECK_TRUE(info.pageFileInUse == 0);
			CHECK_TRUE(info.commitCharge == 24 * TestGb && info.commitAvailable == 40 * TestGb);

			// The reverse reads as swap entirely in use, which is the safe direction
			MemInfoValues totalWithoutFree;
			totalWithoutFree.memTotal = 64 * TestGb;
			totalWithoutFree.memAvailable = 40 * TestGb;
			totalWithoutFree.swapTotal = 4 * TestGb;
			MemoryInfoFromMemInfo(info, totalWithoutFree);
			CHECK_TRUE(info.pageFileInUse == 4 * TestGb && info.commitCharge == 28 * TestGb);

			MemInfoValues impossible;
			impossible.memTotal = 16 * TestGb;
			impossible.memAvailable = 32 * TestGb;
			MemoryInfoFromMemInfo(info, impossible);
			CHECK_TRUE(info.physicalAvailable == 16 * TestGb && info.commitCharge == 0);
		}

		UBA_SUB_TEST(MemInfoCommitAndCgroup)
		{
			MemInfoValues values;
			values.memTotal = 64 * TestGb;
			values.memAvailable = 40 * TestGb;
			values.swapTotal = 4 * TestGb;
			values.swapFree = 3 * TestGb;
			values.commitLimit = 36 * TestGb; // What an unenforced default reports: half of ram plus swap, which is below physical
			values.committedAs = 50 * TestGb;

			// Taking that at face value would arm the kill line at 32gb of a 64gb machine
			MemoryInfo info;
			MemoryInfoFromMemInfo(info, values);
			CHECK_TRUE(info.commitLimit == 68 * TestGb && info.commitCharge == 25 * TestGb);

			MemInfoValues enforced = values;
			enforced.commitEnforced = true;
			MemoryInfoFromMemInfo(info, enforced);
			CHECK_TRUE(info.commitLimit == 36 * TestGb && info.commitCharge == 36 * TestGb); // Committed_AS past the limit saturates rather than wrapping
			CHECK_TRUE(info.physicalTotal == 64 * TestGb);
			CHECK_TRUE(info.commitCharge + info.commitAvailable == info.commitLimit);

			// A container reads the host's figures from /proc/meminfo, so its own limit bounds both axes and the host's swap and CommitLimit stop applying
			MemInfoValues contained = enforced;
			contained.cgroupLimit = 8 * TestGb;
			contained.cgroupCurrent = 6 * TestGb;
			MemoryInfoFromMemInfo(info, contained);
			CHECK_TRUE(info.physicalTotal == 8 * TestGb && info.physicalAvailable == 2 * TestGb);
			CHECK_TRUE(info.commitLimit == 8 * TestGb && info.commitCharge == 6 * TestGb);
			CHECK_TRUE(info.pageFileTotal == 0 && info.pageFileInUse == 0);

			// Page cache the cgroup reclaims on demand is not memory a spawn has to wait for
			MemInfoValues cached = contained;
			cached.cgroupCache = 5 * TestGb;
			MemoryInfoFromMemInfo(info, cached);
			CHECK_TRUE(info.physicalAvailable == 7 * TestGb);

			MemInfoValues hostUnderPressure = cached;
			hostUnderPressure.memAvailable = 1 * TestGb;
			MemoryInfoFromMemInfo(info, hostUnderPressure);
			CHECK_TRUE(info.physicalAvailable == 1 * TestGb);

			// A limit at or above installed memory is a cgroup with nothing to say
			MemInfoValues atLimit = values;
			atLimit.cgroupLimit = 64 * TestGb;
			atLimit.cgroupCurrent = 60 * TestGb;
			MemoryInfoFromMemInfo(info, atLimit);
			CHECK_TRUE(info.physicalTotal == 64 * TestGb && info.physicalAvailable == 40 * TestGb);

			// Usage past the limit cannot wrap what is left
			MemInfoValues over = contained;
			over.cgroupCurrent = 9 * TestGb;
			MemoryInfoFromMemInfo(info, over);
			CHECK_TRUE(info.physicalAvailable == 0 && info.commitCharge <= info.commitLimit);
		}

		UBA_SUB_TEST(MemInfoFeedsBothAxes)
		{
			MemInfoValues values;
			values.memTotal = 64 * TestGb;
			values.memAvailable = 40 * TestGb;
			values.swapTotal = 4 * TestGb;
			values.swapFree = 4 * TestGb;

			MemoryInfo info;
			MemoryInfoFromMemInfo(info, values);

			MemTickInput hostLike;
			hostLike.physicalTotal = info.physicalTotal;
			hostLike.commitLimit = info.commitLimit;
			hostLike.commitKillReserve = 4 * TestGb;
			hostLike.physicalKillReserve = 4 * TestGb;

			MemTickOutput out = ComputeMemTick(hostLike, MemEstimateMode::Legacy, MemThresholdMode::Headroom);
			CHECK_TRUE(out.killThreshold == 64 * TestGb);
			CHECK_TRUE(out.physicalKillThreshold == 60 * TestGb);
		}

		// A reserve is written as a size rather than a number, so the parse has to accept the suffixed form the toml uses
		UBA_SUB_TEST(ReservesParseAsByteSizes)
		{
			ConfigTable table;
			table.AddValue(TC("MemCommitWaitReserve"), TC("20gb"));
			table.AddValue(TC("MemPhysicalWaitReserve"), TC("512mb"));

			u64 reserve = 0;
			CHECK_TRUE(table.GetValueAsBytes(reserve, TC("MemCommitWaitReserve")) && reserve == 20ull*1024*1024*1024);
			CHECK_TRUE(table.GetValueAsBytes(reserve, TC("MemPhysicalWaitReserve")) && reserve == 512ull*1024*1024);
			CHECK_TRUE(!table.GetValueAsBytes(reserve, TC("Absent")) && reserve == 512ull*1024*1024); // An absent key leaves the reserve alone
		}

		UBA_SUB_TEST(EstimateModeStrings)
		{
			MemEstimateMode mode = MemEstimateMode::Measured;
			CHECK_TRUE(TryParseMemEstimateMode(mode, TC("Legacy")) && mode == MemEstimateMode::Legacy);
			CHECK_TRUE(TryParseMemEstimateMode(mode, TC("Measured")) && mode == MemEstimateMode::Measured);
			CHECK_TRUE(TryParseMemEstimateMode(mode, TC("legacy")) && mode == MemEstimateMode::Legacy);

			CHECK_TRUE(!TryParseMemEstimateMode(mode, TC("Measure")));
			CHECK_TRUE(!TryParseMemEstimateMode(mode, TC("")));
			CHECK_TRUE(mode == MemEstimateMode::Legacy);
		}

		// The headroom scale is not a percent of a total, so it is allowed above 100 and only has to stay inside a u8
		UBA_SUB_TEST(HeadroomScaleAcceptsOverHundred)
		{
			ConfigTable table;
			table.AddValue(TC("Zero"), u32(0));
			table.AddValue(TC("Truncating"), u32(256));
			table.AddValue(TC("Valid"), u32(125));

			u8 scale = 100;
			GetValueAsU8InRange(scale, table, TC("Zero"), 1, 255, logger);
			CHECK_TRUE(scale == 100);
			GetValueAsU8InRange(scale, table, TC("Truncating"), 1, 255, logger);
			CHECK_TRUE(scale == 100);
			GetValueAsU8InRange(scale, table, TC("Valid"), 1, 255, logger);
			CHECK_TRUE(scale == 125);
		}

		// A percent is read into a u32 before it is narrowed, so without the range check 300 would silently become 44 and 0 would silently disable the threshold it belongs to
		UBA_SUB_TEST(PercentsOutsideRangeAreRejected)
		{
			ConfigTable table;
			table.AddValue(TC("Zero"), u32(0));
			table.AddValue(TC("Truncating"), u32(300));
			table.AddValue(TC("Valid"), u32(92));

			u8 percent = 85;
			GetValueAsMemPercent(percent, table, TC("Absent"), logger);
			CHECK_TRUE(percent == 85);
			GetValueAsMemPercent(percent, table, TC("Zero"), logger);
			CHECK_TRUE(percent == 85);
			GetValueAsMemPercent(percent, table, TC("Truncating"), logger);
			CHECK_TRUE(percent == 85);
			GetValueAsMemPercent(percent, table, TC("Valid"), logger);
			CHECK_TRUE(percent == 92);
		}

		// Every key is mapped to its field by hand, so a typo would leave that feature off with nothing to show for it
		UBA_SUB_TEST(WatchdogConfigKeysMapToFields)
		{
			ConfigTable table;
			table.AddValue(TC("MemTracingLevel"), u32(3));
			table.AddValue(TC("MemStartWaitPercent"), u32(70));
			table.AddValue(TC("MemStartKillPercent"), u32(90));
			table.AddValue(TC("MemCommitWaitPercent"), u32(80));
			table.AddValue(TC("MemCommitKillPercent"), u32(95));
			table.AddValue(TC("MemHeadroomScale"), u32(125));
			table.AddValue(TC("MemPagefileActivityThreshold"), u32(4096));
			table.AddValue(TC("MemSampleIntervalMs"), u32(500));
			table.AddValue(TC("MemSampleIntervalBusyMs"), u32(250));
			table.AddValue(TC("MemGroupMaxEntries"), u32(1000));
			table.AddValue(TC("MemGroupPruneBuilds"), u32(20));
			table.AddValue(TC("MemCommitWaitReserve"), TC("20gb"));
			table.AddValue(TC("MemCommitKillReserve"), TC("4gb"));
			table.AddValue(TC("MemPhysicalWaitReserve"), TC("512mb"));
			table.AddValue(TC("MemPhysicalKillReserve"), TC("2gb"));
			table.AddValue(TC("MemThresholdMode"), TC("Headroom"));
			table.AddValue(TC("MemEstimateMode"), TC("Measured"));

			MemoryWatchdogCreateInfo info;
			ApplyMemoryWatchdogConfig(info, table, logger);

			CHECK_TRUE(info.tracingLevel == 3);
			CHECK_TRUE(info.startWaitPercent == 70);
			CHECK_TRUE(info.startKillPercent == 90);
			CHECK_TRUE(info.commitWaitPercent == 80);
			CHECK_TRUE(info.commitKillPercent == 95);
			CHECK_TRUE(info.headroomScale == 125);
			CHECK_TRUE(info.pagefileActivityThreshold == 4096);
			CHECK_TRUE(info.sampleIntervalMs == 500);
			CHECK_TRUE(info.sampleIntervalBusyMs == 250);
			CHECK_TRUE(info.groupMaxEntries == 1000);
			CHECK_TRUE(info.groupPruneBuilds == 20);
			CHECK_TRUE(info.commitWaitReserve == 20ull*1024*1024*1024);
			CHECK_TRUE(info.commitKillReserve == 4ull*1024*1024*1024);
			CHECK_TRUE(info.physicalWaitReserve == 512ull*1024*1024);
			CHECK_TRUE(info.physicalKillReserve == 2ull*1024*1024*1024);
			CHECK_TRUE(info.thresholdMode == MemThresholdMode::Headroom);
			CHECK_TRUE(info.estimateMode == MemEstimateMode::Measured);

			ConfigTable empty;
			MemoryWatchdogCreateInfo untouched;
			ApplyMemoryWatchdogConfig(untouched, empty, logger);
			CHECK_TRUE(untouched.thresholdMode == MemThresholdMode::Legacy && untouched.startWaitPercent == 85 && untouched.sampleIntervalMs == 1000);
		}

		// Defaults decide what a machine with no [Scheduler] table gets, so an accidental flip has to fail here
		UBA_SUB_TEST(DefaultsAreLegacy)
		{
			MemTickInput defaults;
			CHECK_TRUE(defaults.commitWaitPercent == 100);
			CHECK_TRUE(defaults.commitKillPercent == 100);
			CHECK_TRUE(defaults.headroomScale == 100);
			CHECK_TRUE(defaults.pendingReserve == 0);
			CHECK_TRUE(defaults.commitWaitReserve == 0); // Zero reserves are what keep Headroom inert if the mode is set without them
			CHECK_TRUE(defaults.commitKillReserve == 0);
			CHECK_TRUE(defaults.physicalWaitReserve == 0);
			CHECK_TRUE(defaults.physicalKillReserve == 0);
		}

		return true;
	}

	// Whatever the watchdog decides, it decides on these numbers, so they have to be self consistent on the machine running the test rather than only on the one the arithmetic was tuned against.
	UBA_TEST(Scheduler, MemoryInfo)
	{
		MemoryInfo info;
		// False carries the unmeasured shape rather than an answer, which only the platforms below can produce
		if (!GetMemoryInfo2(logger, info))
		{
			CHECK_TRUE(!IsWindows && !IsMac && !IsLinux);
			CHECK_TRUE(info.physicalTotal == 0 && info.physicalAvailable == 0 && info.commitCharge == 0);
			return true;
		}

		CHECK_TRUE(info.physicalTotal != 0);
		CHECK_TRUE(info.pageFileInUse <= info.pageFileTotal);
		CHECK_TRUE(info.physicalAvailable <= info.physicalTotal);
		// Not comparable to physicalTotal either way: with the page file off the commit limit is physical minus what the kernel holds back
		CHECK_TRUE(info.commitLimit != 0);
		CHECK_TRUE(info.commitCharge <= info.commitLimit);
		CHECK_TRUE(info.commitAvailable <= info.commitLimit);
		CHECK_TRUE(info.commitCharge + info.commitAvailable == info.commitLimit);

		u64 memAvail = 0;
		u64 memTotal = 0;
		CHECK_TRUE(GetMemoryInfo(logger, memAvail, memTotal));
		CHECK_TRUE(memTotal != 0);
		CHECK_TRUE(memAvail <= memTotal);

		return true;
	}

	// The tomls shipped next to the binaries are what configures a real build, and the loader is case sensitive, so a mistyped key leaves its feature off with nothing to show for it
	UBA_TEST(Scheduler, ShippedConfigFiles)
	{
		StringBuffer<512> dir;
		CHECK_TRUE(GetDirectoryOfCurrentModule(logger, dir));
		dir.EnsureEndsWithSlash();

		constexpr u64 expectedKillReserve = 4ull * 1024 * 1024 * 1024;

		StringBuffer<512> hostFile(dir);
		hostFile.Append(TCV("UbaHost.toml"));
		if constexpr (IsWindows && IsHostArm) // Windows arm64 ships neither config
			if (!FileExists(logger, hostFile.data))
				return true;
		CHECK_TRUE(FileExists(logger, hostFile.data));
		{
			Config config;
			CHECK_TRUE(config.LoadFromFile(logger, hostFile.data));
			const ConfigTable* scheduler = config.GetTable(TC("Scheduler"));
			CHECK_TRUE(scheduler != nullptr);

			bool watchdog = false;
			CHECK_TRUE(scheduler->GetValueAsBool(watchdog, TC("MemWatchdog")) && watchdog);

			MemoryWatchdogCreateInfo info;
			ApplyMemoryWatchdogConfig(info, *scheduler, logger);
			CHECK_TRUE(info.thresholdMode == MemThresholdMode::Headroom);
			CHECK_TRUE(info.commitKillReserve == expectedKillReserve && info.physicalKillReserve == expectedKillReserve);
			CHECK_TRUE(!info.commitWaitReserve && !info.physicalWaitReserve); // Zero measures the wait reserve each tick instead of fixing it
		}

		StringBuffer<512> agentFile(dir);
		agentFile.Append(TCV("UbaAgent.toml"));
		CHECK_TRUE(FileExists(logger, agentFile.data));
		Config agentConfig;
		CHECK_TRUE(agentConfig.LoadFromFile(logger, agentFile.data));
		const ConfigTable* session = agentConfig.GetTable(TC("Session"));
		CHECK_TRUE(session != nullptr);

		const tchar* modeStr = nullptr;
		MemThresholdMode mode = MemThresholdMode::Legacy;
		CHECK_TRUE(session->GetValueAsString(modeStr, TC("MemThresholdMode")) && TryParseMemThresholdMode(mode, modeStr));
		CHECK_TRUE(mode == MemThresholdMode::Headroom);

		u64 waitReserve = 0;
		u64 killReserve = 0;
		CHECK_TRUE(session->GetValueAsBytes(waitReserve, TC("MemWaitReserve")) && waitReserve == 2 * expectedKillReserve);
		CHECK_TRUE(session->GetValueAsBytes(killReserve, TC("MemKillReserve")) && killReserve == expectedKillReserve);

		// Still read in the other modes and when a memory query fails, so they have to stay valid rather than being left behind
		u8 waitPercent = 0;
		u8 killPercent = 0;
		GetValueAsMemPercent(waitPercent, *session, TC("MemWaitLoadPercent"), logger);
		GetValueAsMemPercent(killPercent, *session, TC("MemKillLoadPercent"), logger);
		CHECK_TRUE(waitPercent == 80 && killPercent == 90);

		return true;
	}

	// Group ids are 64 bit hashes, and the u32 overload of Parse saturates rather than failing, so every link above 2^32 used to arrive as 0xFFFFFFFF and share one average across the whole spread of link sizes.
	UBA_TEST(Scheduler, MemGroupIdRoundTrip)
	{
		return RunLocal(logger, testRootDir, [](LoggerWithWriter& logger, SessionServer& session, const tchar* workingDir, const RunProcessFunction&, uintptr_t)
			{
				StringBuffer<> yamlFile;
				yamlFile.Append(workingDir).EnsureEndsWithSlash().Append(TCV("Actions.yaml"));
				StringBuffer<1024> yaml;
				yaml.Append(TCV("processes:\n"));
				yaml.Append(TCV("  - id: 0\n"));
				yaml.Append(TCV("    app: ")).Append(GetSystemApplication()).Append('\n');
				yaml.Append(TCV("    dir: ")).Append(workingDir).Append('\n');
				yaml.Append(TCV("    memgroup: 18446744073709551615\n"));
				yaml.Append(TCV("  - id: 1\n"));
				yaml.Append(TCV("    app: ")).Append(GetSystemApplication()).Append('\n');
				yaml.Append(TCV("    dir: ")).Append(workingDir).Append('\n');
				CHECK_TRUE(WriteUtf8TestFile(logger, yamlFile.data, yaml));

				SchedulerCreateInfo info(session);
				Scheduler scheduler(info);
				u32 enqueueCount = 0;
				bool callbackSucceeded = true;
				CHECK_TRUE(scheduler.EnqueueFromFile(yamlFile.data, [&](EnqueueProcessInfo& epi)
					{
						// The second action carries no memgroup at all, which is what proves the key is reset between actions
						callbackSucceeded &= epi.memoryGroupId == (enqueueCount == 0 ? ~0ull : 0ull);
						++enqueueCount;
					}));
				CHECK_TRUE(callbackSucceeded);
				CHECK_TRUE(enqueueCount == 2);
				scheduler.Cancel();
				return true;
			});
	}

	// The memgroups file is the only memory history a build starts with, so a format change that quietly drops it costs a full build of cold predictions on every machine that reads it.
	UBA_TEST(Scheduler, MemGroupTable)
	{
		UBA_SUB_TEST(RoundTripsCurrentVersion)
		{
			Vector<MemGroupRecord> records;
			records.push_back(MemGroupRecord{ 1, 3*1024*1024, 7 });
			records.push_back(MemGroupRecord{ ~0ull, 24ull*1024*1024*1024, 9 });

			Vector<u8> data;
			data.resize(GetMemTrackTableWriteSize(records.size()));
			WriteMemTrackTable(data.data(), data.size(), 9, records);

			Vector<MemGroupRecord> loaded;
			u32 buildIndex = 0;
			CHECK_TRUE(ParseMemTrackTable(loaded, buildIndex, data.data(), data.size()));
			CHECK_TRUE(buildIndex == 9);
			CHECK_TRUE(loaded.size() == 2);
			CHECK_TRUE(loaded[0].key == 1);
			CHECK_TRUE(loaded[0].average == 3*1024*1024);
			CHECK_TRUE(loaded[0].lastUsedBuildIndex == 7);
			CHECK_TRUE(loaded[1].key == ~0ull);
			CHECK_TRUE(loaded[1].average == 24ull*1024*1024*1024);
			CHECK_TRUE(loaded[1].lastUsedBuildIndex == 9);
		}

		UBA_SUB_TEST(UpgradesVersion2)
		{
			Vector<u8> data;
			data.resize(sizeof(u16) + 2*sizeof(u64)*3);
			BinaryWriter writer(data.data(), 0, data.size());
			writer.WriteU16(2);
			writer.WriteU64(11);
			writer.WriteU64(100);
			writer.WriteU64(200);
			writer.WriteU64(22);
			writer.WriteU64(0);
			writer.WriteU64(300);

			Vector<MemGroupRecord> loaded;
			u32 buildIndex = ~0u;
			CHECK_TRUE(ParseMemTrackTable(loaded, buildIndex, data.data(), data.size()));
			CHECK_TRUE(buildIndex == 0); // Version 2 carried no build index
			CHECK_TRUE(loaded.size() == 2);
			CHECK_TRUE(loaded[0].key == 11);
			CHECK_TRUE(loaded[0].average == 200); // The baseline between key and average is read past, not read as the average
			CHECK_TRUE(loaded[1].key == 22);
			CHECK_TRUE(loaded[1].average == 300);
			// Stamped as used by the build doing the upgrade. Stamping them as never used would hand pruning an entire table to delete
			CHECK_TRUE(loaded[0].lastUsedBuildIndex == 1);
			CHECK_TRUE(loaded[1].lastUsedBuildIndex == 1);
		}

		// Version 3 is the wider of the two old records: it has both the dropped baseline and a stamp, so getting its stride wrong shifts every field of every record after the first
		UBA_SUB_TEST(UpgradesVersion3)
		{
			Vector<u8> data;
			data.resize(sizeof(u16) + sizeof(u32) + 2*(sizeof(u64)*3 + sizeof(u32)));
			BinaryWriter writer(data.data(), 0, data.size());
			writer.WriteU16(3);
			writer.WriteU32(4);
			writer.WriteU64(11);
			writer.WriteU64(100); // Baseline, dropped
			writer.WriteU64(200);
			writer.WriteU32(3);
			writer.WriteU64(22);
			writer.WriteU64(0);
			writer.WriteU64(300);
			writer.WriteU32(4);

			Vector<MemGroupRecord> loaded;
			u32 buildIndex = 0;
			CHECK_TRUE(ParseMemTrackTable(loaded, buildIndex, data.data(), data.size()));
			CHECK_TRUE(buildIndex == 4);
			CHECK_TRUE(loaded.size() == 2);
			CHECK_TRUE(loaded[0].key == 11);
			CHECK_TRUE(loaded[0].average == 200);
			CHECK_TRUE(loaded[0].lastUsedBuildIndex == 3); // Its own stamp survives, unlike version 2 which has none to keep
			CHECK_TRUE(loaded[1].key == 22);
			CHECK_TRUE(loaded[1].average == 300);
			CHECK_TRUE(loaded[1].lastUsedBuildIndex == 4);
		}

		UBA_SUB_TEST(RejectsUnreadableFiles)
		{
			Vector<MemGroupRecord> loaded;
			u32 buildIndex = 0;
			u8 tooSmall[1] = {};
			CHECK_TRUE(!ParseMemTrackTable(loaded, buildIndex, tooSmall, sizeof(tooSmall))); // Not even a version fits

			Vector<u8> unknownVersion;
			unknownVersion.resize(sizeof(u16));
			BinaryWriter(unknownVersion.data(), 0, unknownVersion.size()).WriteU16(1);
			CHECK_TRUE(!ParseMemTrackTable(loaded, buildIndex, unknownVersion.data(), unknownVersion.size()));

			Vector<u8> headerOnly;
			headerOnly.resize(sizeof(u16));
			BinaryWriter(headerOnly.data(), 0, headerOnly.size()).WriteU16(MemTrackTableVersion);
			CHECK_TRUE(!ParseMemTrackTable(loaded, buildIndex, headerOnly.data(), headerOnly.size())); // Current version without its build index

			CHECK_TRUE(loaded.empty());
		}

		UBA_SUB_TEST(IgnoresTruncatedTrailingRecord)
		{
			Vector<MemGroupRecord> records;
			records.push_back(MemGroupRecord{ 1, 4, 2 });
			records.push_back(MemGroupRecord{ 2, 8, 2 });

			Vector<u8> data;
			data.resize(GetMemTrackTableWriteSize(records.size()));
			WriteMemTrackTable(data.data(), data.size(), 2, records);

			Vector<MemGroupRecord> loaded;
			u32 buildIndex = 0;
			CHECK_TRUE(ParseMemTrackTable(loaded, buildIndex, data.data(), data.size() - 4));
			CHECK_TRUE(loaded.size() == 1);
			CHECK_TRUE(loaded[0].key == 1);
		}

		UBA_SUB_TEST(PruningKeepsRecentBuilds)
		{
			Vector<MemGroupRecord> records;
			for (u32 i = 1; i != 6; ++i)
				records.push_back(MemGroupRecord{ i, i, i });

			PruneMemTrackRecords(records, 5, 0, 0);
			CHECK_TRUE(records.size() == 5); // Both limits off is what ships

			PruneMemTrackRecords(records, 5, 3, 0);
			CHECK_TRUE(records.size() == 3);
			for (const MemGroupRecord& record : records)
				CHECK_TRUE(record.lastUsedBuildIndex >= 3);
		}

		UBA_SUB_TEST(EntryCapKeepsMostRecentlyUsed)
		{
			Vector<MemGroupRecord> records;
			records.push_back(MemGroupRecord{ 10, 0, 4 });
			records.push_back(MemGroupRecord{ 20, 0, 9 });
			records.push_back(MemGroupRecord{ 5, 0, 9 });
			records.push_back(MemGroupRecord{ 30, 0, 1 });

			PruneMemTrackRecords(records, 9, 0, 2);
			CHECK_TRUE(records.size() == 2);
			CHECK_TRUE(records[0].key == 5); // Ties break on key, so a truncated table does not depend on hash order
			CHECK_TRUE(records[1].key == 20);
		}

		UBA_SUB_TEST(StampsAheadOfThisBuildSurvive)
		{
			Vector<MemGroupRecord> records;
			records.push_back(MemGroupRecord{ 1, 0, 100 });

			PruneMemTrackRecords(records, 2, 1, 0);
			CHECK_TRUE(records.size() == 1); // A file that outlived a counter reset says nothing about age
		}

		return true;
	}
}
