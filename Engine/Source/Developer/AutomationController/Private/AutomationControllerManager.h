// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "Misc/Guid.h"
#include "Containers/Queue.h"
#include "Misc/AutomationTest.h"
#include "IAutomationControllerManager.h"
#include "IMessageContext.h"
#include "MessageEndpoint.h"
#include "AutomationDeviceClusterManager.h"
#include "AutomationReportManager.h"
#include "AutomatedTestResults.h"
#include "AutomationPassJournal.h"
#include "Async/Future.h"
#include "ImageComparer.h"
#include "Interfaces/IScreenShotManager.h"
#include "Misc/EngineVersion.h"
#include "HAL/PlatformProperties.h"

struct FAutomationWorkerMessageBase;


/**
 * Implements the AutomationController module.
 */
class FAutomationControllerManager : public IAutomationControllerManager
{
public:
	FAutomationControllerManager();

	// IAutomationController Interface
	virtual void RequestAvailableWorkers( const FGuid& InSessionId ) override;
	virtual bool IsReadyForTests() override;
	virtual void RequestTests() override;
	virtual void RunTests( const bool bIsLocalSession) override;
	virtual void StopTests() override;
	virtual void Init() override;
	virtual void RequestLoadAsset( const FString& InAssetName ) override;
	virtual void Tick() override;

	virtual void SetNumPasses(const int32 InNumPasses) override
	{
		NumTestPasses = InNumPasses;
	}

	virtual int32 GetNumPasses() override
	{
		return NumTestPasses;
	}

	virtual bool IsSendAnalytics() const override
	{
		return bSendAnalytics;
	}

	virtual void SetSendAnalytics(const bool bNewValue) override
	{
		bSendAnalytics = bNewValue;
	}

	virtual bool KeepPIEOpen() const override
	{
		return bKeepPIEOpen;
	}

	virtual void SetKeepPIEOpen(const bool bNewValue) override
	{
		bKeepPIEOpen = bNewValue;
	}

	virtual void SetFilter( TSharedPtr< AutomationFilterCollection > InFilter ) override
	{
		ReportManager.SetFilter( InFilter );
	}

	virtual TArray <TSharedPtr <IAutomationReport> >& GetFilteredReports() override
	{
		return ReportManager.GetFilteredReports();
	}

	virtual TArray <TSharedPtr <IAutomationReport> > GetEnabledReports() override
	{
		return ReportManager.GetEnabledTestReports();
	}

	virtual int32 GetNumDeviceClusters() const override
	{
		return DeviceClusterManager.GetNumClusters();
	}

	virtual int32 GetNumDevicesInCluster(const int32 ClusterIndex) const override
	{
		return DeviceClusterManager.GetNumDevicesInCluster(ClusterIndex);
	}

	virtual FString GetClusterGroupName(const int32 ClusterIndex) const override
	{
		return DeviceClusterManager.GetClusterGroupName(ClusterIndex);
	}

	virtual FString GetDeviceTypeName(const int32 ClusterIndex) const override
	{
		return DeviceClusterManager.GetClusterDeviceType(ClusterIndex);
	}

	virtual FString GetDeviceName(const int32 ClusterIndex, const int32 DeviceIndex) const override
	{
		return DeviceClusterManager.GetClusterDeviceName(ClusterIndex, DeviceIndex);
	}

	virtual FGuid GetGameInstanceId(const int32 ClusterIndex, const int32 DeviceIndex) const override
	{
		return DeviceClusterManager.GetClusterGameInstanceId(ClusterIndex, DeviceIndex);
	}

	virtual FString GetGameInstanceName(const int32 ClusterIndex, const int32 DeviceIndex) const override
	{
		return DeviceClusterManager.GetClusterGameInstance(ClusterIndex, DeviceIndex);
	}

	virtual void SetVisibleTestsEnabled(const bool bEnabled) override
	{
		ReportManager.SetVisibleTestsEnabled (bEnabled);
	}

	virtual int32 GetEnabledTestsNum() const override
	{
		return ReportManager.GetEnabledTestsNum();
	}

	virtual void GetTestRunProgress(int32& OutCompleted, int32& OutTotal) const override
	{
		OutCompleted = NumTestRunsCompleted;
		OutTotal = NumTestRunsTotal;
	}

	virtual void GetEnabledTestNames(TArray<FString>& OutEnabledTestNames) const override
	{
		ReportManager.GetEnabledTestNames(OutEnabledTestNames);
	}

	virtual void GetFilteredTestNames(TArray<FString>& OutFilteredTestNames) const override
	{
		ReportManager.GetFilteredTestNames(OutFilteredTestNames);
	}

	virtual void SetEnabledTests(const TArray<FString>& EnabledTests) override
	{
		ReportManager.SetEnabledTests(EnabledTests);
	}

	virtual void ResetDevicePingTimes() override;

	virtual EAutomationControllerModuleState::Type GetTestState( ) const override
	{
		return AutomationTestState;
	}

	virtual void SetDeveloperDirectoryIncluded(const bool bInDeveloperDirectoryIncluded) override
	{
		bDeveloperDirectoryIncluded = bInDeveloperDirectoryIncluded;
	}

	virtual bool IsDeveloperDirectoryIncluded(void) const override
	{
		return bDeveloperDirectoryIncluded;
	}

	virtual void SetRequestedTestFlags(const EAutomationTestFlags InRequestedTestFlags) override
	{
		RequestedTestFlags = InRequestedTestFlags;
		RequestTests();
	}

	virtual const bool CheckTestResultsAvailable() const override
	{
		return 	bTestResultsAvailable;
	}

	virtual const bool ReportsHaveErrors() const override
	{
		return bHasErrors;
	}

	virtual const bool ReportsHaveWarnings() const override
	{
		return bHasWarning;
	}

	virtual const bool ReportsHaveLogs() const override
	{
		return bHasLogs;
	}

	virtual const int32 NumReportsWithErrors() const override
	{
		return ReportsWithErrorsCount;
	}

	virtual const int32 GetErrorTotal() const override
	{
		return ErrorTotal;
	}

	virtual void ClearAutomationReports() override
	{
		ReportManager.Empty();
	}

	virtual const bool ExportReport(uint32 FileExportTypeMask) override;
	virtual bool IsTestRunnable( IAutomationReportPtr InReport ) const override;
	virtual void RemoveCallbacks() override;
	virtual void Shutdown() override;
	virtual void Startup() override;

	virtual FOnAutomationControllerManagerShutdown& OnShutdown( ) override
	{
		return ShutdownDelegate;
	}

	virtual FOnAutomationControllerManagerTestsAvailable& OnTestsAvailable( ) override
	{
		return TestsAvailableDelegate;
	}

	virtual FOnAutomationControllerTestsRefreshed& OnTestsRefreshed( ) override
	{
		return TestsRefreshedDelegate;
	}

	virtual FOnAutomationControllerTestsComplete& OnTestsComplete() override
	{
		return TestsCompleteDelegate;
	}

	virtual FOnAutomationControllerReset& OnControllerReset() override
	{
		return ControllerResetDelegate;
	}


	virtual bool IsDeviceGroupFlagSet( EAutomationDeviceGroupTypes::Type InDeviceGroup ) const override;
	virtual void ToggleDeviceGroupFlag( EAutomationDeviceGroupTypes::Type InDeviceGroup ) override;
	virtual void UpdateDeviceGroups() override;

	virtual FString GetReportOutputPath() const override;

	virtual void ResetAutomationTestTimeout(const TCHAR* Reason) override;
	
protected:

	/**
	 * Adds a ping result from a running test.
	 *
	 * @param ResponderInstanceId The worker instance identifier that responded to a ping.
	 */
	void AddPingResult(const FGuid& ResponderInstanceId);

	/**
	* Spew all of our results of the test out to the log.
	*/
	void ReportTestResults();

	/**
	 * Generates a serialized json string that contains all of our test report data
	 */
	bool GenerateJsonTestPassSummary(FAutomatedTestPassResults& SerializedPassResults, FString& OutTestReportJson);

	/**
	 * Create a json file that contains all of our test report data at /saved/automation/logs/AutomationReport-{CL}-{DateTime}.json
	 */
	bool SaveJsonTestPassSummary(const FString& TestReportJson);

	/**
	 * Braodcasts a serialized json string that contains all of our test report data
	 */
	void BroadcastJsonTestPassSummary(const FString& TestReportJson);

	/**
	 * Generates a full html report of the testing, which may include links to images.  All of it will be bundled under a folder.
	 */
	bool GenerateTestPassHtmlIndex();

	/**
	 * Reflects the previous pass on the reports for -ResumeRunTest, from the journal or else from index.json, and returns true when the
	 * journal was the source, which the new pass then appends to.
	 */
	bool LoadPassResultsForResume(TArray<IAutomationReportPtr> TestReports, int32& OutJournalLastSeq, TSet<FString>& OutReflectedTestPaths, bool& bOutSeedAllKnownResults, FAutomatedTestPassResults& OutJournalOnly);

	/** Renders index.json from the current results and marks the journal with the record it covers, rule 3 in AutomationPassJournal.h. */
	bool RenderPassSnapshot();
	/** Ends journal mode for the pass when a record could not be taken or the journal not opened, rule 7 in AutomationPassJournal.h. */
	void OnJournalFault(const TCHAR* Record);

	/** Renders a snapshot when results changed and the interval has passed, keeping the html report live without a render per test. */
	void TickPassSnapshot();

	/**
	* Gather all info, warning, and error lines generated over the course of a test.
	*
	* @param TestName The test that was just run.
	* @param TestResult All of the messages of note generated during the test case.
	*/
	void CollectTestResults(TSharedPtr<IAutomationReport> Report, const FAutomationTestResults& Results);

	/** Sets a report's results for the current pass, counting the run as completed the first time it reaches a final state. */
	void SetTestResults(const TSharedPtr<IAutomationReport>& Report, const int32 ClusterIndex, const FAutomationTestResults& Results);

	/**
	 * Checks the child result.
	 *
	 * @param InReport The child result to check.
	 */
	void CheckChildResult( TSharedPtr< IAutomationReport > InReport );

	FString SlugString(const FString& DisplayString) const;

	FString CopyArtifact(const FString& DestFolder, const FString& SourceFile) const;

	/**
	 * Execute the next task thats available.
	 *
	 * @param ClusterIndex The Cluster index of the device type we intend to use.
	 * @param bAllTestsCompleted Whether all tests have been completed.
	 */
	void ExecuteNextTask( int32 ClusterIndex, OUT bool& bAllTestsCompleted );

	/* Report an image comparison result */
	void ReportImageComparisonResult(const FAutomationWorkerImageComparisonResults& Result);

	/** Process the comparison queue to see if there are comparisons we need to respond to the test with. */
	void ProcessComparisonQueue();

	/** Distributes any tests that are pending and deal with tests finishing. */
	void ProcessAvailableTasks();

	/** Processes the results after tests are complete. */
	void ProcessResults();

	/** Ends the run: exports the results, stops the worker sessions, fires the complete delegate and reports Disabled if no active device is left. */
	void CompleteTestRun();

	/** Ends the run if it is still Running and no cluster is distributing. Idempotent, so any site that may have emptied the mask can call it. */
	void TryCompleteTestRun();

	/** Fails the tracked request at Index with Reason, reports and collects the verdict, frees its device and drops the request. */
	void FailRunningRequest(const int32 Index, const FString& Reason);

	/** Sends a tracked request again, unchanged, after its worker kept reporting it is not running it. Once per request. */
	void ResendRunningRequest(const int32 Index);

	/** Pings a worker with the next ping sequence, which its pong echoes. */
	void SendPing(const FMessageAddress& WorkerAddress);

	/** Records the fence for a worker, never lowering it, so every later message to the worker repeats it. Returns the fence in force. */
	uint32 RaiseFence(const FMessageAddress& WorkerAddress, uint32 ThroughDispatchId);

	/** Sends a worker a StopTests scoped to this controller's requests up to ThroughDispatchId, raising its fence first. */
	void FenceWorker(const FMessageAddress& WorkerAddress, uint32 ThroughDispatchId, bool bEndOfRun);

	/**
	 * Removes the test info for a request. Keyed on the request, as the device may be holding a later one by now.
	 *
	 * @param InDispatchId Identifier of the request whose tracking should be dropped.
	 */
	void RemoveTestRunning(uint32 InDispatchId);

	/**
	 * Removes the test info for a device. Only for workers too old to name the request; prefer RemoveTestRunning.
	 *
	 * @param OwnerInstanceId Instance identifier of the device whose tracking should be dropped.
	 */
	void RemoveTestRunningByInstance(const FGuid& OwnerInstanceId);

	/** Finds the running test a DispatchId belongs to, or INDEX_NONE if it has already been dealt with. */
	int32 FindTestRunningIndex(uint32 InDispatchId) const;

	/** DispatchId of the request tracked on a worker for a report, or zero when none is; a worker can carry an older request still waited on. */
	uint32 FindDispatchIdForWorker(const FMessageAddress& WorkerAddress, const TSharedPtr<IAutomationReport>& Report) const;

	/** Changes the controller state. */
	void SetControllerStatus( EAutomationControllerModuleState::Type AutomationTestState );

	/** Stores the tests that are valid for a particular device classification. */
	void SetTestNames(const FGuid& AutomationWorkerInstanceId, TArray<FAutomationTestInfo>& TestInfo);

	/** Updates the tests to ensure they are all still running. */
	void UpdateTests();

	/** Sends stop session message to worker instances. */
	void StopStartedTestSessions();

	/**
	 * Send a message in an unified way with passing correct Instance Id into the message we are going to send.
	 *
	 * @param Message The message to be sent.
	 * @param TypeInfo The type information about the message to be sent.
	 * @param ControllerAddress The message address of the receiver.
	 */
	void SendMessage(FAutomationWorkerMessageBase* Message, UScriptStruct* TypeInfo, const FMessageAddress& ControllerAddress);

private:

	/** Handles FAutomationWorkerFindWorkersResponse messages. */
	void HandleFindWorkersResponseMessage( const FAutomationWorkerFindWorkersResponse& Message, const TSharedRef<IMessageContext>& Context );

	/** Handles FAutomationWorkerPong messages. */
	void HandlePongMessage( const FAutomationWorkerPong& Message, const TSharedRef<IMessageContext>& Context );

	/** Handles FAutomationWorkerScreenImage messages. */
	void HandleReceivedScreenShot( const FAutomationWorkerScreenImage& Message, const TSharedRef<IMessageContext>& Context );

	/** Handles FAutomationWorkerScreenshotComparisonResult messages. */
	void HandleReceivedComparisonResult( const FAutomationWorkerImageComparisonResults& Message, const TSharedRef<IMessageContext>& Context );

	/** Handles FAutomationWorkerTestDataRequest messages. */
	void HandleTestDataRequest(const FAutomationWorkerTestDataRequest& Message, const TSharedRef<IMessageContext>& Context);

	/** Handles FAutomationWorkerPerformanceDataRequest messages. */
	void HandlePerformanceDataRequest(const FAutomationWorkerPerformanceDataRequest& Message, const TSharedRef<IMessageContext>& Context);

	/** Handles FAutomationWorkerRequestNextNetworkCommand messages. */
	void HandleRequestNextNetworkCommandMessage( const FAutomationWorkerRequestNextNetworkCommand& Message, const TSharedRef<IMessageContext>& Context );

	/** Handles FAutomationWorkerRequestTestsReplyComplete messages. */
	void HandleRequestTestsReplyCompleteMessage(const FAutomationWorkerRequestTestsReplyComplete& Message, const TSharedRef<IMessageContext>& Context);

	/** Pings devices retired by a timeout, so one that starts answering again can be returned to service. */
	void ProbeRetiredDevices( const double DeltaSeconds );

	/** True while a pass still has clusters to distribute work to. */
	bool IsDistributingTests() const { return ClusterDistributionMask != 0; }

	/** Handles FAutomationWorkerRunTestsReply messages. */
	void HandleRunTestsReplyMessage( const FAutomationWorkerRunTestsReply& Message, const TSharedRef<IMessageContext>& Context );

	/** Handles FAutomationWorkerWorkerOffline messages. */
	void HandleWorkerOfflineMessage( const FAutomationWorkerWorkerOffline& Message, const TSharedRef<IMessageContext>& Context );

	/** Handles FAutomationWorkerTelemetryData messages. */
	void HandleReceivedTelemetryData(const FAutomationWorkerTelemetryData& Message, const TSharedRef<IMessageContext>& Context);

	/** Writes out this automation result to the log */
	void ReportAutomationResult(const TSharedPtr<IAutomationReport> InReport, int32 ClusterIndex, int32 PassIndex);
private:

	/** Session this controller is currently communicating with */
	FGuid ActiveSessionId;

	/** The automation test state */
	EAutomationControllerModuleState::Type AutomationTestState;

	/** Which grouping flags are enabled */
	uint32 DeviceGroupFlags = 0;

	/** How many test cases reported at least one error */
	int32 ReportsWithErrorsCount = 0;

	/** How many errors were reported across all tests */
	int32 ErrorTotal = 0;

	/** Whether to include developer content in the automation tests */
	bool bDeveloperDirectoryIncluded = false;

	/** Some tests have errors */
	bool bHasErrors = false;

	/** Some tests have warnings */
	bool bHasWarning = false;

	/** Some tests have logs */
	bool bHasLogs = false;

	/** Is this a local session */
	bool bIsLocalSession;

	/** Are tests results available */
	bool bTestResultsAvailable = false;

	/** Which sets of tests to consider */
	EAutomationTestFlags RequestedTestFlags = EAutomationTestFlags::None;

	/** Timer to keep track of the last time tests were updated */
	double CheckTestTimer;

	/** The time to wait between test updates in seconds */
	float CheckTestIntervalSeconds = 1.0f;
	
	/** The time to wait before considering a game instance as lost in seconds */
	float GameInstanceLostTimerSeconds = 300.0f;

	/** Consecutive pongs saying a worker is not running a request before its result is given up on. In pongs, not seconds, so a stalled
	    worker sending none is never accused */
	int32 LostResultPongCount = 10;

	/** Check intervals added to the lost-worker timeout for how long a worker should hold a reply this controller may still ask for. */
	static constexpr float ReplyHoldCheckIntervals = 4.0f;

	/** Workers that declared they answer a duplicate request from their own state, keyed by address; a request is re-sent only to one of them */
	TSet<FMessageAddress> WorkersAnsweringDuplicates;

	/** Workers that declared they report the request they are running, keyed by address so participants cannot vouch for each other. A
	    build that cannot report must not have its silence read as a dropped request */
	TSet<FMessageAddress> WorkersReportingDispatchId;

	/** Supplies FAutomationWorkerRunTests::DispatchId. Pre-incremented and skipping zero, so a real dispatch is never zero */
	uint32 NextDispatchId = 0;

	/** Numbers the pings sent, echoed in each pong, so a pong is known to answer a ping sent before or after a re-send */
	uint32 PingSequence = 0;

	/** The latest fence sent to each worker, repeated on every message to it; it only rises, and is removed only when the worker goes offline */
	TMap<FMessageAddress, uint32> WorkerFences;

	/** How often to ping retired devices to see whether they are answering again, in seconds */
	float RetiredDeviceProbeIntervalSeconds = 30.0f;

	/** Time since retired devices were last pinged */
	double TimeSinceRetiredDeviceProbe = 0;

	/** Whether tick is still executing tests for different clusters */
	uint32 ClusterDistributionMask;

	/** Available worker GUIDs */
	FAutomationDeviceClusterManager DeviceClusterManager;

	/** The iteration number of executing the tests.  Ensures restarting the tests won't allow stale results to try and commit */
	uint32 ExecutionCount = 0;

	/** Last time the update tests function was ticked */
	double LastTimeUpdateTicked = 0;

	/** Holds the messaging endpoint. */
	TSharedPtr<FMessageEndpoint> MessageEndpoint;

	/** Counter for number of workers we have received responses from for Refreshing the Test List */
	uint32 RefreshTestResponses = 0;

	/** Available stats/status for all tests. */
	FAutomationReportManager ReportManager;

	/** A data holder to keep track of how long tests have been running. */
	struct FTestRunningInfo
	{
		FTestRunningInfo( FMessageAddress InMessageAddress, FGuid InInstanceId, TSharedPtr<IAutomationReport> InReport, uint32 InDispatchId, int32 InClusterIndex):
			OwnerMessageAddress( InMessageAddress),
			OwnerInstanceId( InInstanceId ),
			LastPingTime( 0.f ),
			OwnerReport( InReport ),
			DispatchId( InDispatchId ),
			ClusterIndex( InClusterIndex ),
			bStartConfirmed( false ),
			NotRunningPongCount( 0 )
		{
		}
		/** The test runners message address */
		FMessageAddress OwnerMessageAddress;
		/** The test runner's instance ID */
		FGuid OwnerInstanceId;
		/** The time since we had a ping from the instance*/
		double LastPingTime;
		/** The report this request was sent for, which owns its results rather than whatever the device holds now */
		TSharedPtr<IAutomationReport> OwnerReport;
		/** Identifies this request, echoed by the worker so its reply and progress can be matched to it */
		uint32 DispatchId;
		/** The request as sent, so a re-send is the same request; its ExecutionCount says whether a reply would still be accepted */
		FAutomationWorkerRunTests SentRequest;
		/** The cluster dispatched to, so results land in the right place if the device has moved on by then */
		int32 ClusterIndex;
		/** True once a pong reported the worker running this request. Only affects how a failure is worded */
		bool bStartConfirmed;
		/** Consecutive pongs reporting the worker not running this request. A count, not a latched verdict, so it can be taken back */
		int32 NotRunningPongCount;
		/** True once the request was sent a second time. One re-send, then the verdict */
		bool bRequestResent = false;
		/** The last pong said the worker runs nothing. A re-send goes only to an idle worker, so it never lands on another request */
		bool bWorkerReportedIdle = false;
		/** A pong since the re-send reported the re-sent copy received; until one does, the re-send itself may be the lost copy */
		bool bResendReceived = false;
		/** Pongs since the re-send, or since the last pong that said the worker runs it: proof the worker answers */
		int32 PongsSinceResend = 0;
		/** Controller time since the same point, so a lost re-send gets at least the original's time before the verdict */
		double SecondsSinceResend = 0.0;
		/** PingSequence of the last ping sent before the request; a pong answering it or an earlier one says nothing about the request */
		uint32 DispatchPingSequence = 0;
		/** PingSequence of the last ping sent before the re-send; a pong answering it or an earlier one says nothing about the re-send */
		uint32 ResendPingSequence = 0;
		/** Highest PingSequence answered so far; a pong overtaken in transit by a later one is ignored, so counts follow ping order */
		uint32 LastPongPingSequence = 0;
	};

	/** A array of running tests. */
	TArray< FTestRunningInfo > TestRunningArray;

	/** Whether a tracked request gets its one re-send, before the verdict on it. */
	bool ShouldResend(const FTestRunningInfo& RunningInfo) const;

	/** Set of worker instance identifiers for started sessions. */
	TSet< FGuid > StartedTestSessionWorkerInstanceIdSet;

	/** The number of test passes to perform. */
	int32 NumTestPasses = 0;

	/** The current test pass we are on. */
	int32 CurrentTestPass = 0;

	/** Test runs (test x cluster x pass) that reached a final state in the current execution. */
	int32 NumTestRunsCompleted = 0;

	/** Test runs (test x cluster x pass) scheduled for the current execution. */
	int32 NumTestRunsTotal = 0;

	/** If we should send result to analytics */
	bool bSendAnalytics = false;

	/** If we should send keep the PIE open when test pass end */
	bool bKeepPIEOpen = false;

	/** If we should sort tests by failure type in json/html report */
	bool bSortTestsByFailure = false;

	/** If we should prune log events from test report on success */
	bool bPruneLogsOnSuccess = true;

	/** If the test requires any sort of reporting to be handled (delegate or writing to file) */
	bool bRequiresReportGeneration = false;

	/** The list of results generated by our test pass. */
	FAutomatedTestPassResults JsonTestPassResults;

	/** The screenshot manager. */
	IScreenShotManagerPtr ScreenshotManager;

	/**
	 * Holds the information required to perform a screen comparison asynchronously.
	 */
	struct FComparisonEntry
	{
		FMessageAddress Sender;
		FGuid InstanceId;
		/** The request the screenshot was taken for, as the device may be on another test by the time this resolves */
		uint32 DispatchId = 0;
		TFuture<FImageComparisonResult> PendingComparison;
	};

	/** Pending image comparisons */
	TQueue<TSharedPtr<FComparisonEntry>> ComparisonQueue;

	/** The report folder override path that may have been provided over the commandline, -ReportOutputPath="" */
	FString ReportExportPath;
	FString ReportURLPath;

	FString DeveloperReportUrl;

	bool bResumeRunTest;

	/** Append-only record of the running pass under ReportExportPath, from which index.json is rendered. */
	FAutomationPassJournal PassJournal;

	/** Seconds between snapshot renders during a pass (-ReportSnapshotIntervalSeconds=), where 0 renders only at start and end. */
	double SnapshotIntervalSeconds = 60.0;
	double LastSnapshotTime = 0.0;
	bool bSnapshotPending = false;
	/** The journal faulted this pass and index.json is rendered before every dispatch, rule 7 in AutomationPassJournal.h. */
	bool bJournalFaulted = false;
	/** The report path lies under the automation transient folder, which every worker's session reset deletes, so the pass keeps no journal. */
	bool bReportUnderTransientDir = false;
	/** The running pass continues a previous one, from its journal or from its snapshot alone. */
	bool bContinuesPreviousPass = false;
	/** The pass has rendered its first snapshot, due at the first dispatch once the devices are known and retried until it succeeds. */
	bool bFirstSnapshotRendered = false;

#if WITH_EDITOR && !UE_BUILD_SHIPPING && WITH_AUTOMATION_TESTS
	TSharedPtr<class FWaitForInteractiveFrameRate> InteractiveFrameRateCheck;
#endif

private:

	/** Holds a delegate that is invoked when the controller shuts down. */
	FOnAutomationControllerManagerShutdown ShutdownDelegate;

	/** Holds a delegate that is invoked when the controller has tests available. */
	FOnAutomationControllerManagerTestsAvailable TestsAvailableDelegate;

	/** Holds a delegate that is invoked when the controller's tests are being refreshed. */
	FOnAutomationControllerTestsRefreshed TestsRefreshedDelegate;

	/** Holds a delegate that is invoked when the controller's reset. */
	FOnAutomationControllerReset ControllerResetDelegate;	

	/** Holds a delegate that is invoked when the tests have completed. */
	FOnAutomationControllerTestsComplete TestsCompleteDelegate;
};
