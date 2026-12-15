// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IModelContextProtocolModule.h"
#include "ModelContextProtocol.h"
#include "ModelContextProtocolHttpTestClient.h"
#include "ModelContextProtocolLaunchState.h"
#include "ModelContextProtocolServer.h"
#include "ModelContextProtocolToolSearch.h"

#include "CoreGlobals.h"
#include "Dom/JsonObject.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "Misc/CommandLine.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/Parse.h"
#include "Misc/ScopeLock.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::ModelContextProtocol::Tests::ServerManualStart
{
	/** UE-TC-24856 checks the defaults literally: a manual start with no arguments serves on port 8000 at /mcp. */
	constexpr uint32 DefaultPort = 8000;
	const TCHAR* const DefaultUrlPath = TEXT("/mcp");
	const TCHAR* const DefaultUrl = TEXT("http://localhost:8000/mcp");

	const TCHAR* const StartServerCommand = TEXT("ModelContextProtocol.StartServer");

	/** Command-line switch for runs that launch with the bAutoStartServer=False override: the launch-state case then fails if Auto Start Server was still on. */
	const TCHAR* const ExpectAutoStartOffSwitch = TEXT("MCPTestExpectAutoStartOff");

	/** Logged by FModelContextProtocolServer::Start once every route is bound. */
	const TCHAR* const StartedLogLine = TEXT("Starting MCP server on port 8000 at URL path '/mcp'");

	/**
	 * Collects LogModelContextProtocol lines while attached to GLog.
	 * The automation framework only routes Error, Warning and Display lines to a test, so AddExpectedMessage
	 * never sees the Log-verbosity "Starting MCP server" line; this device reads it from GLog directly.
	 */
	class FLogCapture : public FOutputDevice
	{
	public:
		virtual void Serialize(const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category) override
		{
			if (Category == LogModelContextProtocol.GetCategoryName())
			{
				FScopeLock Lock(&Mutex);
				Lines.Emplace(Message);
			}
		}

		virtual bool CanBeUsedOnAnyThread() const override { return true; }
		virtual bool CanBeUsedOnMultipleThreads() const override { return true; }

		void Reset()
		{
			FScopeLock Lock(&Mutex);
			Lines.Reset();
		}

		/** Number of captured lines that contain Text (case sensitive). */
		int32 CountContaining(const TCHAR* Text)
		{
			FScopeLock Lock(&Mutex);
			int32 Count = 0;
			for (const FString& Line : Lines)
			{
				if (Line.Contains(Text, ESearchCase::CaseSensitive))
				{
					++Count;
				}
			}
			return Count;
		}

	private:
		FCriticalSection Mutex;
		TArray<FString> Lines;
	};

	/** Where the editor's server was before a case ran, so the case can put it back for the specs that run after it. */
	struct FServerSnapshot
	{
		bool bRunning = false;
		uint32 Port = 0;
		FString UrlPath;
	};
}

BEGIN_DEFINE_SPEC(FModelContextProtocolServerManualStartTests, "AIAssistant.ModelContextProtocol.Editor.ServerManualStart", EAutomationTestFlags::ProductFilter | EAutomationTestFlags_ApplicationContextMask)
	/** The client of the running case (the shared MCP test client from UE-415073), kept so LatentAfterEach can close it and delete its session. Callbacks use the client their case created instead. */
	TSharedPtr<UE::ModelContextProtocol::Tests::FHttpTestClient> Client;
	UE::ModelContextProtocol::Tests::ServerManualStart::FServerSnapshot Snapshot;
	TSharedPtr<UE::ModelContextProtocol::Tests::ServerManualStart::FLogCapture> LogCapture;
	bool bCapturingLog = false;

	void StartLogCapture()
	{
		if (!LogCapture.IsValid())
		{
			LogCapture = MakeShared<UE::ModelContextProtocol::Tests::ServerManualStart::FLogCapture>();
		}
		LogCapture->Reset();
		GLog->AddOutputDevice(LogCapture.Get());
		bCapturingLog = true;
	}

	/** Detaches the capture device. Must run before RestoreEditorServer so its restart is not counted. */
	void StopLogCapture()
	{
		if (bCapturingLog)
		{
			bCapturingLog = false;
			GLog->RemoveOutputDevice(LogCapture.Get());
		}
	}

	static FModelContextProtocolServer* GetEditorServer()
	{
		IModelContextProtocolModule* Module = IModelContextProtocolModule::Get();
		return Module ? Module->GetServer() : nullptr;
	}

	static bool IsEditorServerRunning()
	{
		const FModelContextProtocolServer* Server = GetEditorServer();
		return Server && Server->IsRunning();
	}

	/** Records the editor's server state, then stops it so the case starts from "no MCP listener", the state Auto Start Server off gives at launch. */
	void SnapshotAndStopEditorServer()
	{
		using namespace UE::ModelContextProtocol::Tests::ServerManualStart;

		Snapshot = FServerSnapshot();
		if (FModelContextProtocolServer* Server = GetEditorServer(); Server && Server->IsRunning())
		{
			Snapshot.bRunning = true;
			Snapshot.Port = Server->GetPort();
			Snapshot.UrlPath = Server->GetUrlPath();
		}
		if (IModelContextProtocolModule* Module = IModelContextProtocolModule::Get())
		{
			Module->StopServer();
		}
	}

	/** Puts the editor's server back where SnapshotAndStopEditorServer found it. The ServerAutoStart client cases need it running. */
	void RestoreEditorServer()
	{
		IModelContextProtocolModule* Module = IModelContextProtocolModule::Get();
		if (!Module)
		{
			return;
		}
		if (!Snapshot.bRunning)
		{
			Module->StopServer();
			return;
		}
		const FModelContextProtocolServer* Server = Module->GetServer();
		const bool bAlreadyThere = Server && Server->IsRunning() && Server->GetPort() == Snapshot.Port
			&& Server->GetUrlPath().Equals(Snapshot.UrlPath, ESearchCase::CaseSensitive);
		if (!bAlreadyThere)
		{
			// Stop first so Start does not log the "retains routes" warning while it replaces the listener.
			Module->StopServer();
			Module->StartServer(Snapshot.Port, Snapshot.UrlPath);
		}
	}

	/** Creates the case's client for http://localhost:8000/mcp and stops the editor's server. */
	void BeginCase()
	{
		Client = MakeShared<UE::ModelContextProtocol::Tests::FHttpTestClient>(UE::ModelContextProtocol::Tests::ServerManualStart::DefaultUrl);
		SnapshotAndStopEditorServer();
	}

	/**
	 * Restores the editor's server, then closes the case's client and deletes the session it opened (if any).
	 * The restore runs synchronously first, so it happens even if the DELETE outlives the LatentAfterEach timeout,
	 * and a late DELETE callback cannot restore against the next case's snapshot.
	 */
	void EndCase(const FDoneDelegate& Done)
	{
		RestoreEditorServer();

		if (!Client.IsValid())
		{
			Done.Execute();
			return;
		}
		// Close first so an answer still in flight for this case (e.g. after a latent timeout) is dropped, then delete the session.
		const TSharedRef<UE::ModelContextProtocol::Tests::FHttpTestClient> CaseClient = Client.ToSharedRef();
		Client.Reset();
		CaseClient->Close();
		if (!IsEditorServerRunning())
		{
			// Nothing is listening, so there is no session to delete.
			Done.Execute();
			return;
		}
		// Calls back straight away when the case opened no session. If the restore replaced the listener, the session is already gone and the DELETE is harmless.
		CaseClient->DeleteSession([CaseClient, Done]() // CaseClient keeps the client alive until the DELETE answers.
		{
			Done.Execute();
		});
	}

	/** Runs initialize and notifications/initialized on CaseClient the way an MCP client does, then calls Next. Done is executed on failure. */
	void InitializeSession(const TSharedRef<UE::ModelContextProtocol::Tests::FHttpTestClient>& CaseClient, const FDoneDelegate& Done, TFunction<void()> Next)
	{
		using namespace UE::ModelContextProtocol::Tests;

		CaseClient->Initialize(UE::ModelContextProtocol::ProtocolVersion, [this, CaseClient, Done, Next = MoveTemp(Next)](const FHttpTestResponse& InitializeResponse)
		{
			if (InitializeResponse.Code != 200 || !InitializeResponse.GetResult().IsValid())
			{
				AddError(FString::Printf(TEXT("initialize: expected HTTP 200 with a JSON-RPC result from the MCP server at %s, got %s"), *CaseClient->GetUrl(), *InitializeResponse.Describe()));
				Done.Execute();
				return;
			}
			CaseClient->SendInitializedNotification([this, Done, Next](const FHttpTestResponse& NotificationResponse)
			{
				// Streamable HTTP answers an accepted notification with 202 Accepted and no body.
				if (NotificationResponse.Code != 202)
				{
					AddError(FString::Printf(TEXT("notifications/initialized: expected HTTP 202, got %s"), *NotificationResponse.Describe()));
					Done.Execute();
					return;
				}
				Next();
			});
		});
	}
END_DEFINE_SPEC(FModelContextProtocolServerManualStartTests)

void FModelContextProtocolServerManualStartTests::Define()
{
	using namespace UE::ModelContextProtocol::Tests;

	Describe("before the manual start", [this]()
	{
		BeforeEach([this]()
		{
			BeginCase();
		});

		LatentAfterEach([this](const FDoneDelegate& Done)
		{
			EndCase(Done);
		});

		It("should have no MCP server running when the editor launched with Auto Start Server off", [this]()
		{
			const FLaunchState& State = GetLaunchState();
			if (!State.bRecorded)
			{
				AddError(TEXT("The editor launch state was not recorded: ModelContextProtocolEditorTests loaded after engine initialization, so this check needs a fresh editor launch."));
				return;
			}
			if (State.bAutoStartRequested)
			{
				// A run that sets the Auto Start off override also passes ExpectAutoStartOffSwitch, so an override that did not apply fails here instead of passing with the info below.
				if (FParse::Param(FCommandLine::Get(), ServerManualStart::ExpectAutoStartOffSwitch))
				{
					AddError(FString::Printf(TEXT("-%s is set but the editor launched with Auto Start Server on: the bAutoStartServer=False override did not apply."), ServerManualStart::ExpectAutoStartOffSwitch));
					return;
				}
				// The AIAssistant EngineTest group launches with Auto Start Server on, so this case is not tagged [MustPass] in Tags.ini.
				// Its real check needs a launch with -ini:EditorPerProjectUserSettings:[/Script/ModelContextProtocol.ModelContextProtocolSettings]:bAutoStartServer=False -MCPTestExpectAutoStartOff.
				AddInfo(TEXT("This editor launched with Auto Start Server on; the launch check applies only to a launch with bAutoStartServer=False. The stopped-server case covers the no-listener state."));
				return;
			}
			TestFalse(FString::Printf(TEXT("MCP server listening at launch with Auto Start Server off (port %u, URL path '%s')"), State.Port, *State.UrlPath), State.bServerRunning);
		});

		LatentIt("should not serve MCP at http://localhost:8000/mcp", [this](const FDoneDelegate& Done)
		{
			if (!Client.IsValid())
			{
				AddError(TEXT("The case's MCP test client was not created."));
				Done.Execute();
				return;
			}
			const TSharedRef<FHttpTestClient> CaseClient = Client.ToSharedRef();
			CaseClient->Initialize(UE::ModelContextProtocol::ProtocolVersion, [this, CaseClient, Done](const FHttpTestResponse& StoppedResponse)
			{
				// With the server stopped, either nothing listens on the port or the shared HTTP listener has no MCP route (404).
				TestFalse(FString::Printf(TEXT("initialize succeeded at %s with no MCP server running (%s)"), *CaseClient->GetUrl(), *StoppedResponse.Describe()), StoppedResponse.GetResult().IsValid());
				TestTrue(FString::Printf(TEXT("%s gave no connection or HTTP 404 with the MCP server stopped (%s)"), *CaseClient->GetUrl(), *StoppedResponse.Describe()),
					!StoppedResponse.bConnected || StoppedResponse.Code == 404);

				// Positive control: the same client and URL must reach a server once one is started there, so the pass above means
				// the server was stopped, not that localhost:8000 was unreachable. EndCase deletes the session and restores the editor's server.
				IModelContextProtocolModule* Module = IModelContextProtocolModule::Get();
				if (!Module)
				{
					AddError(TEXT("The ModelContextProtocol module is not loaded."));
					Done.Execute();
					return;
				}
				Module->StartServer(ServerManualStart::DefaultPort, ServerManualStart::DefaultUrlPath);
				CaseClient->Initialize(UE::ModelContextProtocol::ProtocolVersion, [this, CaseClient, Done](const FHttpTestResponse& RunningResponse)
				{
					TestTrue(FString::Printf(TEXT("Positive control: initialize at %s answers once a server runs on port 8000 at /mcp (%s)"), *CaseClient->GetUrl(), *RunningResponse.Describe()),
						RunningResponse.Code == 200 && RunningResponse.GetResult().IsValid());
					Done.Execute();
				});
			});
		});
	});

	Describe("after ModelContextProtocol.StartServer", [this]()
	{
		BeforeEach([this]()
		{
			BeginCase();

			// Attached before the command runs so the line it logs is captured.
			StartLogCapture();

			IConsoleManager::Get().ProcessUserConsoleInput(ServerManualStart::StartServerCommand, *GLog, nullptr);
		});

		LatentAfterEach([this](const FDoneDelegate& Done)
		{
			StopLogCapture();
			EndCase(Done);
		});

		It("should start the server on the default port 8000 at the default URL path /mcp", [this]()
		{
			const FModelContextProtocolServer* Server = GetEditorServer();
			// Test the pointer directly (not through TestTrue) so static analysis can see Server is not null below (C6011).
			if (!Server || !Server->IsRunning())
			{
				AddError(TEXT("Editor MCP server not running after ModelContextProtocol.StartServer"));
				return;
			}
			TestEqual(TEXT("Port after the manual start"), Server->GetPort(), ServerManualStart::DefaultPort);
			TestTrue(FString::Printf(TEXT("URL path after the manual start '%s' is '%s' (case sensitive)"), *Server->GetUrlPath(), ServerManualStart::DefaultUrlPath),
				Server->GetUrlPath().Equals(ServerManualStart::DefaultUrlPath, ESearchCase::CaseSensitive));
		});

		It("should log in LogModelContextProtocol that the server started on port 8000 at /mcp", [this]()
		{
			TestTrue(TEXT("Editor MCP server running after ModelContextProtocol.StartServer"), IsEditorServerRunning());

			// Lines logged off the game thread are buffered until flushed.
			GLog->FlushThreadedLogs();
			TestEqual(FString::Printf(TEXT("LogModelContextProtocol lines containing \"%s\""), ServerManualStart::StartedLogLine),
				LogCapture.IsValid() ? LogCapture->CountContaining(ServerManualStart::StartedLogLine) : 0, 1);
		});

		LatentIt("should list exactly the 4 tool search meta-tools in tools/list at http://localhost:8000/mcp", [this](const FDoneDelegate& Done)
		{
			if (!TestTrue(TEXT("Editor MCP server running after ModelContextProtocol.StartServer"), IsEditorServerRunning()))
			{
				Done.Execute();
				return;
			}
			if (!Client.IsValid())
			{
				AddError(TEXT("The case's MCP test client was not created."));
				Done.Execute();
				return;
			}
			const TSharedRef<FHttpTestClient> CaseClient = Client.ToSharedRef();
			InitializeSession(CaseClient, Done, [this, CaseClient, Done]()
			{
				CaseClient->SendRequest(TEXT("tools/list"), nullptr, [this, Done](const FHttpTestResponse& Response)
				{
					if (const TSharedPtr<FJsonObject> Result = Response.GetResult())
					{
						// "Exactly 4" is only meaningful when the whole list came back. Pagination is off by default (ModelContextProtocol.PaginationPageSize = 0).
						TestFalse(TEXT("tools/list returned the whole list on one page (no nextCursor)"), Result->HasField(TEXT("nextCursor")));
						const TArray<FString> Names = FHttpTestClient::GetToolNames(*Result);
						// With tool search off the server lists every toolset tool (thousands), so the message names only the first few.
						constexpr int32 MaxNamesInMessage = 10;
						FString Listed = FString::Join(TArrayView<const FString>(Names).Left(MaxNamesInMessage), TEXT(", "));
						if (Names.Num() > MaxNamesInMessage)
						{
							Listed += FString::Printf(TEXT(", ... %d more"), Names.Num() - MaxNamesInMessage);
						}
						TestEqual(FString::Printf(TEXT("Number of tools in tools/list (%s)"), *Listed), Names.Num(), 4);
						TestTrue(TEXT("tools/list has list_toolsets"), FHttpTestClient::ContainsCaseSensitive(Names, UE::ModelContextProtocol::ListToolsetsName));
						TestTrue(TEXT("tools/list has describe_toolsets"), FHttpTestClient::ContainsCaseSensitive(Names, UE::ModelContextProtocol::DescribeToolsetsName));
						TestTrue(TEXT("tools/list has describe_tools"), FHttpTestClient::ContainsCaseSensitive(Names, UE::ModelContextProtocol::DescribeToolsName));
						TestTrue(TEXT("tools/list has call_tool"), FHttpTestClient::ContainsCaseSensitive(Names, UE::ModelContextProtocol::CallToolName));
					}
					else
					{
						AddError(FString::Printf(TEXT("tools/list: no JSON-RPC result (%s)"), *Response.Describe()));
					}
					Done.Execute();
				});
			});
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
