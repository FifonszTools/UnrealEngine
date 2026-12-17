// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "IModelContextProtocolModule.h"
#include "ModelContextProtocolToolResults.h"
#include "ModelContextProtocolToolSearch.h"
#include "Mocks/MockModelContextProtocolTool.h"
#include "ModelContextProtocolToolsetRegistryAdapter.h"
#include "ModelContextProtocolServer.h"
#include "ModelContextProtocolServerAccessor.h"
#include "ModelContextProtocolSettings.h"
#include "ModelContextProtocolUtils.h"

#include "AnalyticsEventAttribute.h"
#include "Async/TaskGraphInterfaces.h"
#include "Containers/Set.h"
#include "Containers/StringConv.h"
#include "Containers/UnrealString.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "HttpServerRequest.h"
#include "HAL/IConsoleManager.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "JsonObjectConverter.h"
#include "JsonSchema/JsonSchemaGenerator.h"
#include "JsonUtils/JsonPointer.h"
#include "Misc/AutomationTest.h"
#include "Misc/Base64.h"
#include "Misc/ScopeExit.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Misc/StringOutputDevice.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Logging/LogSuppressionInterface.h"
#include "ModelContextProtocol.h"
#include "Modules/ModuleManager.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "ToolsetRegistry/Tests/ScopedToolCallCapture.h"
#include "ToolsetRegistry/Toolset.h"
#include "ToolsetRegistry/ToolsetImage.h"
#include "ToolsetRegistry/ToolsetRegistry.h"
#include "ToolsetRegistry/ToolsetRegistryAnalytics.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::ModelContextProtocol::Tests
{
	constexpr const TCHAR* OutputContractImageData = TEXT("iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mP8/x8AAwMCAO+ip1sAAAAASUVORK5CYII=");

	class FOutputContractTestToolset : public UE::ToolsetRegistry::FToolset
	{
	public:
		FString Name = TEXT("McpOutputContractTest");
		bool bBareToolName = false;
		bool bAllowCaseDistinctNames = true;
		bool bValid = true;
		TSharedPtr<FJsonObject> OutputSchema;
		TSharedPtr<FJsonObject> InputSchema;
		TArray<TSharedPtr<FJsonValue>> AdditionalTools;
		FString JsonResult;
		FString ReceivedToolName;
		FString ReceivedArguments;
		int32 InvocationCount = 0;
		mutable int32 SchemaReadCount = 0;
		TOptional<UE::ToolsetRegistry::FToolsetJsonSchema> CatalogOverride;
		TArray<FString> SchemaLessNames;

		virtual FString GetToolsetName() const override { return Name; }
		virtual FString GetToolsetVersion() const override { return TEXT("1.0"); }
		virtual FString GetToolsetDescription() const override { return TEXT("Returns the configured test result."); }
		virtual bool AllowsCaseDistinctToolNames() const override { return bAllowCaseDistinctNames; }
		virtual bool IsValid() const override { return bValid; }
		virtual TArray<FString> ListToolNames() const override
		{
			TArray<FString> Names = FToolset::ListToolNames();
			Names.Append(SchemaLessNames);
			return Names;
		}
		virtual bool HasRegisteredToolName(const FString& FullToolName) const override
		{
			return FToolset::HasRegisteredToolName(FullToolName) || (!bAllowCaseDistinctNames && SchemaLessNames.ContainsByPredicate([&FullToolName](const FString& Name) { return Name.Len() == FullToolName.Len() && Name.Equals(FullToolName, ESearchCase::IgnoreCase); }));
		}

	protected:
		virtual TFuture<TValueOrError<FString, FString>> ExecuteToolInternal(const FString& ToolName, const FString& JsonInput, UE::ToolsetRegistry::FToolCallContext Context) override
		{
			++InvocationCount;
			ReceivedToolName = ToolName;
			ReceivedArguments = JsonInput;
			return MakeFulfilledPromise<TValueOrError<FString, FString>>(MakeValue(FString(JsonResult))).GetFuture();
		}

		virtual UE::ToolsetRegistry::FToolsetJsonSchema GetJsonSchemaInternal() const override
		{
			++SchemaReadCount;
			if (CatalogOverride.IsSet())
			{
				return CatalogOverride.GetValue();
			}
			const TSharedRef<FJsonObject> Tool = MakeShared<FJsonObject>();
			Tool->SetStringField(TEXT("name"), bBareToolName ? TEXT("Result") : GetToolsetName() + TEXT(".Result"));
			Tool->SetStringField(TEXT("description"), GetToolsetDescription());
			const TSharedRef<FJsonObject> Annotations = MakeShared<FJsonObject>();
			Annotations->SetStringField(TEXT("accessMode"), TEXT("read"));
			Tool->SetObjectField(TEXT("annotations"), Annotations);
			const TSharedRef<FJsonObject> DefaultInputSchema = MakeShared<FJsonObject>();
			DefaultInputSchema->SetStringField(TEXT("type"), TEXT("object"));
			Tool->SetObjectField(TEXT("inputSchema"), InputSchema.IsValid() ? InputSchema : DefaultInputSchema);
			if (OutputSchema.IsValid())
			{
				Tool->SetObjectField(TEXT("outputSchema"), OutputSchema);
			}
			const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
			Schema->SetStringField(TEXT("name"), GetToolsetName());
			TArray<TSharedPtr<FJsonValue>> Tools = {MakeShared<FJsonValueObject>(Tool)};
			Tools.Append(AdditionalTools);
			Schema->SetArrayField(TEXT("tools"), MoveTemp(Tools));
			return UE::ToolsetRegistry::FToolsetJsonSchema(Schema);
		}
	};

	class FRebuildBurstTestToolset : public UE::ToolsetRegistry::FToolset
	{
	public:
		/** OnSchemaGenerated runs each time the schema is generated, which an MCP tool list rebuild does once per offered toolset. */
		explicit FRebuildBurstTestToolset(FString InToolsetName, TFunction<void()> InOnSchemaGenerated = {})
			: ToolsetName(MoveTemp(InToolsetName))
			, OnSchemaGenerated(MoveTemp(InOnSchemaGenerated))
		{
		}

		virtual FString GetToolsetName() const override { return ToolsetName; }
		virtual FString GetToolsetVersion() const override { return TEXT("1.0"); }
		virtual FString GetToolsetDescription() const override { return TEXT("Placeholder toolset for registration bursts."); }
		virtual bool IsValid() const override { return bValid; }

		void SetValid(bool bInValid) { bValid = bInValid; }

	protected:
		virtual TFuture<TValueOrError<FString, FString>> ExecuteToolInternal(const FString& ToolName, const FString& JsonInput, UE::ToolsetRegistry::FToolCallContext Context) override
		{
			return MakeFulfilledPromise<TValueOrError<FString, FString>>(MakeValue(FString(TEXT("{}")))).GetFuture();
		}

		virtual UE::ToolsetRegistry::FToolsetJsonSchema GetJsonSchemaInternal() const override
		{
			if (OnSchemaGenerated)
			{
				OnSchemaGenerated();
			}
			const TSharedRef<FJsonObject> InputSchema = MakeShared<FJsonObject>();
			InputSchema->SetStringField(TEXT("type"), TEXT("object"));
			const TSharedRef<FJsonObject> Tool = MakeShared<FJsonObject>();
			Tool->SetStringField(TEXT("name"), ToolsetName + TEXT(".Ping"));
			Tool->SetObjectField(TEXT("inputSchema"), InputSchema);
			const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
			Schema->SetStringField(TEXT("name"), ToolsetName);
			Schema->SetArrayField(TEXT("tools"), {MakeShared<FJsonValueObject>(Tool)});
			return UE::ToolsetRegistry::FToolsetJsonSchema(Schema);
		}

	private:
		FString ToolsetName;
		TFunction<void()> OnSchemaGenerated;
		bool bValid = true;
	};

	TSharedPtr<FJsonObject> ParseObject(const FString& JsonString)
	{
		TSharedPtr<FJsonObject> Object;
		TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonString);
		FJsonSerializer::Deserialize(Reader, Object);
		return Object;
	}

	TArray<FString> ReadDescriptionNames(const FString& JsonString, const FString& FieldName)
	{
		TArray<FString> Names;
		if (!ParseObject(JsonString).IsValid()) { return Names; }
		const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(JsonString);
		EJsonNotation Notation;
		int32 Depth = 0;
		bool bReadNames = false;
		while (Reader->ReadNext(Notation))
		{
			if (bReadNames && Depth == 2 && (Notation == EJsonNotation::ObjectStart || Notation == EJsonNotation::String))
			{
				Names.Add(Reader->GetIdentifier());
			}
			if (Notation == EJsonNotation::ObjectStart || Notation == EJsonNotation::ArrayStart)
			{
				if (Depth == 1) { bReadNames = Reader->GetIdentifier().Equals(FieldName, ESearchCase::CaseSensitive); }
				++Depth;
			}
			else if (Notation == EJsonNotation::ObjectEnd || Notation == EJsonNotation::ArrayEnd)
			{
				--Depth;
				if (Depth == 1) { bReadNames = false; }
			}
		}
		return Names;
	}

	FString SerializeValue(const TSharedPtr<FJsonValue>& Value)
	{
		FString Out;
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
		FJsonSerializer::Serialize(Value.ToSharedRef(), TEXT(""), Writer);
		return Out;
	}

	TSharedRef<FJsonObject> MakeStringSchema()
	{
		TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
		Schema->SetStringField(TEXT("type"), TEXT("string"));
		return Schema;
	}

	TSharedRef<FJsonObject> MakeMediaStructSchema(const TCHAR* Title)
	{
		TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
		Schema->SetStringField(TEXT("type"), TEXT("object"));
		Schema->SetStringField(TEXT("title"), Title);
		TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
		Properties->SetObjectField(TEXT("MimeType"), MakeStringSchema());
		Properties->SetObjectField(TEXT("Data"), MakeStringSchema());
		Schema->SetObjectField(TEXT("properties"), Properties);
		return Schema;
	}

	TSharedRef<FJsonObject> MakeReturnValueOutputSchema(const TSharedRef<FJsonObject>& ReturnValueSchema)
	{
		TSharedRef<FJsonObject> OutputSchema = MakeShared<FJsonObject>();
		OutputSchema->SetStringField(TEXT("type"), TEXT("object"));
		TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
		Properties->SetObjectField(TEXT("returnValue"), ReturnValueSchema);
		OutputSchema->SetObjectField(TEXT("properties"), Properties);
		return OutputSchema;
	}

	TSharedRef<FJsonObject> MakeMediaJson(const FString& MimeType, const FString& Data)
	{
		TSharedRef<FJsonObject> Object = MakeShared<FJsonObject>();
		Object->SetStringField(TEXT("mimeType"), MimeType);
		Object->SetStringField(TEXT("data"), Data);
		return Object;
	}

	FString SerializeReturnValueObject(const TSharedRef<FJsonObject>& InnerValue)
	{
		TSharedRef<FJsonObject> Wrapper = MakeShared<FJsonObject>();
		Wrapper->SetObjectField(TEXT("returnValue"), InnerValue);
		FString Out;
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
		FJsonSerializer::Serialize(Wrapper, Writer);
		return Out;
	}

	FString SerializeReturnValue(const TSharedRef<FJsonValue>& InnerValue)
	{
		TSharedRef<FJsonObject> Wrapper = MakeShared<FJsonObject>();
		Wrapper->SetField(TEXT("returnValue"), InnerValue);
		FString Out;
		TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Out);
		FJsonSerializer::Serialize(Wrapper, Writer);
		return Out;
	}

	// Resolves a JSON Pointer (RFC 6901) against the parsed envelope. UE's `FJsonPointer` uses the URI-fragment form (`#/foo/bar`) -- normalize a leading `/` to that.
	TSharedPtr<FJsonValue> ResolvePointer(const TSharedPtr<FJsonObject>& Result, FStringView Path)
	{
		FString Normalized = Path.StartsWith(TEXT('/')) ? FString(TEXT("#")) + FString(Path) : FString(Path);
		TSharedPtr<FJsonValue> Out;
		UE::Json::FJsonPointer(Normalized).TryGet(Result, Out);
		return Out;
	}

	TArray<TSharedPtr<FJsonObject>> ContentBlocksOfType(const TSharedPtr<FJsonObject>& Result, FStringView BlockType)
	{
		TArray<TSharedPtr<FJsonObject>> Out;
		const TArray<TSharedPtr<FJsonValue>>* Content = nullptr;
		if (!Result.IsValid() || !Result->TryGetArrayField(TEXT("content"), Content) || !Content)
		{
			return Out;
		}
		for (const TSharedPtr<FJsonValue>& Value : *Content)
		{
			const TSharedPtr<FJsonObject>* Block = nullptr;
			if (!Value.IsValid() || !Value->TryGetObject(Block) || !Block || !Block->IsValid())
			{
				continue;
			}
			FString Type;
			(*Block)->TryGetStringField(TEXT("type"), Type);
			if (Type == BlockType)
			{
				Out.Add(*Block);
			}
		}
		return Out;
	}

	FString GetImageSlotUri(const TSharedPtr<FJsonValue>& Slot)
	{
		const TSharedPtr<FJsonObject>* Image = nullptr;
		FString Uri;
		if (Slot.IsValid() && Slot->TryGetObject(Image) && Image && Image->IsValid() && !(*Image)->HasField(TEXT("data")))
		{
			(*Image)->TryGetStringField(TEXT("uri"), Uri);
		}
		return Uri;
	}

	/** Returns ToolsetName's schema from a describe_toolsets answer, or null when the answer does not describe it. */
	TSharedPtr<FJsonObject> DescribedToolsetOf(const TSharedPtr<FJsonObject>& Answer, const FString& ToolsetName)
	{
		const TSharedPtr<FJsonObject>* Toolsets = nullptr;
		const TSharedPtr<FJsonObject>* Schema = nullptr;
		return Answer.IsValid() && Answer->TryGetObjectField(TEXT("toolsets"), Toolsets) && (*Toolsets)->TryGetObjectField(ToolsetName, Schema) ? *Schema : TSharedPtr<FJsonObject>();
	}

	static UE::ToolsetRegistry::Analytics::FRecordEvent RecordToolsetCalls(FAutomationTestBase& Test, TArray<TArray<FAnalyticsEventAttribute>>& RecordedCalls)
	{
		return [&Test, &RecordedCalls](const FString& EventName, const TArray<FAnalyticsEventAttribute>& Attributes)
		{
			Test.TestEqual(TEXT("event name"), EventName, TEXT("ToolsetRegistry.ToolCall"));
			RecordedCalls.Add(Attributes);
		};
	}
}

BEGIN_DEFINE_SPEC(FModelContextProtocolToolsetRegistryAdapterTests, "AIAssistant.ModelContextProtocol.ToolsetRegistryAdapter", EAutomationTestFlags::ProductFilter | EAutomationTestFlags_ApplicationContextMask)

	// Posts one JSON-RPC request, with ExtraHeaders among its headers, and returns the result object of the response.
	TSharedPtr<FJsonObject> SendRequest(FModelContextProtocolServer& Server, const FString& SessionId, const FString& Method, const TSharedRef<FJsonObject>& Parameters, UE::ModelContextProtocol::EProtocolVersion Version = UE::ModelContextProtocol::EProtocolVersion::Version2025_11_25, FString* OutSessionId = nullptr, bool bExpectProtocolError = false, const TMap<FString, TArray<FString>>& ExtraHeaders = {});

	FModelContextProtocolToolResult Transform(const FString& JsonString, const TSharedPtr<FJsonObject>& OutputSchema, const FString& ToolName = TEXT("T"), TOptional<UE::ModelContextProtocol::EProtocolVersion> Version = UE::ModelContextProtocol::EProtocolVersion::Version2025_11_25)
	{
		return UE::ModelContextProtocol::Private::MakeMcpResultFromToolsetJson(JsonString, ToolName, OutputSchema, Version);
	}

END_DEFINE_SPEC(FModelContextProtocolToolsetRegistryAdapterTests)

TSharedPtr<FJsonObject> FModelContextProtocolToolsetRegistryAdapterTests::SendRequest(FModelContextProtocolServer& Server, const FString& SessionId, const FString& Method, const TSharedRef<FJsonObject>& Parameters, UE::ModelContextProtocol::EProtocolVersion Version, FString* OutSessionId, bool bExpectProtocolError, const TMap<FString, TArray<FString>>& ExtraHeaders)
{
	const TSharedRef<FJsonObject> Envelope = MakeShared<FJsonObject>();
	Envelope->SetStringField(TEXT("jsonrpc"), TEXT("2.0"));
	Envelope->SetStringField(TEXT("id"), TEXT("output-contract"));
	Envelope->SetStringField(TEXT("method"), Method);
	const bool bRequestMetadata = Version == UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28;
	if (bRequestMetadata)
	{
		const TSharedRef<FJsonObject> RequestParameters = MakeShared<FJsonObject>();
		RequestParameters->Values = Parameters->Values;
		const TSharedRef<FJsonObject> Metadata = MakeShared<FJsonObject>();
		const TSharedPtr<FJsonObject>* SuppliedMetadata = nullptr;
		if (Parameters->TryGetObjectField(TEXT("_meta"), SuppliedMetadata) && SuppliedMetadata->IsValid())
		{
			Metadata->Values = (*SuppliedMetadata)->Values;
		}
		Metadata->SetStringField(TEXT("io.modelcontextprotocol/protocolVersion"), UE::ModelContextProtocol::ToString(Version));
		if (!Metadata->HasField(TEXT("io.modelcontextprotocol/clientCapabilities")))
		{
			Metadata->SetObjectField(TEXT("io.modelcontextprotocol/clientCapabilities"), MakeShared<FJsonObject>());
		}
		RequestParameters->SetObjectField(TEXT("_meta"), Metadata);
		Envelope->SetObjectField(TEXT("params"), RequestParameters);
	}
	else
	{
		Envelope->SetObjectField(TEXT("params"), Parameters);
	}
	const FString Body = UE::ModelContextProtocol::Tests::SerializeValue(MakeShared<FJsonValueObject>(Envelope));
	const FTCHARToUTF8 EncodedBody(*Body);
	FHttpServerRequest Request;
	Request.Verb = EHttpServerRequestVerbs::VERB_POST;
	Request.Headers = ExtraHeaders;
	Request.Body.Append(reinterpret_cast<const uint8*>(EncodedBody.Get()), EncodedBody.Length());
	if (bRequestMetadata)
	{
		Request.Headers.Add(TEXT("Mcp-Method"), {Method});
		FString Name;
		if (Parameters->TryGetStringField(TEXT("name"), Name)) { Request.Headers.Add(TEXT("Mcp-Name"), {Name}); }
	}
	else if (!SessionId.IsEmpty())
	{
		Request.Headers.Add(TEXT("Mcp-Session-Id"), {SessionId});
	}
	Request.Headers.Add(TEXT("Mcp-Protocol-Version"), {UE::ModelContextProtocol::ToString(Version)});
	struct FResponseCapture
	{
		TUniquePtr<FHttpServerResponse> Response;
		int32 Count = 0;
	};
	const TSharedRef<FResponseCapture> Capture = MakeShared<FResponseCapture>();
	const FHttpResultCallback OnComplete = [Capture](TUniquePtr<FHttpServerResponse>&& Result)
	{
		++Capture->Count;
		Capture->Response = MoveTemp(Result);
	};
	TestTrue(TEXT("POST request is handled"), UE::ModelContextProtocol::FServerAccessor::ProcessPostRequest(Server, Request, OnComplete));
	TestEqual(TEXT("synchronous request produces one response"), Capture->Count, 1);
	TUniquePtr<FHttpServerResponse>& Response = Capture->Response;
	if (!TestTrue(TEXT("POST response exists"), Response.IsValid()))
	{
		return nullptr;
	}
	TestEqual(TEXT("POST status matches the expected result"), Response->Code, bExpectProtocolError ? EHttpServerResponseCodes::BadRequest : EHttpServerResponseCodes::Ok);
	if (OutSessionId)
	{
		const TArray<FString>* Sessions = Response->Headers.Find(TEXT("Mcp-Session-Id"));
		if (!Sessions || Sessions->Num() != 1)
		{
			AddError(TEXT("initialization returns one session ID"));
			return nullptr;
		}
		*OutSessionId = (*Sessions)[0];
	}
	if (!TestFalse(TEXT("POST response has a JSON body"), Response->Body.IsEmpty()))
	{
		return nullptr;
	}
	const FString ResponseBody(FUTF8ToTCHAR(reinterpret_cast<const ANSICHAR*>(Response->Body.GetData()), Response->Body.Num()));
	const TSharedPtr<FJsonObject> ResponseEnvelope = UE::ModelContextProtocol::Tests::ParseObject(ResponseBody);
	if (!TestTrue(TEXT("POST response is JSON"), ResponseEnvelope.IsValid()))
	{
		return nullptr;
	}
	TestEqual(TEXT("POST response preserves the request identifier"), ResponseEnvelope->GetStringField(TEXT("id")), TEXT("output-contract"));
	if (bExpectProtocolError)
	{
		TestFalse(TEXT("Rejected request has no result"), ResponseEnvelope->HasField(TEXT("result")));
		const TSharedPtr<FJsonObject>* Error = nullptr;
		if (!TestTrue(TEXT("Rejected request has a protocol error"), ResponseEnvelope->TryGetObjectField(TEXT("error"), Error))) { return nullptr; }
		TestEqual(TEXT("Unknown tool returns invalid params"), (*Error)->GetIntegerField(TEXT("code")), -32602);
		TestTrue(TEXT("Error identifies the unknown tool"), (*Error)->GetStringField(TEXT("message")).Contains(TEXT("Unknown tool:")));
		return *Error;
	}
	const TSharedPtr<FJsonObject>* Result = nullptr;
	if (!TestTrue(TEXT("POST response has a result"), ResponseEnvelope->TryGetObjectField(TEXT("result"), Result)))
	{
		return nullptr;
	}
	if (!Result || !Result->IsValid()) { AddError(TEXT("POST result exists")); return nullptr; }
	TestFalse(TEXT("POST response has no protocol error"), ResponseEnvelope->HasField(TEXT("error")));
	return *Result;
}

void FModelContextProtocolToolsetRegistryAdapterTests::Define()
{
	using namespace UE::ModelContextProtocol::Tests;

	Describe(TEXT("AnalyticsAttribution"), [this]
	{
		struct FAttributionTest
		{
			const TCHAR* Name;
			bool bUseTasks;
			bool bUseLegacySession;
			TArray<FString> ClientHostAppHeaderValues;
			const TCHAR* ExpectedHostAppHash;
		};
		const TCHAR* const TestHostAppHash = TEXT("9f265cb6ed8d13f72ed30306402b7cf09fb73146a627b358b5b6ae6348127f04");
		const FString LongestHostAppName = FString::ChrN(UE::ToolsetRegistry::Analytics::MaximumAttributionCharacters, TEXT('a'));
		for (const FAttributionTest& Test : {
			FAttributionTest{TEXT("records the registry result before MCP conversion"), false, false, {FString(TEXT("TestHostApp"))}, TestHostAppHash},
			FAttributionTest{TEXT("keeps attribution until the task starts"), true, false, {FString(TEXT("TestHostApp"))}, TestHostAppHash},
			FAttributionTest{TEXT("uses the client hash from legacy initialization"), false, true, {FString(TEXT("TestHostApp"))}, TestHostAppHash},
			FAttributionTest{TEXT("records no host app for a request without the host app header"), false, false, {}, TEXT("")},
			FAttributionTest{TEXT("records no host app for a request that repeats the host app header"), false, false, {FString(TEXT("TestHostApp")), FString(TEXT("TestHostApp"))}, TEXT("")},
			FAttributionTest{TEXT("records no host app for an empty host app header"), false, false, {FString()}, TEXT("")},
			FAttributionTest{TEXT("records a host app name of the longest attribution length"), false, false, {LongestHostAppName}, TEXT("3e598ab53517840621ebd4c9736bb3c6d3a9b4d4fb08276f3b4ea2196b75ddd9")},
			FAttributionTest{TEXT("records no host app for a name longer than the longest attribution length"), false, false, {LongestHostAppName + TEXT("a")}, TEXT("")}})
		{
			It(Test.Name, [this, bUseTasks = Test.bUseTasks, bUseLegacySession = Test.bUseLegacySession, ClientHostAppHeaderValues = Test.ClientHostAppHeaderValues, ExpectedHostAppHash = FString(Test.ExpectedHostAppHash)]
			{
				using namespace UE::ModelContextProtocol;
				using namespace UE::ToolsetRegistry::Analytics;
				const EProtocolVersion Version = bUseLegacySession ? EProtocolVersion::Version2025_11_25 : EProtocolVersion::Version2026_07_28;
				UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
				const bool bPreviousToolSearch = Settings->bEnableToolSearch;
				const EProtocolVersion PreviousVersion = Settings->MaximumProtocolVersion;
				Settings->bEnableToolSearch = false;
				Settings->MaximumProtocolVersion = Version;
				OnToolSearchEnabledChanged().Broadcast();
				ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; Settings->MaximumProtocolVersion = PreviousVersion; OnToolSearchEnabledChanged().Broadcast(); };
				UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
				if (!TestNotNull(TEXT("registry exists"), Registry)) { return; }
				const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
				Toolset->OutputSchema = MakeReturnValueOutputSchema(MakeStringSchema());
				Toolset->JsonResult = TEXT("invalid JSON");
				if (!TestTrue(TEXT("toolset registers"), Registry->RegisterToolset(Toolset))) { return; }
				ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };

				IConsoleVariable* AnalyticsEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("ToolsetRegistry.EnableAnalytics"));
				if (!TestNotNull(TEXT("analytics setting exists"), AnalyticsEnabled)) { return; }
				FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
				const UE::ToolsetRegistry::Tests::FScopedToolCallAnalyticsOverride AnalyticsOverride(*AnalyticsEnabled);
				TArray<TArray<FAnalyticsEventAttribute>> RecordedCalls;
				const UE::ToolsetRegistry::Tests::FScopedToolCallCapture Capture(Toolset->GetToolsetName(), AnalyticsOverride.WasEnabled(), RecordToolsetCalls(*this, RecordedCalls));

				FModelContextProtocolServer Server;
				FString SessionId;
				if (bUseLegacySession)
				{
					const TSharedPtr<FJsonObject> InitializeParameters = ParseObject(TEXT(R"({"protocolVersion":"2025-11-25","capabilities":{},"clientInfo":{"name":"TestClient","version":"test"}})"));
					if (!SendRequest(Server, FString(), TEXT("initialize"), InitializeParameters.ToSharedRef(), Version, &SessionId).IsValid()) { return; }
					FHttpServerRequest Notification;
					Notification.Verb = EHttpServerRequestVerbs::VERB_POST;
					Notification.Headers.Add(TEXT("Mcp-Session-Id"), {SessionId});
					const FTCHARToUTF8 EncodedNotification(TEXT(R"({"jsonrpc":"2.0","method":"notifications/initialized"})"));
					Notification.Body.Append(reinterpret_cast<const uint8*>(EncodedNotification.Get()), EncodedNotification.Length());
					FServerAccessor::ProcessPostRequest(Server, Notification, [](TUniquePtr<FHttpServerResponse>&&) {});
				}
				const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
				Parameters->SetStringField(TEXT("name"), Toolset->Name + TEXT(".Result"));
				Parameters->SetObjectField(TEXT("arguments"), MakeShared<FJsonObject>());
				const TSharedRef<FJsonObject> Metadata = MakeShared<FJsonObject>();
				Parameters->SetObjectField(TEXT("_meta"), Metadata);
				Metadata->SetObjectField(TEXT("io.modelcontextprotocol/clientInfo"), ParseObject(TEXT(R"({"name":"codex-mcp-client","version":"test"})")));
				Metadata->SetObjectField(TEXT("x-codex-turn-metadata"), ParseObject(TEXT(R"({"model":"synthetic-codex-model"})")));
				const TSharedRef<FJsonObject> Attribution = MakeShared<FJsonObject>();
				Attribution->SetStringField(TEXT("clientNameHash"), LexToString(HashIdentifier(TEXT("ignored-client"))));
				Attribution->SetStringField(TEXT("modelNameHash"), FString::ChrN(64, TEXT('g')));
				Metadata->SetObjectField(TEXT("com.epicgames.unrealengine/toolCallAttribution"), Attribution);
				if (bUseTasks)
				{
					Metadata->SetObjectField(TEXT("io.modelcontextprotocol/clientCapabilities"), ParseObject(TEXT(R"({"extensions":{"io.modelcontextprotocol/tasks":{}}})")));
				}
				if (bUseLegacySession)
				{
					Parameters->RemoveField(TEXT("_meta"));
				}
				TMap<FString, TArray<FString>> ExtraHeaders;
				if (!ClientHostAppHeaderValues.IsEmpty())
				{
					ExtraHeaders.Add(ClientHostAppHeader, ClientHostAppHeaderValues);
				}
				const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version, nullptr, false, ExtraHeaders);
				if (!Result.IsValid()) { return; }
				if (bUseTasks)
				{
					TestTrue(TEXT("request creates a task"), Result->HasField(TEXT("taskId")));
					TestEqual(TEXT("task has not dispatched"), Toolset->InvocationCount, 0);
					FServerAccessor::Tick(Server, 0.0f);
				}
				else
				{
					TestTrue(TEXT("MCP conversion reports an error"), Result->GetBoolField(TEXT("isError")));
				}
				FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
				TestEqual(TEXT("registry dispatches once"), Toolset->InvocationCount, 1);
				if (TestEqual(TEXT("registry records one event"), RecordedCalls.Num(), 1))
				{
					TMap<FString, FString> Event;
					for (const FAnalyticsEventAttribute& Attribute : RecordedCalls[0])
					{
						Event.Add(Attribute.GetName(), Attribute.GetValue());
					}
					TestEqual(TEXT("source"), Event.FindRef(TEXT("CallRoute")), TEXT("MCP"));
					TestEqual(TEXT("registry result"), Event.FindRef(TEXT("ResultStatus")), TEXT("Success"));
					const FString ExpectedClientHash = bUseLegacySession ? TEXT("c8662349426e7febd827d316adb73629023d21c194ce58ce6a77b9043d659a32") : TEXT("b49e803740559f1310c50ae1e546b97b9b7a5f8b50fd31cfadf260bf92473f16");
					const FString ExpectedModelHash = bUseLegacySession ? FString() : TEXT("ff5bbb428d638aa4dc09164eb49459076d3a4135036d500a6972792ae4eb44d1");
					TestEqualSensitive(TEXT("client attribution"), Event.FindRef(TEXT("ClientNameHash")), ExpectedClientHash);
					TestEqualSensitive(TEXT("model attribution"), Event.FindRef(TEXT("ModelNameHash")), ExpectedModelHash);
					TestEqualSensitive(TEXT("host app attribution"), Event.FindRef(TEXT("ClientHostAppNameHash")), ExpectedHostAppHash);
				}
			});
		}
	});

	Describe(TEXT("NativeToolNames"), [this]
	{
		for (const bool bToolSearch : {false, true})
		{
			for (const UE::ModelContextProtocol::EProtocolVersion Version : {UE::ModelContextProtocol::EProtocolVersion::Version2025_11_25, UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28})
			{
				It(FString::Printf(TEXT("selects case-distinct native tools through %s protocol %s"), bToolSearch ? TEXT("call_tool") : TEXT("tools/call"), UE::ModelContextProtocol::ToString(Version)), [this, bToolSearch, Version]
				{
					using namespace UE::ModelContextProtocol;
					UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
					const bool bPreviousToolSearch = Settings->bEnableToolSearch;
					const EProtocolVersion PreviousMaximumProtocolVersion = Settings->MaximumProtocolVersion;
					Settings->bEnableToolSearch = bToolSearch;
					Settings->MaximumProtocolVersion = Version;
					OnToolSearchEnabledChanged().Broadcast();
					ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; Settings->MaximumProtocolVersion = PreviousMaximumProtocolVersion; OnToolSearchEnabledChanged().Broadcast(); };
					IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
					const TSharedRef<FMockModelContextProtocolTool> Uppercase = MakeShared<FMockModelContextProtocolTool>();
					const TSharedRef<FMockModelContextProtocolTool> Lowercase = MakeShared<FMockModelContextProtocolTool>();
					Uppercase->Name = TEXT("McpNativeRead");
					Lowercase->Name = TEXT("mcpnativeread");
					ON_SCOPE_EXIT { Module.RemoveTool(Uppercase); Module.RemoveTool(Lowercase); };
					TestTrue(TEXT("Uppercase tool registers"), Module.AddTool(Uppercase));
					TestTrue(TEXT("Lowercase tool registers"), Module.AddTool(Lowercase));
					FModelContextProtocolServer Server;
					const FString SessionId = TEXT("native-case-session");
					FServerAccessor::AddInitializedSession(Server, SessionId);
					const auto Call = [this, &Server, &SessionId, bToolSearch, Version](const FString& Name, bool bUnknown)
					{
						const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
						const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
						if (bToolSearch) { Arguments->SetStringField(TEXT("tool_name"), Name); }
						Parameters->SetStringField(TEXT("name"), bToolSearch ? FString(CallToolName) : Name);
						Parameters->SetObjectField(TEXT("arguments"), Arguments);
						return SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version, nullptr, bUnknown && !bToolSearch);
					};
					for (const TSharedRef<FMockModelContextProtocolTool>& Selected : {Uppercase, Lowercase})
					{
						Uppercase->bRunCalled = false;
						Lowercase->bRunCalled = false;
						const TSharedPtr<FJsonObject> Result = Call(Selected->Name, false);
						if (Result.IsValid()) { TestFalse(TEXT("Exact call succeeds"), Result->HasField(TEXT("isError")) && Result->GetBoolField(TEXT("isError"))); }
						TestEqual(TEXT("Uppercase dispatch selects only its own tool"), Uppercase->bRunCalled, Selected == Uppercase);
						TestEqual(TEXT("Lowercase dispatch selects only its own tool"), Lowercase->bRunCalled, Selected == Lowercase);
					}
					Uppercase->bRunCalled = false;
					Lowercase->bRunCalled = false;
					const TSharedPtr<FJsonObject> UnknownResult = Call(TEXT("MCPNATIVEREAD"), true);
					if (bToolSearch && UnknownResult.IsValid()) { TestTrue(TEXT("Unknown wrapped call returns a tool error"), UnknownResult->GetBoolField(TEXT("isError"))); }
					TestFalse(TEXT("Unknown call does not run the uppercase tool"), Uppercase->bRunCalled);
					TestFalse(TEXT("Unknown call does not run the lowercase tool"), Lowercase->bRunCalled);
					TestTrue(TEXT("Lowercase tool is removed"), Module.RemoveTool(Lowercase));
					const TSharedPtr<FJsonObject> AfterRemovalResult = Call(TEXT("MCPNATIVEREAD"), true);
					if (bToolSearch && AfterRemovalResult.IsValid()) { TestTrue(TEXT("Removal does not enable another spelling"), AfterRemovalResult->GetBoolField(TEXT("isError"))); }
					TestFalse(TEXT("Unknown spelling does not run the remaining tool"), Uppercase->bRunCalled);
					TestFalse(TEXT("Unknown spelling does not run the removed tool"), Lowercase->bRunCalled);
					if (bToolSearch)
					{
						const TSharedRef<FMockModelContextProtocolTool> MetaNameVariant = MakeShared<FMockModelContextProtocolTool>();
						MetaNameVariant->Name = TEXT("Call_Tool");
						ON_SCOPE_EXIT { Module.RemoveTool(MetaNameVariant); };
						TestTrue(TEXT("Case-distinct meta-tool name registers"), Module.AddTool(MetaNameVariant));
						const TSharedPtr<FJsonObject> VariantResult = Call(MetaNameVariant->Name, false);
						if (VariantResult.IsValid()) { TestFalse(TEXT("Case-distinct tool does not count as self-dispatch"), VariantResult->HasField(TEXT("isError")) && VariantResult->GetBoolField(TEXT("isError"))); }
						TestTrue(TEXT("Exact meta-tool name variant runs"), MetaNameVariant->bRunCalled);
						MetaNameVariant->bRunCalled = false;
						const TSharedPtr<FJsonObject> SelfResult = Call(CallToolName, false);
						if (TestTrue(TEXT("Self-dispatch returns a result"), SelfResult.IsValid()))
						{
							TestTrue(TEXT("Exact self-dispatch remains rejected"), SelfResult->GetBoolField(TEXT("isError")));
							const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(SelfResult, TEXT("text"));
							if (TestEqual(TEXT("Self-dispatch returns one error"), Blocks.Num(), 1)) { TestEqualSensitive(TEXT("The self-dispatch guard rejects the call"), Blocks[0]->GetStringField(TEXT("text")), TEXT("call_tool cannot dispatch to itself")); }
						}
						TestFalse(TEXT("Self-dispatch does not select the case-distinct tool"), MetaNameVariant->bRunCalled);
						TestTrue(TEXT("Meta-tool name variant is removed"), Module.RemoveTool(MetaNameVariant));
						const TSharedPtr<FJsonObject> MixedCaseSelfResult = Call(TEXT("CALL_TOOL"), false);
						if (MixedCaseSelfResult.IsValid())
						{
							TestTrue(TEXT("Unregistered meta-tool spelling returns an error"), MixedCaseSelfResult->GetBoolField(TEXT("isError")));
							const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(MixedCaseSelfResult, TEXT("text"));
							if (TestEqual(TEXT("Unknown meta-tool returns one error"), Blocks.Num(), 1)) { TestEqualSensitive(TEXT("Unknown spelling is not self-dispatch"), Blocks[0]->GetStringField(TEXT("text")), TEXT("Tool 'CALL_TOOL' not found")); }
						}
					}
				});
			}
		}
	});

	Describe(TEXT("CaseSensitiveDiscovery"), [this]
	{
		for (const bool bToolSearch : {false, true})
		{
			for (const bool bBareToolName : {false, true})
			{
				It(FString::Printf(TEXT("rejects case-colliding local plugin tools with %s names in %s"), bBareToolName ? TEXT("mixed bare and qualified") : TEXT("qualified"), bToolSearch ? TEXT("search mode") : TEXT("eager mode")), [this, bToolSearch, bBareToolName]
				{
					UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
					const bool bPreviousToolSearch = Settings->bEnableToolSearch;
					Settings->bEnableToolSearch = bToolSearch;
					UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
					ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast(); };
					UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
					if (!Registry) { AddError(TEXT("registry exists")); return; }
					const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
					Toolset->Name = TEXT("McpLocalCaseCollisionTest");
					Toolset->bAllowCaseDistinctNames = false;
					Toolset->bBareToolName = bBareToolName;
					const TSharedRef<FJsonObject> OtherTool = MakeShared<FJsonObject>();
					OtherTool->SetStringField(TEXT("name"), Toolset->Name + TEXT(".result"));
					OtherTool->SetObjectField(TEXT("inputSchema"), ParseObject(TEXT("{\"type\":\"object\"}")));
					Toolset->AdditionalTools.Add(MakeShared<FJsonValueObject>(OtherTool));
#if !NO_LOGGING
					const FLogCategoryBase* LogCategory = FLogSuppressionInterface::Get().FindCategory(FName(TEXT("LogToolsetRegistry")));
					if (!TestNotNull(TEXT("Registry log category exists"), LogCategory)) { return; }
					FLogScopedVerbosityOverride VerbosityOverride(const_cast<FLogCategoryBase*>(LogCategory), ELogVerbosity::Error);
					AddExpectedMessage(TEXT("Local tool names must be unique ignoring case"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
#endif
					const bool bRegistered = Registry->RegisterToolset(Toolset);
					TestFalse(TEXT("Local collision rejects registration"), bRegistered);
					if (bRegistered) { Registry->UnregisterToolset(Toolset); }
					TestFalse(TEXT("Rejected local toolset is absent"), Registry->Find(Toolset->Name).IsValid());
					TestFalse(TEXT("Rejected name is not registered with MCP"), IModelContextProtocolModule::GetChecked().FindTool(Toolset->Name + TEXT(".Result")).IsValid());
					TestEqual(TEXT("Rejected local tool never executes"), Toolset->InvocationCount, 0);
				});
			}
		}

		for (const bool bToolSearch : {false, true})
		{
			for (const UE::ModelContextProtocol::EProtocolVersion Version : {UE::ModelContextProtocol::EProtocolVersion::Version2025_11_25, UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28})
			{
				It(FString::Printf(TEXT("omits mismatched toolset prefixes from discovery and dispatch through %s protocol %s"), bToolSearch ? TEXT("tool search") : TEXT("eager mode"), UE::ModelContextProtocol::ToString(Version)), [this, bToolSearch, Version]
				{
					using namespace UE::ModelContextProtocol;
					UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
					const bool bPreviousToolSearch = Settings->bEnableToolSearch;
					const EProtocolVersion PreviousVersion = Settings->MaximumProtocolVersion;
					Settings->bEnableToolSearch = bToolSearch;
					Settings->MaximumProtocolVersion = Version;
					OnToolSearchEnabledChanged().Broadcast();
					ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; Settings->MaximumProtocolVersion = PreviousVersion; OnToolSearchEnabledChanged().Broadcast(); };
					UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
					if (!TestNotNull(TEXT("Registry exists"), Registry)) { return; }
					const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
					Toolset->Name = TEXT("McpRejectedPrefixTest");
					Toolset->JsonResult = TEXT("{}");
					const FString LeafName = TEXT("Rejected");
					const TArray<FString> RejectedNames = {Toolset->Name.ToLower() + TEXT(".") + LeafName, Toolset->Name + TEXT(".Nested.") + LeafName};
					for (const FString& RejectedName : RejectedNames)
					{
						const TSharedRef<FJsonObject> RejectedTool = MakeShared<FJsonObject>();
						RejectedTool->SetStringField(TEXT("name"), RejectedName);
						RejectedTool->SetObjectField(TEXT("inputSchema"), ParseObject(TEXT("{\"type\":\"object\"}")));
						Toolset->AdditionalTools.Add(MakeShared<FJsonValueObject>(RejectedTool));
					}
					if (!TestTrue(TEXT("Toolset registers"), Registry->RegisterToolset(Toolset))) { return; }
					ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
					FModelContextProtocolServer Server;
					const FString SessionId = TEXT("rejected-prefix-session");
					FServerAccessor::AddInitializedSession(Server, SessionId);
					for (const bool bIncludeSchemas : {false, true})
					{
						TSharedPtr<FJsonObject> Catalog;
						if (bToolSearch)
						{
							const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
							Arguments->SetArrayField(TEXT("toolset_names"), {MakeShared<FJsonValueString>(Toolset->Name)});
							Arguments->SetBoolField(TEXT("include_schemas"), bIncludeSchemas);
							const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
							Parameters->SetStringField(TEXT("name"), DescribeToolsetsName);
							Parameters->SetObjectField(TEXT("arguments"), Arguments);
							const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version), TEXT("text"));
							if (!TestEqual(TEXT("Discovery returns one text block"), Blocks.Num(), 1)) { return; }
							Catalog = DescribedToolsetOf(ParseObject(Blocks[0]->GetStringField(TEXT("text"))), Toolset->Name);
						}
						else
						{
							const int32 SavedPageSize = PaginationPageSize;
							PaginationPageSize = 0;
							ON_SCOPE_EXIT { PaginationPageSize = SavedPageSize; };
							Catalog = SendRequest(Server, SessionId, TEXT("tools/list"), MakeShared<FJsonObject>(), Version);
						}
						const TArray<TSharedPtr<FJsonValue>>* Tools = nullptr;
						if (!TestTrue(TEXT("Discovery returns tools"), Catalog.IsValid() && Catalog->TryGetArrayField(TEXT("tools"), Tools))) { return; }
						bool bFoundValidTool = false;
						for (const TSharedPtr<FJsonValue>& Tool : *Tools)
						{
							const FString Name = Tool->AsObject()->GetStringField(TEXT("name"));
							bFoundValidTool |= Name.Equals(Toolset->Name + TEXT(".Result"), ESearchCase::CaseSensitive);
							TestFalse(TEXT("Discovery omits rejected names"), RejectedNames.ContainsByPredicate([&Name](const FString& RejectedName) { return RejectedName.Equals(Name, ESearchCase::CaseSensitive); }));
						}
						TestTrue(TEXT("Discovery retains the qualified valid tool"), bFoundValidTool);
					}
					for (const FString& RejectedName : RejectedNames)
					{
						if (bToolSearch)
						{
							const TSharedRef<FJsonObject> DescribeArguments = MakeShared<FJsonObject>();
							DescribeArguments->SetArrayField(TEXT("tool_names"), {MakeShared<FJsonValueString>(RejectedName)});
							const TSharedRef<FJsonObject> DescribeParameters = MakeShared<FJsonObject>();
							DescribeParameters->SetStringField(TEXT("name"), DescribeToolsName);
							DescribeParameters->SetObjectField(TEXT("arguments"), DescribeArguments);
							const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(SendRequest(Server, SessionId, TEXT("tools/call"), DescribeParameters, Version), TEXT("text"));
							if (TestEqual(TEXT("descriptor discovery returns one block"), Blocks.Num(), 1))
							{
								const FString Answer = Blocks[0]->GetStringField(TEXT("text"));
								TestTrue(TEXT("malformed descriptor is absent"), ReadDescriptionNames(Answer, TEXT("tools")).IsEmpty());
								TestEqual(TEXT("malformed descriptor returns an error"), ReadDescriptionNames(Answer, TEXT("errors")).Num(), 1);
							}
						}
						const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
						if (bToolSearch) { Arguments->SetStringField(TEXT("tool_name"), RejectedName); }
						const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
						Parameters->SetStringField(TEXT("name"), bToolSearch ? FString(CallToolName) : RejectedName);
						Parameters->SetObjectField(TEXT("arguments"), Arguments);
						const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version, nullptr, !bToolSearch);
						if (bToolSearch && TestTrue(TEXT("Search returns a result"), Result.IsValid()))
						{
							TestTrue(TEXT("Search rejects the malformed name"), Result->GetBoolField(TEXT("isError")));
							const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(Result, TEXT("text"));
							if (TestEqual(TEXT("Search rejection has one text block"), Blocks.Num(), 1)) { TestEqualSensitive(TEXT("Search error identifies the rejected name"), Blocks[0]->GetStringField(TEXT("text")), FString::Printf(TEXT("Tool '%s' not found"), *RejectedName)); }
						}
						if (bToolSearch)
						{
							Arguments->SetStringField(TEXT("toolset_name"), Toolset->Name);
							Arguments->SetStringField(TEXT("tool_name"), LeafName);
							const TSharedPtr<FJsonObject> QualifiedResult = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version);
							if (TestTrue(TEXT("Qualified search returns a result"), QualifiedResult.IsValid()))
							{
								TestTrue(TEXT("Qualified search rejects the malformed descriptor"), QualifiedResult->GetBoolField(TEXT("isError")));
								const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(QualifiedResult, TEXT("text"));
								const FString Expected = FString::Printf(TEXT("Tool '%s' not found"), *LeafName);
								if (TestEqual(TEXT("Qualified search returns one error"), Blocks.Num(), 1)) { TestEqualSensitive(TEXT("Qualified search rejects the exact requested leaf"), Blocks[0]->GetStringField(TEXT("text")), Expected); }
							}
						}
					}
					TestEqual(TEXT("Rejected prefixes never execute"), Toolset->InvocationCount, 0);
				});

				It(FString::Printf(TEXT("keeps a native tool with a case-distinct toolset prefix through %s protocol %s"), bToolSearch ? TEXT("tool search") : TEXT("eager mode"), UE::ModelContextProtocol::ToString(Version)), [this, bToolSearch, Version]
				{
					using namespace UE::ModelContextProtocol;
					UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
					const bool bPreviousToolSearch = Settings->bEnableToolSearch;
					const EProtocolVersion PreviousVersion = Settings->MaximumProtocolVersion;
					Settings->bEnableToolSearch = bToolSearch;
					Settings->MaximumProtocolVersion = Version;
					OnToolSearchEnabledChanged().Broadcast();
					ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; Settings->MaximumProtocolVersion = PreviousVersion; OnToolSearchEnabledChanged().Broadcast(); };
					UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
					if (!TestNotNull(TEXT("Registry exists"), Registry)) { return; }
					const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
					Toolset->Name = TEXT("McpNativePrefixTest");
					Toolset->JsonResult = TEXT("{\"returnValue\":\"registry\"}");
					if (!TestTrue(TEXT("Toolset registers"), Registry->RegisterToolset(Toolset))) { return; }
					ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
					IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
					const TSharedRef<FMockModelContextProtocolTool> NativeTool = MakeShared<FMockModelContextProtocolTool>();
					NativeTool->Name = Toolset->Name.ToLower() + TEXT(".Result");
					ON_SCOPE_EXIT { Module.RemoveTool(NativeTool); };
					if (!TestTrue(TEXT("Case-distinct native tool registers"), Module.AddTool(NativeTool))) { return; }
					const TSharedRef<FMockModelContextProtocolTool> NativeLeaf = MakeShared<FMockModelContextProtocolTool>();
					NativeLeaf->Name = Toolset->Name + TEXT(".result");
					ON_SCOPE_EXIT { Module.RemoveTool(NativeLeaf); };
					if (!TestTrue(TEXT("Native tool with a case-distinct leaf registers"), Module.AddTool(NativeLeaf))) { return; }
					FModelContextProtocolServer Server;
					const FString SessionId = TEXT("native-prefix-session");
					FServerAccessor::AddInitializedSession(Server, SessionId);
					TGuardValue<int32> PageSize(PaginationPageSize, 0);
					const TSharedPtr<FJsonObject> Listed = SendRequest(Server, SessionId, TEXT("tools/list"), MakeShared<FJsonObject>(), Version);
					if (!TestTrue(TEXT("Tool listing succeeds"), Listed.IsValid())) { return; }
					const auto IsListed = [&Listed](const FString& Name)
					{
						return Listed->GetArrayField(TEXT("tools")).ContainsByPredicate([&Name](const TSharedPtr<FJsonValue>& Value) { return Value->AsObject()->GetStringField(TEXT("name")).Equals(Name, ESearchCase::CaseSensitive); });
					};
					TestTrue(TEXT("Native tool is listed with its exact prefix"), IsListed(NativeTool->Name));
					TestTrue(TEXT("Native tool is listed with its exact leaf"), IsListed(NativeLeaf->Name));
					TestEqual(TEXT("Registry tool appears directly only in eager mode"), IsListed(Toolset->Name + TEXT(".Result")), !bToolSearch);
					if (bToolSearch)
					{
						const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
						Arguments->SetArrayField(TEXT("tool_names"), {MakeShared<FJsonValueString>(NativeTool->Name)});
						const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
						Parameters->SetStringField(TEXT("name"), DescribeToolsName);
						Parameters->SetObjectField(TEXT("arguments"), Arguments);
						const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version), TEXT("text"));
						if (TestEqual(TEXT("Native description returns one text block"), Blocks.Num(), 1))
						{
							const TSharedPtr<FJsonObject> Description = ParseObject(Blocks[0]->GetStringField(TEXT("text")));
							if (TestTrue(TEXT("Native description parses"), Description.IsValid()))
							{
								const TSharedPtr<FJsonObject>* Descriptor = nullptr;
								TestEqual(TEXT("Native description has no errors"), Description->GetObjectField(TEXT("errors"))->Values.Num(), 0);
								if (TestTrue(TEXT("Native descriptor exists"), Description->GetObjectField(TEXT("tools"))->TryGetObjectField(NativeTool->Name, Descriptor)))
								{
									TestEqualSensitive(TEXT("Native descriptor retains its own spelling"), (*Descriptor)->GetStringField(TEXT("name")), NativeTool->Name);
									TestEqualSensitive(TEXT("Native descriptor retains its own description"), (*Descriptor)->GetStringField(TEXT("description")), NativeTool->GetDescription());
								}
							}
						}
					}
					const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
					if (bToolSearch) { Arguments->SetStringField(TEXT("tool_name"), NativeTool->Name); }
					const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
					Parameters->SetStringField(TEXT("name"), bToolSearch ? FString(CallToolName) : NativeTool->Name);
					Parameters->SetObjectField(TEXT("arguments"), Arguments);
					const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version);
					if (TestTrue(TEXT("Native call returns a result"), Result.IsValid())) { TestFalse(TEXT("Native call succeeds"), Result->HasField(TEXT("isError")) && Result->GetBoolField(TEXT("isError"))); }
					TestTrue(TEXT("Exact native call runs the native tool"), NativeTool->bRunCalled);
					if (bToolSearch) { Arguments->SetStringField(TEXT("tool_name"), NativeLeaf->Name); }
					else { Parameters->SetStringField(TEXT("name"), NativeLeaf->Name); }
					const TSharedPtr<FJsonObject> LeafResult = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version);
					if (TestTrue(TEXT("Native leaf call returns a result"), LeafResult.IsValid())) { TestFalse(TEXT("Native leaf call succeeds"), LeafResult->HasField(TEXT("isError")) && LeafResult->GetBoolField(TEXT("isError"))); }
					TestTrue(TEXT("Exact native leaf call runs the native tool"), NativeLeaf->bRunCalled);
					TestEqual(TEXT("Native call does not run the case-distinct registry tool"), Toolset->InvocationCount, 0);
				});
			}
		}

		for (const UE::ModelContextProtocol::EProtocolVersion Version : {UE::ModelContextProtocol::EProtocolVersion::Version2025_11_25, UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28})
		{
			It(FString::Printf(TEXT("preserves exact descriptor and error keys through protocol %s"), UE::ModelContextProtocol::ToString(Version)), [this, Version]
			{
				using namespace UE::ModelContextProtocol;
				UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
				const bool bPreviousToolSearch = Settings->bEnableToolSearch;
				const EProtocolVersion PreviousVersion = Settings->MaximumProtocolVersion;
				Settings->bEnableToolSearch = true;
				Settings->MaximumProtocolVersion = Version;
				OnToolSearchEnabledChanged().Broadcast();
				ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; Settings->MaximumProtocolVersion = PreviousVersion; OnToolSearchEnabledChanged().Broadcast(); };
				UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
				if (!TestNotNull(TEXT("Registry exists"), Registry)) { return; }
				const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
				Toolset->Name = TEXT("McpCaseDiscoveryTest");
				Toolset->OutputSchema = MakeReturnValueOutputSchema(MakeStringSchema());
				const FString UpperName = Toolset->Name + TEXT(".Result");
				const FString LowerName = Toolset->Name + TEXT(".result");
				const TSharedRef<FJsonObject> LowerDescriptor = MakeShared<FJsonObject>();
				LowerDescriptor->SetStringField(TEXT("name"), LowerName);
				LowerDescriptor->SetObjectField(TEXT("inputSchema"), ParseObject(TEXT("{\"type\":\"object\"}")));
				Toolset->AdditionalTools.Add(MakeShared<FJsonValueObject>(LowerDescriptor));
				if (!TestTrue(TEXT("Toolset registers"), Registry->RegisterToolset(Toolset))) { return; }
				ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
				IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
				const TSharedRef<FMockModelContextProtocolTool> NativeUpper = MakeShared<FMockModelContextProtocolTool>();
				const TSharedRef<FMockModelContextProtocolTool> NativeLower = MakeShared<FMockModelContextProtocolTool>();
				NativeUpper->Name = TEXT("McpNative.Read");
				NativeLower->Name = TEXT("McpNative.read");
				NativeUpper->OutputSchema = MakeReturnValueOutputSchema(MakeStringSchema());
				ON_SCOPE_EXIT { Module.RemoveTool(NativeUpper); Module.RemoveTool(NativeLower); };
				TestTrue(TEXT("Uppercase native name registers"), Module.AddTool(NativeUpper));
				TestTrue(TEXT("Lowercase native name registers"), Module.AddTool(NativeLower));
				FModelContextProtocolServer Server;
				const FString SessionId = TEXT("case-discovery-session");
				FServerAccessor::AddInitializedSession(Server, SessionId);
				const auto DescribeNames = [this, &Server, &SessionId, Version](const TCHAR* MetaToolName, const TCHAR* ParameterName, const TArray<FString>& Names)
				{
					TArray<TSharedPtr<FJsonValue>> Values;
					for (const FString& Name : Names) { Values.Add(MakeShared<FJsonValueString>(Name)); }
					const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
					Arguments->SetArrayField(ParameterName, MoveTemp(Values));
					const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
					Parameters->SetStringField(TEXT("name"), MetaToolName);
					Parameters->SetObjectField(TEXT("arguments"), Arguments);
					const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version), TEXT("text"));
					return TestEqual(TEXT("Discovery returns one text block"), Blocks.Num(), 1) ? Blocks[0]->GetStringField(TEXT("text")) : FString();
				};
				const TArray<FString> FoundNames = {UpperName, LowerName, NativeUpper->Name, NativeLower->Name};
				const TArray<FString> MissingNames = {Toolset->Name + TEXT(".RESULT"), UpperName.ToLower(), TEXT("McpNative.READ"), TEXT("Missing"), TEXT("missing")};
				TArray<FString> RequestedNames = FoundNames;
				RequestedNames.Append(MissingNames);
				RequestedNames.Add(UpperName);
				const FString Answer = DescribeNames(DescribeToolsName, TEXT("tool_names"), RequestedNames);
				TestTrue(TEXT("Discovery response is valid JSON"), ParseObject(Answer).IsValid());
				const TArray<FString> DescribedNames = ReadDescriptionNames(Answer, TEXT("tools"));
				const TArray<FString> ErrorNames = ReadDescriptionNames(Answer, TEXT("errors"));
				TestEqual(TEXT("Batch keeps every case-distinct descriptor and removes exact duplicates"), DescribedNames.Num(), FoundNames.Num());
				TestEqual(TEXT("Batch keeps every case-distinct error"), ErrorNames.Num(), MissingNames.Num());
				const TSharedRef<TJsonReader<>> BatchReader = TJsonReaderFactory<>::Create(Answer);
				EJsonNotation Notation;
				int32 Depth = 0;
				bool bReadTools = false;
				FString DescriptorKey;
				int32 DescriptorNameCount = 0;
				int32 OutputSchemaCount = 0;
				while (BatchReader->ReadNext(Notation))
				{
					if (bReadTools && Depth == 2 && Notation == EJsonNotation::ObjectStart) { DescriptorKey = BatchReader->GetIdentifier(); }
					if (bReadTools && Depth == 3 && Notation == EJsonNotation::String && BatchReader->GetIdentifier().Equals(TEXT("name"), ESearchCase::CaseSensitive))
					{
						++DescriptorNameCount;
						TestEqualSensitive(TEXT("Batch descriptor name matches its own key"), BatchReader->GetValueAsString(), DescriptorKey);
					}
					if (bReadTools && Depth == 3 && Notation == EJsonNotation::ObjectStart && BatchReader->GetIdentifier().Equals(TEXT("outputSchema"), ESearchCase::CaseSensitive))
					{
						++OutputSchemaCount;
						TestTrue(TEXT("Batch output schema stays with its own descriptor"), DescriptorKey.Equals(UpperName, ESearchCase::CaseSensitive) || DescriptorKey.Equals(NativeUpper->Name, ESearchCase::CaseSensitive));
					}
					if (Notation == EJsonNotation::ObjectStart || Notation == EJsonNotation::ArrayStart)
					{
						if (Depth == 1) { bReadTools = BatchReader->GetIdentifier().Equals(TEXT("tools"), ESearchCase::CaseSensitive); }
						++Depth;
					}
					else if (Notation == EJsonNotation::ObjectEnd || Notation == EJsonNotation::ArrayEnd)
					{
						--Depth;
						if (Depth == 1) { bReadTools = false; }
					}
				}
				TestEqual(TEXT("Every batch descriptor has its own name"), DescriptorNameCount, FoundNames.Num());
				TestEqual(TEXT("Batch keeps both output schemas"), OutputSchemaCount, 2);
				for (const FString& Name : FoundNames)
				{
					TestTrue(TEXT("Descriptor key preserves exact spelling"), DescribedNames.ContainsByPredicate([&Name](const FString& Candidate) { return Candidate.Equals(Name, ESearchCase::CaseSensitive); }));
					const TSharedPtr<FJsonObject> SingleAnswer = ParseObject(DescribeNames(DescribeToolsName, TEXT("tool_names"), {Name}));
					if (!TestTrue(TEXT("Single descriptor response parses"), SingleAnswer.IsValid())) { continue; }
					const TSharedPtr<FJsonObject>* Descriptor = nullptr;
					if (!TestTrue(TEXT("Exact descriptor exists"), SingleAnswer->GetObjectField(TEXT("tools"))->TryGetObjectField(Name, Descriptor))) { continue; }
					TestEqualSensitive(TEXT("Descriptor retains its own name"), (*Descriptor)->GetStringField(TEXT("name")), Name);
					TestEqual(TEXT("Descriptor retains its own output schema"), (*Descriptor)->HasField(TEXT("outputSchema")), Name.Equals(UpperName, ESearchCase::CaseSensitive) || Name.Equals(NativeUpper->Name, ESearchCase::CaseSensitive));
				}
				for (const FString& Name : MissingNames)
				{
					TestTrue(TEXT("Error key preserves exact spelling"), ErrorNames.ContainsByPredicate([&Name](const FString& Candidate) { return Candidate.Equals(Name, ESearchCase::CaseSensitive); }));
				}
				const FString ToolsetAnswer = DescribeNames(DescribeToolsetsName, TEXT("toolset_names"), {Toolset->Name, Toolset->Name.ToLower(), Toolset->Name.ToUpper(), Toolset->Name});
				const TArray<FString> DescribedToolsets = ReadDescriptionNames(ToolsetAnswer, TEXT("toolsets"));
				const TArray<FString> ToolsetErrors = ReadDescriptionNames(ToolsetAnswer, TEXT("errors"));
				if (TestEqual(TEXT("Only the exact toolset name is described"), DescribedToolsets.Num(), 1)) { TestEqualSensitive(TEXT("Successful toolset key keeps its exact spelling"), DescribedToolsets[0], Toolset->Name); }
				TestEqual(TEXT("Each incorrect toolset spelling has an error"), ToolsetErrors.Num(), 2);
				for (const FString& ToolsetName : {Toolset->Name.ToLower(), Toolset->Name.ToUpper()})
				{
					TestTrue(TEXT("Toolset error key keeps its exact spelling"), ToolsetErrors.ContainsByPredicate([&ToolsetName](const FString& Name) { return Name.Equals(ToolsetName, ESearchCase::CaseSensitive); }));
					const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
					Arguments->SetStringField(TEXT("toolset_name"), ToolsetName);
					Arguments->SetStringField(TEXT("tool_name"), TEXT("Result"));
					const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
					Parameters->SetStringField(TEXT("name"), CallToolName);
					Parameters->SetObjectField(TEXT("arguments"), Arguments);
					const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version);
					if (Result.IsValid()) { TestTrue(TEXT("Incorrect toolset spelling returns an error"), Result->HasField(TEXT("isError")) && Result->GetBoolField(TEXT("isError"))); }
				}
				TestEqual(TEXT("Incorrect toolset spelling never executes a tool"), Toolset->InvocationCount, 0);
				for (const TCHAR* Name : {TEXT("CALL_TOOL"), TEXT("DESCRIBE_TOOLS"), TEXT("DESCRIBE_TOOLSETS"), TEXT("LIST_TOOLSETS")})
				{
					const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
					Parameters->SetStringField(TEXT("name"), Name);
					Parameters->SetObjectField(TEXT("arguments"), MakeShared<FJsonObject>());
					SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version, nullptr, true);
				}
			});
		}
	});

	Describe(TEXT("CallToolNames"), [this]
	{
		for (const FString& ToolsetName : {FString(TEXT("McpCallToolNameTest")), FString(TEXT("McpCallToolNameTest.Nested")), FString(TEXT("McpCallToolNameTest.McpCallToolNameTest"))})
		{
			for (const FString& SuppliedToolName : {FString(TEXT("Result")), ToolsetName + TEXT(".Result"), ToolsetName.ToLower() + TEXT(".Result"), ToolsetName.ToLower() + TEXT(".result")})
			{
				const TCHAR* NameForm = SuppliedToolName.Equals(TEXT("Result"), ESearchCase::CaseSensitive) ? TEXT("bare") : SuppliedToolName.Equals(ToolsetName + TEXT(".Result"), ESearchCase::CaseSensitive) ? TEXT("prefixed") : SuppliedToolName.EndsWith(TEXT(".Result"), ESearchCase::CaseSensitive) ? TEXT("mixed-case prefixed") : TEXT("case-variant prefixed");
				for (const UE::ModelContextProtocol::EProtocolVersion Version : {UE::ModelContextProtocol::EProtocolVersion::Version2025_11_25, UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28})
				{
					It(FString::Printf(TEXT("dispatches %s with %s names through protocol %s"), *ToolsetName, NameForm, UE::ModelContextProtocol::ToString(Version)), [this, ToolsetName, SuppliedToolName, Version]
					{
						using namespace UE::ModelContextProtocol;
						UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
						const bool bPreviousToolSearch = Settings->bEnableToolSearch;
						const EProtocolVersion PreviousMaximumProtocolVersion = Settings->MaximumProtocolVersion;
						Settings->MaximumProtocolVersion = Version;
						Settings->bEnableToolSearch = true;
						OnToolSearchEnabledChanged().Broadcast();
						ON_SCOPE_EXIT { Settings->MaximumProtocolVersion = PreviousMaximumProtocolVersion; Settings->bEnableToolSearch = bPreviousToolSearch; OnToolSearchEnabledChanged().Broadcast(); };
						UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
						if (!Registry) { AddError(TEXT("registry exists")); return; }
						const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
						Toolset->Name = ToolsetName;
						Toolset->OutputSchema = MakeReturnValueOutputSchema(MakeStringSchema());
						Toolset->JsonResult = TEXT("{\"returnValue\":\"ok\"}");
						if (!TestTrue(TEXT("toolset registers"), Registry->RegisterToolset(Toolset))) { return; }
						ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
						using namespace UE::ToolsetRegistry::Analytics;
						IConsoleVariable* AnalyticsEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("ToolsetRegistry.EnableAnalytics"));
						if (!AnalyticsEnabled) { AddError(TEXT("analytics setting exists")); return; }
						FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
						const UE::ToolsetRegistry::Tests::FScopedToolCallAnalyticsOverride AnalyticsOverride(*AnalyticsEnabled);
						TArray<TArray<FAnalyticsEventAttribute>> RecordedCalls;
						const UE::ToolsetRegistry::Tests::FScopedToolCallCapture Capture(ToolsetName, AnalyticsOverride.WasEnabled(), RecordToolsetCalls(*this, RecordedCalls));
						FModelContextProtocolServer Server;
						const FString SessionId = TEXT("call-tool-name-session");
						FServerAccessor::AddInitializedSession(Server, SessionId);
						const FString QualifiedName = ToolsetName + TEXT(".Result");
						const TSharedRef<FJsonObject> InnerArguments = MakeShared<FJsonObject>();
						InnerArguments->SetStringField(TEXT("marker"), TEXT("preserved"));
						const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
						Arguments->SetStringField(TEXT("toolset_name"), SuppliedToolName.EndsWith(TEXT(".result"), ESearchCase::CaseSensitive) ? ToolsetName.ToLower() : ToolsetName);
						Arguments->SetStringField(TEXT("tool_name"), SuppliedToolName);
						Arguments->SetObjectField(TEXT("arguments"), InnerArguments);
						const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
						Parameters->SetStringField(TEXT("name"), CallToolName);
						Parameters->SetObjectField(TEXT("arguments"), Arguments);
						const TSharedRef<FJsonObject> Attribution = MakeShared<FJsonObject>();
						Attribution->SetStringField(TEXT("clientNameHash"), LexToString(HashIdentifier(TEXT("synthetic-client-secret"))));
						Attribution->SetStringField(TEXT("modelNameHash"), TEXT("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"));
						const TSharedRef<FJsonObject> Metadata = MakeShared<FJsonObject>();
						Metadata->SetObjectField(TEXT("com.epicgames.unrealengine/toolCallAttribution"), Attribution);
						Parameters->SetObjectField(TEXT("_meta"), Metadata);
						const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version);
						FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
						if (!SuppliedToolName.Equals(TEXT("Result"), ESearchCase::CaseSensitive) && !SuppliedToolName.Equals(QualifiedName, ESearchCase::CaseSensitive))
						{
							TestEqual(TEXT("Different case does not execute the tool"), Toolset->InvocationCount, 0);
							TestEqual(TEXT("Different case does not record a registry call"), RecordedCalls.Num(), 0);
							if (Result.IsValid()) { TestTrue(TEXT("Different case returns a tool error"), Result->HasField(TEXT("isError")) && Result->GetBoolField(TEXT("isError"))); }
							return;
						}
						TestEqual(TEXT("the registry executes the tool once"), Toolset->InvocationCount, 1);
						TestEqualSensitive(TEXT("the registry receives the bare tool name"), Toolset->ReceivedToolName, TEXT("Result"));
						const TSharedPtr<FJsonObject> ReceivedArguments = ParseObject(Toolset->ReceivedArguments);
						if (TestTrue(TEXT("the tool receives object arguments"), ReceivedArguments.IsValid())) { TestEqual(TEXT("the arguments reach the tool"), ReceivedArguments->GetStringField(TEXT("marker")), TEXT("preserved")); }
						if (!Result.IsValid()) { return; }
						TestFalse(TEXT("dispatch succeeds"), Result->HasField(TEXT("isError")) && Result->GetBoolField(TEXT("isError")));
						const TSharedPtr<FJsonValue> ReturnValue = ResolvePointer(Result, TEXT("/structuredContent/returnValue"));
						if (TestTrue(TEXT("the result follows the cached output schema"), ReturnValue.IsValid())) { TestEqual(TEXT("the result value is preserved"), ReturnValue->AsString(), TEXT("ok")); }
						if (!TestEqual(TEXT("dispatch records one registry call"), RecordedCalls.Num(), 1)) { return; }
						const TArray<FAnalyticsEventAttribute>& Attributes = RecordedCalls[0];
						const auto TestAttribute = [this, &Attributes](const TCHAR* Name, const FString& Expected)
						{
							const FAnalyticsEventAttribute* Attribute = Attributes.FindByPredicate([Name](const FAnalyticsEventAttribute& Candidate) { return Candidate.GetName() == Name; });
							if (TestNotNull(Name, Attribute)) { TestEqual(Name, Attribute->GetValue(), Expected); }
						};
						TestAttribute(TEXT("ToolNameHash"), LexToString(HashIdentifier(QualifiedName)));
						TestAttribute(TEXT("ToolsetNameHash"), LexToString(HashIdentifier(ToolsetName)));
						TestAttribute(TEXT("ResultStatus"), TEXT("Success"));
						TestAttribute(TEXT("CallRoute"), TEXT("MCP"));
						// The client literal covers two BLAKE3 stages for synthetic-client-secret.
						TestAttribute(TEXT("ClientNameHash"), TEXT("12e7283167ed44404654f63955560da17f45497136fbbe530c5d234e14388ca0"));
						TestAttribute(TEXT("ModelNameHash"), TEXT("2760885fd91deed2f68d93d0d9303f4d9636289f11d47736eb275c09c6327192"));
					});
				}
			}
		}

		for (const FString& SuppliedToolName : {FString(TEXT("Result")), FString(TEXT("result")), FString(TEXT("ReSuLt"))})
		{
			const TCHAR* NameVariant = SuppliedToolName.Equals(TEXT("Result"), ESearchCase::CaseSensitive) ? TEXT("uppercase") : SuppliedToolName.Equals(TEXT("result"), ESearchCase::CaseSensitive) ? TEXT("lowercase") : TEXT("unregistered");
			for (const bool bToolSearch : {false, true})
			{
				for (const bool bCaseCollision : {false, true})
				{
					for (const UE::ModelContextProtocol::EProtocolVersion Version : {UE::ModelContextProtocol::EProtocolVersion::Version2025_11_25, UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28})
					{
						It(FString::Printf(TEXT("matches %s name %s with %s through %s protocol %s"), NameVariant, *SuppliedToolName, bCaseCollision ? TEXT("case-distinct tools") : TEXT("one tool"), bToolSearch ? TEXT("tool search") : TEXT("eager mode"), UE::ModelContextProtocol::ToString(Version)), [this, SuppliedToolName, Version, bToolSearch, bCaseCollision]
						{
							using namespace UE::ModelContextProtocol;
							UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
							const bool bPreviousToolSearch = Settings->bEnableToolSearch;
							const EProtocolVersion PreviousMaximumProtocolVersion = Settings->MaximumProtocolVersion;
							Settings->MaximumProtocolVersion = Version;
							Settings->bEnableToolSearch = bToolSearch;
							OnToolSearchEnabledChanged().Broadcast();
							ON_SCOPE_EXIT { Settings->MaximumProtocolVersion = PreviousMaximumProtocolVersion; Settings->bEnableToolSearch = bPreviousToolSearch; OnToolSearchEnabledChanged().Broadcast(); };
							UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
							if (!Registry) { AddError(TEXT("registry exists")); return; }
							const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
							Toolset->Name = TEXT("McpDistinctToolNameTest");
							Toolset->OutputSchema = MakeReturnValueOutputSchema(MakeStringSchema());
							const TSharedRef<FJsonObject> AdditionalTool = MakeShared<FJsonObject>();
							AdditionalTool->SetStringField(TEXT("name"), Toolset->Name + TEXT(".result"));
							AdditionalTool->SetObjectField(TEXT("inputSchema"), ParseObject(TEXT("{\"type\":\"object\"}")));
							if (bCaseCollision) { Toolset->AdditionalTools.Add(MakeShared<FJsonValueObject>(AdditionalTool)); }
							const bool bLowercaseTool = bCaseCollision && SuppliedToolName.Equals(TEXT("result"), ESearchCase::CaseSensitive);
							const bool bUnknownTool = !SuppliedToolName.Equals(TEXT("Result"), ESearchCase::CaseSensitive) && !bLowercaseTool;
							const FString ExpectedToolName = bLowercaseTool ? TEXT("result") : TEXT("Result");
							Toolset->JsonResult = TEXT("{\"returnValue\":\"ok\"}");
							if (!TestTrue(TEXT("toolset registers"), Registry->RegisterToolset(Toolset))) { return; }
							ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
							IConsoleVariable* AnalyticsEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("ToolsetRegistry.EnableAnalytics"));
							if (!TestNotNull(TEXT("analytics setting exists"), AnalyticsEnabled)) { return; }
							FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
							const UE::ToolsetRegistry::Tests::FScopedToolCallAnalyticsOverride AnalyticsOverride(*AnalyticsEnabled);
							TArray<TArray<FAnalyticsEventAttribute>> RecordedCalls;
							const UE::ToolsetRegistry::Tests::FScopedToolCallCapture Capture(Toolset->Name, AnalyticsOverride.WasEnabled(), RecordToolsetCalls(*this, RecordedCalls));
							FModelContextProtocolServer Server;
							const FString SessionId = TEXT("call-tool-distinct-name-session");
							FServerAccessor::AddInitializedSession(Server, SessionId);
							TSharedPtr<FJsonObject> Catalog;
							if (bToolSearch)
							{
								const TSharedRef<FJsonObject> DiscoveryArguments = MakeShared<FJsonObject>();
								DiscoveryArguments->SetArrayField(TEXT("toolset_names"), {MakeShared<FJsonValueString>(Toolset->Name)});
								DiscoveryArguments->SetBoolField(TEXT("include_schemas"), true);
								const TSharedRef<FJsonObject> DiscoveryParameters = MakeShared<FJsonObject>();
								DiscoveryParameters->SetStringField(TEXT("name"), DescribeToolsetsName);
								DiscoveryParameters->SetObjectField(TEXT("arguments"), DiscoveryArguments);
								const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(SendRequest(Server, SessionId, TEXT("tools/call"), DiscoveryParameters, Version), TEXT("text"));
								if (!TestEqual(TEXT("Toolset discovery returns one text block"), Blocks.Num(), 1)) { return; }
								Catalog = DescribedToolsetOf(ParseObject(Blocks[0]->GetStringField(TEXT("text"))), Toolset->Name);
							}
							else
							{
								const int32 SavedPageSize = PaginationPageSize;
								PaginationPageSize = 0;
								ON_SCOPE_EXIT { PaginationPageSize = SavedPageSize; };
								Catalog = SendRequest(Server, SessionId, TEXT("tools/list"), MakeShared<FJsonObject>(), Version);
							}
							if (!TestTrue(TEXT("Discovery returns a catalog"), Catalog.IsValid())) { return; }
							const TArray<TSharedPtr<FJsonValue>>* ListedTools = nullptr;
							if (!TestTrue(TEXT("Catalog has tools"), Catalog->TryGetArrayField(TEXT("tools"), ListedTools))) { return; }
							int32 PrimaryCount = 0;
							int32 SecondaryCount = 0;
							for (const TSharedPtr<FJsonValue>& ListedTool : *ListedTools)
							{
								const TSharedPtr<FJsonObject> Descriptor = ListedTool->AsObject();
								const FString ListedName = Descriptor->GetStringField(TEXT("name"));
								if (!ListedName.StartsWith(Toolset->Name + TEXT("."), ESearchCase::CaseSensitive)) { continue; }
								const bool bPrimary = ListedName.Equals(Toolset->Name + TEXT(".Result"), ESearchCase::CaseSensitive);
								if (bPrimary)
								{
									++PrimaryCount;
								}
								else
								{
									++SecondaryCount;
								}
								TestTrue(TEXT("Discovery keeps each advertised spelling"), bPrimary || (bCaseCollision && ListedName.Equals(AdditionalTool->GetStringField(TEXT("name")), ESearchCase::CaseSensitive)));
								TestEqual(TEXT("Discovery keeps each output schema"), Descriptor->HasField(TEXT("outputSchema")), bPrimary);
							}
							TestEqual(TEXT("Discovery lists the primary tool once"), PrimaryCount, 1);
							TestEqual(TEXT("Discovery keeps the case-distinct tool"), SecondaryCount, bCaseCollision ? 1 : 0);
							const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
							Arguments->SetStringField(TEXT("toolset_name"), Toolset->Name);
							Arguments->SetStringField(TEXT("tool_name"), Toolset->Name + TEXT(".") + SuppliedToolName);
							const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
							const FString EagerName = Toolset->Name + TEXT(".") + SuppliedToolName;
							Parameters->SetStringField(TEXT("name"), bToolSearch ? FString(CallToolName) : EagerName);
							Parameters->SetObjectField(TEXT("arguments"), bToolSearch ? Arguments : MakeShared<FJsonObject>());
							const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version, nullptr, bUnknownTool && !bToolSearch);
							FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
							if (TestEqual(TEXT("analytics count follows dispatch"), RecordedCalls.Num(), bUnknownTool ? 0 : 1) && !bUnknownTool)
							{
								const FAnalyticsEventAttribute* ToolHash = RecordedCalls[0].FindByPredicate([](const FAnalyticsEventAttribute& Attribute) { return Attribute.GetName() == TEXT("ToolNameHash"); });
								const FString QualifiedName = Toolset->Name + TEXT(".") + ExpectedToolName;
								if (TestNotNull(TEXT("tool hash exists"), ToolHash)) { TestEqualSensitive(TEXT("tool hash preserves case-distinct names"), ToolHash->GetValue(), LexToString(UE::ToolsetRegistry::Analytics::HashIdentifier(QualifiedName))); }
							}
							TestEqual(TEXT("dispatch selects only an exact tool"), Toolset->InvocationCount, bUnknownTool ? 0 : 1);
							if (!Result.IsValid()) { return; }
							if (bToolSearch || !bUnknownTool) { TestEqual(TEXT("unregistered names return an error"), Result->HasField(TEXT("isError")) && Result->GetBoolField(TEXT("isError")), bUnknownTool); }
							if (bUnknownTool) { return; }
							TestEqualSensitive(TEXT("dispatch preserves the exact advertised name"), Toolset->ReceivedToolName, ExpectedToolName);
							TestEqual(TEXT("the selected schema controls structured content"), Result->HasField(TEXT("structuredContent")), !bLowercaseTool);
							if (bLowercaseTool)
							{
								const TArray<TSharedPtr<FJsonObject>> TextBlocks = ContentBlocksOfType(Result, TEXT("text"));
								if (TestEqual(TEXT("the no-schema result has one text block"), TextBlocks.Num(), 1)) { TestEqual(TEXT("the no-schema result keeps its JSON text"), TextBlocks[0]->GetStringField(TEXT("text")), Toolset->JsonResult); }
							}
							else
							{
								const TSharedPtr<FJsonValue> ReturnValue = ResolvePointer(Result, TEXT("/structuredContent/returnValue"));
								if (TestTrue(TEXT("the declared schema supplies structured content"), ReturnValue.IsValid())) { TestEqual(TEXT("the structured result keeps its value"), ReturnValue->AsString(), TEXT("ok")); }
							}
						});
					}
				}
			}
		}


		for (const UE::ModelContextProtocol::EProtocolVersion Version : {UE::ModelContextProtocol::EProtocolVersion::Version2025_11_25, UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28})
		{
			It(FString::Printf(TEXT("keeps overlapping toolset schemas separate through protocol %s"), UE::ModelContextProtocol::ToString(Version)), [this, Version]
			{
				using namespace UE::ModelContextProtocol;
				UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
				const bool bPreviousToolSearch = Settings->bEnableToolSearch;
				const EProtocolVersion PreviousMaximumProtocolVersion = Settings->MaximumProtocolVersion;
				Settings->MaximumProtocolVersion = Version;
				Settings->bEnableToolSearch = true;
				OnToolSearchEnabledChanged().Broadcast();
				ON_SCOPE_EXIT { Settings->MaximumProtocolVersion = PreviousMaximumProtocolVersion; Settings->bEnableToolSearch = bPreviousToolSearch; OnToolSearchEnabledChanged().Broadcast(); };
				UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
				if (!Registry) { AddError(TEXT("registry exists")); return; }
				const TSharedRef<FOutputContractTestToolset> Parent = MakeShared<FOutputContractTestToolset>();
				Parent->Name = TEXT("McpCacheOwnerTest");
				const TSharedRef<FJsonObject> ForeignTool = MakeShared<FJsonObject>();
				ForeignTool->SetStringField(TEXT("name"), Parent->Name + TEXT(".Nested.Result"));
				ForeignTool->SetObjectField(TEXT("inputSchema"), MakeShared<FJsonObject>());
				Parent->AdditionalTools.Add(MakeShared<FJsonValueObject>(ForeignTool));
				const TSharedRef<FOutputContractTestToolset> Nested = MakeShared<FOutputContractTestToolset>();
				Nested->Name = Parent->Name + TEXT(".Nested");
				Nested->OutputSchema = MakeReturnValueOutputSchema(MakeStringSchema());
				Nested->JsonResult = TEXT("{\"returnValue\":\"ok\"}");
				if (!TestTrue(TEXT("parent toolset registers"), Registry->RegisterToolset(Parent))) { return; }
				ON_SCOPE_EXIT { Registry->UnregisterToolset(Parent); };
				if (!TestTrue(TEXT("nested toolset registers"), Registry->RegisterToolset(Nested))) { return; }
				ON_SCOPE_EXIT { Registry->UnregisterToolset(Nested); };
				FModelContextProtocolServer Server;
				const FString SessionId = TEXT("call-tool-cache-owner-session");
				FServerAccessor::AddInitializedSession(Server, SessionId);
				const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
				Arguments->SetStringField(TEXT("toolset_name"), Nested->Name);
				Arguments->SetStringField(TEXT("tool_name"), TEXT("Result"));
				const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
				Parameters->SetStringField(TEXT("name"), CallToolName);
				Parameters->SetObjectField(TEXT("arguments"), Arguments);
				const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version);
				TestEqual(TEXT("the parent toolset is not called"), Parent->InvocationCount, 0);
				TestEqual(TEXT("the nested toolset is called once"), Nested->InvocationCount, 1);
				TestEqualSensitive(TEXT("the nested name keeps its spelling"), Nested->ReceivedToolName, TEXT("Result"));
				if (!TestTrue(TEXT("the result exists"), Result.IsValid())) { return; }
				TestFalse(TEXT("the overlapping name succeeds"), Result->HasField(TEXT("isError")) && Result->GetBoolField(TEXT("isError")));
				const TSharedPtr<FJsonValue> ReturnValue = ResolvePointer(Result, TEXT("/structuredContent/returnValue"));
				if (TestTrue(TEXT("the nested output schema is used"), ReturnValue.IsValid())) { TestEqual(TEXT("the nested result is preserved"), ReturnValue->AsString(), TEXT("ok")); }
			});
		}

		for (const FString& SuppliedToolName : {FString(TEXT("Nested.Result")), FString(TEXT("McpCallToolNameTest.Nested.Result")), FString(TEXT("McpCallToolNameTest.McpCallToolNameTest.Nested.Result")), FString(TEXT("McpCallToolNameTest."))})
		{
			for (const UE::ModelContextProtocol::EProtocolVersion Version : {UE::ModelContextProtocol::EProtocolVersion::Version2025_11_25, UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28})
			{
				It(FString::Printf(TEXT("rejects invalid tool name %s through protocol %s"), *SuppliedToolName, UE::ModelContextProtocol::ToString(Version)), [this, SuppliedToolName, Version]
				{
					using namespace UE::ModelContextProtocol;
					UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
					const bool bPreviousToolSearch = Settings->bEnableToolSearch;
					const EProtocolVersion PreviousMaximumProtocolVersion = Settings->MaximumProtocolVersion;
					Settings->MaximumProtocolVersion = Version;
					Settings->bEnableToolSearch = true;
					OnToolSearchEnabledChanged().Broadcast();
					ON_SCOPE_EXIT { Settings->MaximumProtocolVersion = PreviousMaximumProtocolVersion; Settings->bEnableToolSearch = bPreviousToolSearch; OnToolSearchEnabledChanged().Broadcast(); };
					UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
					if (!Registry) { AddError(TEXT("registry exists")); return; }
					TArray<TSharedRef<FOutputContractTestToolset>> Toolsets;
					ON_SCOPE_EXIT { for (const TSharedRef<FOutputContractTestToolset>& Toolset : Toolsets) { Registry->UnregisterToolset(Toolset); } };
					for (const FString& ToolsetName : {FString(TEXT("McpCallToolNameTest")), FString(TEXT("McpCallToolNameTest.Nested")), FString(TEXT("McpCallToolNameTest.McpCallToolNameTest.Nested"))})
					{
						const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
						Toolset->Name = ToolsetName;
						Toolset->OutputSchema = MakeReturnValueOutputSchema(MakeStringSchema());
						Toolset->JsonResult = TEXT("{\"returnValue\":\"ok\"}");
						if (!TestTrue(TEXT("toolset registers"), Registry->RegisterToolset(Toolset))) { return; }
						Toolsets.Add(Toolset);
					}
					FModelContextProtocolServer Server;
					const FString SessionId = TEXT("call-tool-invalid-name-session");
					FServerAccessor::AddInitializedSession(Server, SessionId);
					const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
					Arguments->SetStringField(TEXT("toolset_name"), TEXT("McpCallToolNameTest"));
					Arguments->SetStringField(TEXT("tool_name"), SuppliedToolName);
					const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
					Parameters->SetStringField(TEXT("name"), CallToolName);
					Parameters->SetObjectField(TEXT("arguments"), Arguments);
					const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version);
					for (const TSharedRef<FOutputContractTestToolset>& Toolset : Toolsets)
					{
						TestEqual(FString::Printf(TEXT("toolset %s is not invoked"), *Toolset->Name), Toolset->InvocationCount, 0);
					}
					if (!Result.IsValid()) { return; }
					TestTrue(TEXT("invalid tool name returns an error"), Result->HasField(TEXT("isError")) && Result->GetBoolField(TEXT("isError")));
					const TArray<TSharedPtr<FJsonObject>> TextBlocks = ContentBlocksOfType(Result, TEXT("text"));
					if (TestEqual(TEXT("one error message exists"), TextBlocks.Num(), 1)) { TestTrue(TEXT("the error identifies the invalid tool name"), TextBlocks[0]->GetStringField(TEXT("text")).Contains(TEXT("Expected non-empty unqualified tool name"))); }
				});
			}
		}

		for (const bool bWrongCase : {false, true})
		{
			It(bWrongCase ? TEXT("reports a wrong-case toolset with the offered spelling") : TEXT("reports an unknown prefixed toolset without duplicating its name"), [this, bWrongCase]
			{
				using namespace UE::ModelContextProtocol;
				UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
				const bool bPrevious = Settings->bEnableToolSearch;
				Settings->bEnableToolSearch = true;
				OnToolSearchEnabledChanged().Broadcast();
				ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPrevious; OnToolSearchEnabledChanged().Broadcast(); };
				FModelContextProtocolServer Server;
				const FString SessionId = TEXT("call-tool-missing-session");
				FServerAccessor::AddInitializedSession(Server, SessionId);
				UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
				if (!TestNotNull(TEXT("Registry exists"), Registry)) { return; }
				const TSharedRef<FRebuildBurstTestToolset> Toolset = MakeShared<FRebuildBurstTestToolset>(TEXT("McpCallToolOfferedName"));
				if (!TestTrue(TEXT("Offered toolset registers"), Registry->RegisterToolset(Toolset))) { return; }
				ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
				const FString SuppliedName = bWrongCase ? Toolset->GetToolsetName().ToLower() : FString(TEXT("McpCallToolNameTest.Missing"));
				const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
				Arguments->SetStringField(TEXT("toolset_name"), SuppliedName);
				Arguments->SetStringField(TEXT("tool_name"), SuppliedName + TEXT(".Ping"));
				const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
				Parameters->SetStringField(TEXT("name"), CallToolName);
				Parameters->SetObjectField(TEXT("arguments"), Arguments);
				const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters);
				if (!Result.IsValid()) { return; }
				TestTrue(TEXT("unknown toolset returns an error"), Result->GetBoolField(TEXT("isError")));
				const TArray<TSharedPtr<FJsonObject>> TextBlocks = ContentBlocksOfType(Result, TEXT("text"));
				if (TestEqual(TEXT("one error message exists"), TextBlocks.Num(), 1))
				{
					const FString Message = TextBlocks[0]->GetStringField(TEXT("text"));
					const FString ExpectedPrefix = FString::Printf(TEXT("Toolset '%s' not found. Available toolsets: "), *SuppliedName);
					TestTrue(TEXT("The error identifies the rejected toolset"), Message.StartsWith(ExpectedPrefix, ESearchCase::CaseSensitive));
					TestTrue(TEXT("The error includes the exact offered spelling"), Message.RightChop(ExpectedPrefix.Len()).Contains(Toolset->GetToolsetName(), ESearchCase::CaseSensitive));
				}
			});
		}
	});

	Describe(TEXT("SchemaLessOwnership"), [this]
	{
		for (const bool bExternal : {false, true})
		{
			It(FString::Printf(TEXT("uses %s ownership for names absent from the schema"), bExternal ? TEXT("exact external") : TEXT("case-insensitive native")), [this, bExternal]
			{
				using namespace UE::ModelContextProtocol;
				UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
				const bool bPreviousToolSearch = Settings->bEnableToolSearch;
				Settings->bEnableToolSearch = true;
				OnToolSearchEnabledChanged().Broadcast();
				ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; OnToolSearchEnabledChanged().Broadcast(); };
				UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
				if (!Registry) { AddError(TEXT("Registry exists")); return; }
				const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
				Toolset->Name = TEXT("McpSchemaLessOwnership");
				Toolset->bAllowCaseDistinctNames = bExternal;
				const FString OwnedName = Toolset->Name + TEXT(".hidden");
				const FString VariantName = Toolset->Name + TEXT(".Hidden");
				Toolset->SchemaLessNames = {OwnedName};
				if (!TestTrue(TEXT("Provider registers"), Registry->RegisterToolset(Toolset))) { return; }
				ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
				const TSharedPtr<IModelContextProtocolTool> Describe = IModelContextProtocolModule::GetChecked().FindTool(DescribeToolsName);
				if (!TestTrue(TEXT("describe_tools exists"), Describe.IsValid())) { return; }
				for (const FString& Name : {OwnedName, VariantName})
				{
					const TSharedRef<FMockModelContextProtocolTool> Native = MakeShared<FMockModelContextProtocolTool>();
					Native->Name = Name;
					if (!TestTrue(TEXT("Native tool registers"), IModelContextProtocolModule::GetChecked().AddTool(Native))) { continue; }
					ON_SCOPE_EXIT { IModelContextProtocolModule::GetChecked().RemoveTool(Native); };
					const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
					Arguments->SetArrayField(TEXT("tool_names"), {MakeShared<FJsonValueString>(Name)});
					const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(Describe->Run(Arguments).JsonObject, TEXT("text"));
					if (!TestEqual(TEXT("Description returns one text block"), Blocks.Num(), 1)) { continue; }
					const TSharedPtr<FJsonObject> Answer = ParseObject(Blocks[0]->GetStringField(TEXT("text")));
					if (!TestTrue(TEXT("Description parses"), Answer.IsValid())) { continue; }
					const bool bFallbackAllowed = bExternal && Name.Equals(VariantName, ESearchCase::CaseSensitive);
					TestEqual(TEXT("Owned names cannot use native descriptor fallback"), Answer->GetObjectField(TEXT("tools"))->HasField(Name), bFallbackAllowed);
					TestEqual(TEXT("Only a distinct external name avoids the ownership error"), Answer->GetObjectField(TEXT("errors"))->HasField(Name), !bFallbackAllowed);
				}
			});
		}
	});

	Describe(TEXT("LocalCaseCollisionRefresh"), [this]
	{
		for (const bool bToolSearch : {false, true})
		{
			It(FString::Printf(TEXT("withdraws a case-colliding local catalog in %s"), bToolSearch ? TEXT("search mode") : TEXT("eager mode")), [this, bToolSearch]
			{
				using namespace UE::ModelContextProtocol;
				UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
				const bool bPreviousToolSearch = Settings->bEnableToolSearch;
				Settings->bEnableToolSearch = bToolSearch;
				OnToolSearchEnabledChanged().Broadcast();
				ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; OnToolSearchEnabledChanged().Broadcast(); };
				UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
				if (!TestNotNull(TEXT("Registry exists"), Registry)) { return; }
				const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
				Toolset->Name = TEXT("McpLocalCaseCollisionRefresh");
				Toolset->bAllowCaseDistinctNames = false;
				Toolset->JsonResult = TEXT("{}");
				if (!TestTrue(TEXT("Original catalog registers"), Registry->RegisterToolset(Toolset))) { return; }
				ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
				FModelContextProtocolServer Server;
				const FString SessionId = TEXT("local-case-collision-refresh");
				FServerAccessor::AddInitializedSession(Server, SessionId);
				const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
				if (bToolSearch)
				{
					Arguments->SetStringField(TEXT("toolset_name"), Toolset->Name);
					Arguments->SetStringField(TEXT("tool_name"), TEXT("Result"));
				}
				const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
				Parameters->SetStringField(TEXT("name"), bToolSearch ? FString(CallToolName) : Toolset->Name + TEXT(".Result"));
				Parameters->SetObjectField(TEXT("arguments"), Arguments);
				SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, EProtocolVersion::Version2025_11_25);
				TestEqual(TEXT("Original exact name executes"), Toolset->InvocationCount, 1);
				const TSharedRef<FJsonObject> Collision = MakeShared<FJsonObject>();
				Collision->SetStringField(TEXT("name"), Toolset->Name + TEXT(".result"));
				Collision->SetObjectField(TEXT("inputSchema"), ParseObject(TEXT("{\"type\":\"object\"}")));
				Toolset->AdditionalTools.Add(MakeShared<FJsonValueObject>(Collision));
#if !NO_LOGGING
				const FLogCategoryBase* LogCategory = FLogSuppressionInterface::Get().FindCategory(FName(TEXT("LogToolsetRegistry")));
				if (!TestNotNull(TEXT("Registry log category exists"), LogCategory)) { return; }
				FLogScopedVerbosityOverride VerbosityOverride(const_cast<FLogCategoryBase*>(LogCategory), ELogVerbosity::Error);
				AddExpectedMessage(TEXT("Local tool names must be unique ignoring case"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
#endif
				Registry->RefreshToolset(Toolset);
				TestFalse(TEXT("Registry disables the case-colliding catalog"), Registry->Find(Toolset->Name).IsValid());
				SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, EProtocolVersion::Version2025_11_25, nullptr, !bToolSearch);
				TestEqual(TEXT("A case-colliding catalog cannot execute"), Toolset->InvocationCount, 1);
				Toolset->AdditionalTools.Reset();
				Registry->RefreshToolset(Toolset);
				SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, EProtocolVersion::Version2025_11_25);
				TestEqual(TEXT("A valid refresh restores dispatch"), Toolset->InvocationCount, 2);
			});
		}
	});

	Describe(TEXT("CaseSensitiveDescriptorOwnership"), [this]
	{
		for (const bool bToolSearch : {false, true})
		{
			It(FString::Printf(TEXT("keeps a direct MCP tool with a case-distinct registry name in %s"), bToolSearch ? TEXT("search mode") : TEXT("eager mode")), [this, bToolSearch]
			{
				using namespace UE::ModelContextProtocol;
				UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
				const bool bPreviousToolSearch = Settings->bEnableToolSearch;
				Settings->bEnableToolSearch = bToolSearch;
				OnToolSearchEnabledChanged().Broadcast();
				ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; OnToolSearchEnabledChanged().Broadcast(); };
				UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
				if (!Registry) { AddError(TEXT("Registry exists")); return; }
				const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
				Toolset->Name = TEXT("McpCaseSensitiveDescriptorOwnership");
				Toolset->bAllowCaseDistinctNames = false;
				if (!TestTrue(TEXT("Provider registers"), Registry->RegisterToolset(Toolset))) { return; }
				ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
				const TSharedRef<FMockModelContextProtocolTool> Native = MakeShared<FMockModelContextProtocolTool>();
				Native->Name = Toolset->Name + TEXT(".result");
				TestFalse(TEXT("Provider does not claim the case-distinct MCP name"), Toolset->HasRegisteredToolName(Native->Name));
				IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
				if (!TestTrue(TEXT("Native tool registers"), Module.AddTool(Native))) { return; }
				ON_SCOPE_EXIT { Module.RemoveTool(Native); };
				FModelContextProtocolServer Server;
				const FString SessionId = TEXT("case-sensitive-descriptor-ownership");
				FServerAccessor::AddInitializedSession(Server, SessionId);
				if (bToolSearch)
				{
					const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
					Arguments->SetArrayField(TEXT("tool_names"), {MakeShared<FJsonValueString>(Native->Name)});
					const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
					Parameters->SetStringField(TEXT("name"), DescribeToolsName);
					Parameters->SetObjectField(TEXT("arguments"), Arguments);
					const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, EProtocolVersion::Version2025_11_25), TEXT("text"));
					if (!TestEqual(TEXT("Native description returns one text block"), Blocks.Num(), 1)) { return; }
					const TSharedPtr<FJsonObject> Description = ParseObject(Blocks[0]->GetStringField(TEXT("text")));
					TestEqual(TEXT("Native description has no errors"), Description->GetObjectField(TEXT("errors"))->Values.Num(), 0);
					const TSharedPtr<FJsonObject>* Descriptor = nullptr;
					if (TestTrue(TEXT("Native descriptor remains available"), Description->GetObjectField(TEXT("tools"))->TryGetObjectField(Native->Name, Descriptor)))
					{
						TestEqualSensitive(TEXT("Description comes from the direct MCP tool"), (*Descriptor)->GetStringField(TEXT("description")), Native->Description);
					}
				}
				const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
				if (bToolSearch) { Arguments->SetStringField(TEXT("tool_name"), Native->Name); }
				const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
				Parameters->SetStringField(TEXT("name"), bToolSearch ? FString(CallToolName) : Native->Name);
				Parameters->SetObjectField(TEXT("arguments"), Arguments);
				SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, EProtocolVersion::Version2025_11_25);
				TestTrue(TEXT("Native tool remains callable"), Native->bRunCalled);
			});
		}
	});

	Describe(TEXT("ExactRegistryDispatch"), [this]
	{
		for (const bool bToolSearch : {false, true})
		{
			for (const bool bBareToolName : {false, true})
			{
				It(FString::Printf(TEXT("rejects external aliases before and after catalog changes with %s names in %s"), bBareToolName ? TEXT("bare") : TEXT("qualified"), bToolSearch ? TEXT("search mode") : TEXT("eager mode")), [this, bToolSearch, bBareToolName]
				{
					UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
					const bool bPreviousToolSearch = Settings->bEnableToolSearch;
					Settings->bEnableToolSearch = bToolSearch;
					UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
					ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast(); };
					UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
					if (!TestNotNull(TEXT("Registry exists"), Registry)) { return; }
					const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
#if !NO_LOGGING
					const FLogCategoryBase* LogCategory = FLogSuppressionInterface::Get().FindCategory(FName(TEXT("LogToolsetRegistry")));
					if (!TestNotNull(TEXT("Toolset registry log category exists"), LogCategory)) { return; }
					FLogScopedVerbosityOverride VerbosityOverride(const_cast<FLogCategoryBase*>(LogCategory), ELogVerbosity::Error);
#endif
					Toolset->Name = TEXT("McpExactRegistryTest");
					Toolset->bBareToolName = bBareToolName;
					Toolset->JsonResult = TEXT("{}");
					if (!TestTrue(TEXT("External toolset registers"), Registry->RegisterToolset(Toolset))) { return; }
					ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
					for (const bool bIncludeVariant : {false, true, false})
					{
						Toolset->AdditionalTools.Reset();
						if (bIncludeVariant)
						{
							const TSharedRef<FJsonObject> Variant = MakeShared<FJsonObject>();
							Variant->SetStringField(TEXT("name"), bBareToolName ? TEXT("result") : Toolset->Name + TEXT(".result"));
							Variant->SetObjectField(TEXT("inputSchema"), ParseObject(TEXT("{\"type\":\"object\"}")));
							Variant->SetObjectField(TEXT("annotations"), ParseObject(TEXT("{\"accessMode\":\"write\"}")));
							Toolset->AdditionalTools.Add(MakeShared<FJsonValueObject>(Variant));
						}
						Registry->RefreshToolset(Toolset);
						for (const FString& Name : {Toolset->Name + TEXT(".Result"), Toolset->Name + TEXT(".result"), Toolset->Name + TEXT(".RESULT"), Toolset->Name.ToLower() + TEXT(".Result")})
						{
							const bool bAdvertised = Name.Equals(Toolset->Name + TEXT(".Result"), ESearchCase::CaseSensitive) || (bIncludeVariant && Name.Equals(Toolset->Name + TEXT(".result"), ESearchCase::CaseSensitive));
							const TSharedPtr<const FJsonObject> Annotations = Registry->FindToolAnnotations(Name);
							TestEqual(TEXT("Only exact advertised names have annotations"), Annotations.IsValid(), bAdvertised);
							if (Annotations.IsValid() && bAdvertised)
							{
								TestEqualSensitive(TEXT("Annotations belong to the exact tool"), Annotations->GetStringField(TEXT("accessMode")), Name.EndsWith(TEXT(".Result"), ESearchCase::CaseSensitive) ? TEXT("read") : TEXT("write"));
							}
							const int32 PreviousCount = Toolset->InvocationCount;
#if !NO_LOGGING
							if (Name.StartsWith(Toolset->Name.ToLower() + TEXT("."), ESearchCase::CaseSensitive))
							{
								AddExpectedMessage(TEXT("not found"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
							}
#endif
							const TValueOrError<FString, FString> Result = Registry->ExecuteTool(Name, TEXT("{}")).Consume();
							TestEqual(TEXT("Registry dispatch accepts only exact advertised names"), Result.HasValue(), bAdvertised);
							TestEqual(TEXT("Rejected aliases never reach the provider"), Toolset->InvocationCount, PreviousCount + (bAdvertised ? 1 : 0));
							if (bAdvertised) { TestEqualSensitive(TEXT("Provider receives the requested spelling"), Toolset->ReceivedToolName, Name.RightChop(Toolset->Name.Len() + 1)); }
						}
					}
				});
			}
		}
	});

	Describe(TEXT("CaseOnlyProviderReplacement"), [this]
	{
		for (const bool bToolSearch : {false, true})
		{
			for (const UE::ModelContextProtocol::EProtocolVersion Version : {UE::ModelContextProtocol::EProtocolVersion::Version2025_11_25, UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28})
			{
				It(FString::Printf(TEXT("removes the stored spelling and schema through %s protocol %s"), bToolSearch ? TEXT("search mode") : TEXT("eager mode"), UE::ModelContextProtocol::ToString(Version)), [this, bToolSearch, Version]
				{
					using namespace UE::ModelContextProtocol;
					UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
					const bool bPreviousToolSearch = Settings->bEnableToolSearch;
					const EProtocolVersion PreviousVersion = Settings->MaximumProtocolVersion;
					Settings->bEnableToolSearch = bToolSearch;
					Settings->MaximumProtocolVersion = Version;
					OnToolSearchEnabledChanged().Broadcast();
					ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; Settings->MaximumProtocolVersion = PreviousVersion; OnToolSearchEnabledChanged().Broadcast(); };
					UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
					if (!TestNotNull(TEXT("Registry exists"), Registry)) { return; }
					const TSharedRef<FOutputContractTestToolset> Original = MakeShared<FOutputContractTestToolset>();
					Original->Name = TEXT("McpCaseReplacementTest");
					Original->OutputSchema = MakeReturnValueOutputSchema(MakeStringSchema());
					Original->JsonResult = TEXT("{\"returnValue\":\"original\"}");
					if (!TestTrue(TEXT("Original provider registers"), Registry->RegisterToolset(Original))) { return; }
					const TSharedRef<FOutputContractTestToolset> Replacement = MakeShared<FOutputContractTestToolset>();
					Replacement->Name = Original->Name.ToLower();
					Replacement->OutputSchema = MakeReturnValueOutputSchema(ParseObject(TEXT("{\"type\":\"integer\"}")).ToSharedRef());
					Replacement->JsonResult = TEXT("{\"returnValue\":17}");
					ON_SCOPE_EXIT { if (Registry->FindRegistered(Replacement->Name).IsValid()) { Registry->UnregisterToolset(Replacement); } };
					FModelContextProtocolServer Server;
					const FString SessionId = TEXT("case-replacement-session");
					FServerAccessor::AddInitializedSession(Server, SessionId);
					const FString OriginalName = Original->Name + TEXT(".Result");
					const FString ReplacementName = Replacement->Name + TEXT(".Result");
					const auto Call = [this, &Server, &SessionId, bToolSearch, Version](const FString& Name, bool bMissing)
					{
						const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
						if (bToolSearch)
						{
							int32 Separator = INDEX_NONE;
							Name.FindLastChar(TEXT('.'), Separator);
							Arguments->SetStringField(TEXT("toolset_name"), Name.Left(Separator));
							Arguments->SetStringField(TEXT("tool_name"), Name);
						}
						const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
						Parameters->SetStringField(TEXT("name"), bToolSearch ? FString(CallToolName) : Name);
						Parameters->SetObjectField(TEXT("arguments"), Arguments);
						const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version, nullptr, bMissing && !bToolSearch);
						if (Result.IsValid() && (bToolSearch || !bMissing)) { TestEqual(TEXT("Only current exact names execute"), Result->HasField(TEXT("isError")) && Result->GetBoolField(TEXT("isError")), bMissing); }
						return Result;
					};
					Call(OriginalName, false);
					Original->bValid = false;
					if (!TestTrue(TEXT("Case-only replacement registers"), Registry->RegisterToolset(Replacement))) { return; }
					TestFalse(TEXT("Old eager adapter is removed"), IModelContextProtocolModule::GetChecked().FindTool(OriginalName).IsValid());
					Call(OriginalName, true);
					TestEqual(TEXT("Old spelling does not reach the replacement"), Replacement->InvocationCount, 0);
					const TSharedPtr<FJsonObject> ReplacementResult = Call(ReplacementName, false);
					if (TestTrue(TEXT("Replacement call returns a result"), ReplacementResult.IsValid()))
					{
						const TSharedPtr<FJsonObject>* Structured = nullptr;
						if (TestTrue(TEXT("Replacement uses its output schema"), ReplacementResult->TryGetObjectField(TEXT("structuredContent"), Structured)))
						{
							TestEqual(TEXT("Replacement returns its integer result"), (*Structured)->GetIntegerField(TEXT("returnValue")), 17);
						}
					}
					TSharedPtr<FJsonObject> Catalog;
					if (bToolSearch)
					{
						const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
						Arguments->SetArrayField(TEXT("tool_names"), {MakeShared<FJsonValueString>(OriginalName), MakeShared<FJsonValueString>(ReplacementName)});
						Arguments->SetBoolField(TEXT("include_schemas"), true);
						const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
						Parameters->SetStringField(TEXT("name"), DescribeToolsName);
						Parameters->SetObjectField(TEXT("arguments"), Arguments);
						const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version), TEXT("text"));
						if (!TestEqual(TEXT("Search discovery returns one text block"), Blocks.Num(), 1)) { return; }
						const TSharedPtr<FJsonObject> Description = ParseObject(Blocks[0]->GetStringField(TEXT("text")));
						TestTrue(TEXT("Search discovery rejects the old spelling"), Description->GetObjectField(TEXT("errors"))->HasField(OriginalName));
						TArray<TSharedPtr<FJsonValue>> Descriptors;
						Description->GetObjectField(TEXT("tools"))->Values.GenerateValueArray(Descriptors);
						Catalog = MakeShared<FJsonObject>();
						Catalog->SetArrayField(TEXT("tools"), MoveTemp(Descriptors));
					}
					else
					{
						const int32 PreviousPageSize = PaginationPageSize;
						PaginationPageSize = 0;
						ON_SCOPE_EXIT { PaginationPageSize = PreviousPageSize; };
						Catalog = SendRequest(Server, SessionId, TEXT("tools/list"), MakeShared<FJsonObject>(), Version);
					}
					const TArray<TSharedPtr<FJsonValue>>* Tools = nullptr;
					if (!Catalog.IsValid() || !Catalog->TryGetArrayField(TEXT("tools"), Tools) || Tools == nullptr)
					{
						AddError(TEXT("Discovery returns tools"));
						return;
					}
					bool bFoundReplacement = false;
					for (const TSharedPtr<FJsonValue>& Tool : *Tools)
					{
						const TSharedPtr<FJsonObject> Descriptor = Tool->AsObject();
						const FString Name = Descriptor->GetStringField(TEXT("name"));
						TestFalse(TEXT("Discovery removes the old spelling"), Name.Equals(OriginalName, ESearchCase::CaseSensitive));
						if (Name.Equals(ReplacementName, ESearchCase::CaseSensitive))
						{
							bFoundReplacement = true;
							TestEqualSensitive(TEXT("Discovery uses the replacement schema"), Descriptor->GetObjectField(TEXT("outputSchema"))->GetObjectField(TEXT("properties"))->GetObjectField(TEXT("returnValue"))->GetStringField(TEXT("type")), TEXT("integer"));
						}
					}
					TestTrue(TEXT("Discovery includes the replacement"), bFoundReplacement);
					TestTrue(TEXT("Removal through the old spelling removes the registered provider"), Registry->UnregisterToolset(Original));
					TestFalse(TEXT("Replacement eager adapter is removed"), IModelContextProtocolModule::GetChecked().FindTool(ReplacementName).IsValid());
					const int32 PreviousCount = Replacement->InvocationCount;
					Call(OriginalName, true);
					Call(ReplacementName, true);
					TestEqual(TEXT("Removed names do not dispatch"), Replacement->InvocationCount, PreviousCount);
				});
			}
		}
	});

	Describe(TEXT("CatalogReplacement"), [this]
	{
		for (const bool bToolSearch : {false, true})
		{
			for (const UE::ModelContextProtocol::EProtocolVersion Version : {UE::ModelContextProtocol::EProtocolVersion::Version2025_11_25, UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28})
			{
				It(FString::Printf(TEXT("updates names and output schemas through %s protocol %s"), bToolSearch ? TEXT("ownerless search") : TEXT("eager refresh"), UE::ModelContextProtocol::ToString(Version)), [this, bToolSearch, Version]
				{
					using namespace UE::ModelContextProtocol;
					UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
					const bool bPreviousToolSearch = Settings->bEnableToolSearch;
					const EProtocolVersion PreviousMaximumProtocolVersion = Settings->MaximumProtocolVersion;
					Settings->MaximumProtocolVersion = Version;
					Settings->bEnableToolSearch = bToolSearch;
					OnToolSearchEnabledChanged().Broadcast();
					ON_SCOPE_EXIT { Settings->MaximumProtocolVersion = PreviousMaximumProtocolVersion; Settings->bEnableToolSearch = bPreviousToolSearch; OnToolSearchEnabledChanged().Broadcast(); };
					UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
					if (!Registry) { AddError(TEXT("registry exists")); return; }
					const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
					Toolset->Name = TEXT("McpCatalogReplacementTest");
					Toolset->JsonResult = TEXT("{\"returnValue\":\"ok\"}");
					const auto MakeCatalog = [&Toolset](bool bReplaced)
					{
						const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
						Schema->SetStringField(TEXT("name"), Toolset->Name);
						TArray<TSharedPtr<FJsonValue>> Tools;
						for (const FString& Name : {FString(TEXT("Read")), FString(TEXT("read")), FString(bReplaced ? TEXT("Added") : TEXT("Removed"))})
						{
							const TSharedRef<FJsonObject> Tool = MakeShared<FJsonObject>();
							Tool->SetStringField(TEXT("name"), Toolset->Name + TEXT(".") + Name);
							Tool->SetObjectField(TEXT("inputSchema"), ParseObject(TEXT("{\"type\":\"object\"}")));
							if (Name.Equals(bReplaced ? TEXT("read") : TEXT("Read"), ESearchCase::CaseSensitive))
							{
								Tool->SetObjectField(TEXT("outputSchema"), MakeReturnValueOutputSchema(MakeStringSchema()));
							}
							Tools.Add(MakeShared<FJsonValueObject>(Tool));
						}
						if (bReplaced)
						{
							const TSharedRef<FJsonObject> BlockedTool = MakeShared<FJsonObject>();
							BlockedTool->SetStringField(TEXT("name"), Toolset->Name + TEXT(".Delete"));
							BlockedTool->SetObjectField(TEXT("inputSchema"), ParseObject(TEXT("{\"type\":\"object\"}")));
							Tools.Add(MakeShared<FJsonValueObject>(BlockedTool));
						}
						Schema->SetArrayField(TEXT("tools"), MoveTemp(Tools));
						return UE::ToolsetRegistry::FToolsetJsonSchema(Schema);
					};
					Toolset->CatalogOverride = MakeCatalog(false);
					if (!TestTrue(TEXT("toolset registers"), Registry->RegisterToolset(Toolset))) { return; }
					ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
					Toolset->SetNameFilters({TEXT("/Delete$/")}, {});
					FModelContextProtocolServer Server;
					const FString SessionId = TEXT("catalog-replacement-session");
					FServerAccessor::AddInitializedSession(Server, SessionId);
					const auto Call = [this, &Server, &SessionId, &Toolset, bToolSearch, Version](const FString& Name, bool bMissing, bool bStructured, bool bToolsetUnavailable = false)
					{
						const int32 PreviousCount = Toolset->InvocationCount;
						const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
						if (bToolSearch)
						{
							Arguments->SetStringField(TEXT("toolset_name"), Toolset->Name);
							Arguments->SetStringField(TEXT("tool_name"), Name);
						}
						const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
						Parameters->SetStringField(TEXT("name"), bToolSearch ? FString(CallToolName) : Toolset->Name + TEXT(".") + Name);
						Parameters->SetObjectField(TEXT("arguments"), Arguments);
						const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version, nullptr, bMissing && !bToolSearch);
						TestEqual(TEXT("only advertised names dispatch"), Toolset->InvocationCount, PreviousCount + (bMissing ? 0 : 1));
						if (!Result.IsValid()) { return; }
						if (bMissing)
						{
							if (bToolSearch)
							{
								TestTrue(TEXT("missing name returns a tool error"), Result->HasField(TEXT("isError")) && Result->GetBoolField(TEXT("isError")));
								const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(Result, TEXT("text"));
								if (TestEqual(TEXT("missing name returns one error"), Blocks.Num(), 1))
								{
									const FString Error = Blocks[0]->GetStringField(TEXT("text"));
									if (bToolsetUnavailable)
									{
										const FString ExpectedPrefix = FString::Printf(TEXT("Toolset '%s' not found. Available toolsets: "), *Toolset->Name);
										TestTrue(TEXT("error identifies the unavailable toolset"), Error.StartsWith(ExpectedPrefix, ESearchCase::CaseSensitive));
									}
									else
									{
										TestEqualSensitive(TEXT("error identifies the missing tool"), Error, FString::Printf(TEXT("Tool '%s' not found"), *Name));
									}
								}
							}
							else
							{
								TestEqualSensitive(TEXT("error identifies the missing tool"), Result->GetStringField(TEXT("message")), TEXT("Unknown tool: ") + Toolset->Name + TEXT(".") + Name);
							}
							return;
						}
						TestFalse(TEXT("current tool succeeds"), Result->HasField(TEXT("isError")) && Result->GetBoolField(TEXT("isError")));
						TestEqualSensitive(TEXT("dispatch preserves the exact name"), Toolset->ReceivedToolName, Name);
						TestEqual(TEXT("output uses the current schema"), Result->HasField(TEXT("structuredContent")), bStructured);
						if (bStructured)
						{
							const TSharedPtr<FJsonValue> Value = ResolvePointer(Result, TEXT("/structuredContent/returnValue"));
							if (TestTrue(TEXT("structured return value exists"), Value.IsValid())) { TestEqualSensitive(TEXT("structured return value is preserved"), Value->AsString(), TEXT("ok")); }
						}
					};
					Call(TEXT("Read"), false, true);
					Call(TEXT("read"), false, false);
					Call(TEXT("Removed"), false, false);
					Toolset->CatalogOverride = MakeCatalog(true);
					if (!bToolSearch) { IModelContextProtocolModule::GetChecked().OnRefreshTools().Broadcast(); }
					Call(TEXT("Delete"), true, false);
					TSharedPtr<FJsonObject> Catalog;
					if (bToolSearch)
					{
						const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
						Arguments->SetArrayField(TEXT("toolset_names"), {MakeShared<FJsonValueString>(Toolset->Name)});
						Arguments->SetBoolField(TEXT("include_schemas"), true);
						const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
						Parameters->SetStringField(TEXT("name"), DescribeToolsetsName);
						Parameters->SetObjectField(TEXT("arguments"), Arguments);
						const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version), TEXT("text"));
						if (!TestEqual(TEXT("discovery returns one text block"), Blocks.Num(), 1)) { return; }
						Catalog = DescribedToolsetOf(ParseObject(Blocks[0]->GetStringField(TEXT("text"))), Toolset->Name);
					}
					else
					{
						const int32 SavedPageSize = PaginationPageSize;
						PaginationPageSize = 0;
						ON_SCOPE_EXIT { PaginationPageSize = SavedPageSize; };
						Catalog = SendRequest(Server, SessionId, TEXT("tools/list"), MakeShared<FJsonObject>(), Version);
					}
					const TArray<TSharedPtr<FJsonValue>>* Tools = nullptr;
					if (!Catalog.IsValid() || !Catalog->TryGetArrayField(TEXT("tools"), Tools) || Tools == nullptr)
					{
						AddError(TEXT("replacement catalog is discoverable"));
						return;
					}
					int32 ToolCount = 0;
					TArray<FString> DiscoveredNames;
					for (const TSharedPtr<FJsonValue>& Tool : *Tools)
					{
						const TSharedPtr<FJsonObject> Descriptor = Tool->AsObject();
						const FString Name = Descriptor->GetStringField(TEXT("name"));
						if (!Name.StartsWith(Toolset->Name + TEXT("."), ESearchCase::CaseSensitive)) { continue; }
						++ToolCount;
						DiscoveredNames.Add(Name);
						TestTrue(TEXT("discovery has only current exact names"), Name.Equals(Toolset->Name + TEXT(".Read"), ESearchCase::CaseSensitive) || Name.Equals(Toolset->Name + TEXT(".read"), ESearchCase::CaseSensitive) || Name.Equals(Toolset->Name + TEXT(".Added"), ESearchCase::CaseSensitive));
						TestEqual(TEXT("discovery has the current output schema"), Descriptor->HasField(TEXT("outputSchema")), Name.Equals(Toolset->Name + TEXT(".read"), ESearchCase::CaseSensitive));
					}
					TestEqual(TEXT("replacement contains all three tools"), ToolCount, 3);
					for (const FString& Expected : {Toolset->Name + TEXT(".Read"), Toolset->Name + TEXT(".read"), Toolset->Name + TEXT(".Added")})
					{
						TestEqual(TEXT("Each current exact name appears once"), DiscoveredNames.FilterByPredicate([&Expected](const FString& Actual) { return Actual.Equals(Expected, ESearchCase::CaseSensitive); }).Num(), 1);
					}
					Call(TEXT("Added"), false, false);
					Call(TEXT("Removed"), true, false);
					Call(TEXT("Read"), false, false);
					Call(TEXT("read"), false, true);
					Call(TEXT("READ"), true, false);
					Toolset->CatalogOverride = UE::ToolsetRegistry::FToolsetJsonSchema();
					if (!bToolSearch) { IModelContextProtocolModule::GetChecked().OnRefreshTools().Broadcast(); }
					Call(TEXT("read"), true, false, true);
					Toolset->CatalogOverride = MakeCatalog(false);
					if (!bToolSearch) { IModelContextProtocolModule::GetChecked().OnRefreshTools().Broadcast(); }
					Call(TEXT("Read"), false, true);
					Call(TEXT("Added"), true, false);
				});
			}
		}
	});

	Describe(TEXT("metatool schema discovery"), [this]
	{
		It(TEXT("uses schema parameters and preserves source schemas"), [this]
		{
			using namespace UE::ModelContextProtocol;
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPrevious = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = true;
			OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPrevious; OnToolSearchEnabledChanged().Broadcast(); };
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("registry exists"), Registry))
			{
				return;
			}
			const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
			Toolset->OutputSchema = MakeReturnValueOutputSchema(MakeStringSchema());
			if (!TestTrue(TEXT("toolset registers"), Registry->RegisterToolset(Toolset)))
			{
				return;
			}
			ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
			const TSharedPtr<IModelContextProtocolTool> Tool = IModelContextProtocolModule::GetChecked().FindTool(DescribeToolsetsName);
			if (!TestTrue(TEXT("describe_toolsets exists"), Tool.IsValid()))
			{
				return;
			}
			const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
			Arguments->SetArrayField(TEXT("toolset_names"), {MakeShared<FJsonValueString>(Toolset->GetToolsetName())});
			for (const int32 IncludeSchemasOption : {-1, 0, 1, 0, -1})
			{
				Arguments->RemoveField(TEXT("include_schemas"));
				if (IncludeSchemasOption >= 0)
				{
					Arguments->SetBoolField(TEXT("include_schemas"), IncludeSchemasOption == 1);
				}
				const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(Tool->Run(Arguments).JsonObject, TEXT("text"));
				if (!TestEqual(TEXT("one text response"), Blocks.Num(), 1))
				{
					return;
				}
				const TSharedPtr<FJsonObject> Answer = ParseObject(Blocks[0]->GetStringField(TEXT("text")));
				const TSharedPtr<FJsonObject> Schema = DescribedToolsetOf(Answer, Toolset->GetToolsetName());
				if (!TestTrue(TEXT("toolset remains available"), Schema.IsValid()))
				{
					return;
				}
				const TSharedPtr<FJsonObject> Descriptor = Schema->GetArrayField(TEXT("tools"))[0]->AsObject();
				const bool bExpected = IncludeSchemasOption == 1;
				TestEqual(TEXT("input schema follows the current request"), Descriptor->HasField(TEXT("inputSchema")), bExpected);
				TestEqual(TEXT("output schema follows the current request"), Descriptor->HasField(TEXT("outputSchema")), bExpected);
				TestEqual(TEXT("description is preserved"), Descriptor->GetStringField(TEXT("description")), Toolset->GetToolsetDescription());
				TestTrue(TEXT("annotations are preserved"), Descriptor->HasField(TEXT("annotations")));
			}
			const TSharedPtr<FJsonObject> Source = Toolset->GetJsonSchema().GetJsonObject()->GetArrayField(TEXT("tools"))[0]->AsObject();
			TestTrue(TEXT("shared input schema remains"), Source->HasField(TEXT("inputSchema")));
			TestTrue(TEXT("shared output schema remains"), Source->GetObjectField(TEXT("outputSchema")) == Toolset->OutputSchema);
			TestTrue(TEXT("raw output schema keeps returnValue"), Toolset->OutputSchema->GetObjectField(TEXT("properties"))->HasField(TEXT("returnValue")));
		});

		It(TEXT("rejects non-Boolean schema overrides"), [this]
		{
			using namespace UE::ModelContextProtocol;
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPrevious = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = true;
			OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPrevious; OnToolSearchEnabledChanged().Broadcast(); };
			const TSharedPtr<IModelContextProtocolTool> Tool = IModelContextProtocolModule::GetChecked().FindTool(DescribeToolsetsName);
			if (!TestTrue(TEXT("describe_toolsets exists"), Tool.IsValid()))
			{
				return;
			}
			for (const TCHAR* Json : {TEXT("null"), TEXT("0"), TEXT("1"), TEXT("\"true\""), TEXT("[]"), TEXT("{}")})
			{
				const TSharedPtr<FJsonObject> Arguments = ParseObject(FString::Printf(TEXT("{\"toolset_names\":[\"unknown\"],\"include_schemas\":%s}"), Json));
				TestTrue(FString::Printf(TEXT("rejects %s"), Json), Tool->Run(Arguments).JsonObject->GetBoolField(TEXT("isError")));
			}
		});

		It(TEXT("bounds schema reads by unique toolset names in batches"), [this]
		{
			using namespace UE::ModelContextProtocol;
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPrevious = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = true;
			OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPrevious; OnToolSearchEnabledChanged().Broadcast(); };
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("registry exists"), Registry))
			{
				return;
			}
			const TSharedRef<FOutputContractTestToolset> First = MakeShared<FOutputContractTestToolset>();
			const TSharedRef<FOutputContractTestToolset> Second = MakeShared<FOutputContractTestToolset>();
			Second->Name = TEXT("McpOtherBatchTest");
			if (!TestTrue(TEXT("first toolset registers"), Registry->RegisterToolset(First)))
			{
				return;
			}
			ON_SCOPE_EXIT { Registry->UnregisterToolset(First); };
			if (!TestTrue(TEXT("second toolset registers"), Registry->RegisterToolset(Second)))
			{
				return;
			}
			ON_SCOPE_EXIT { Registry->UnregisterToolset(Second); };
			const TSharedPtr<IModelContextProtocolTool> Tool = IModelContextProtocolModule::GetChecked().FindTool(DescribeToolsetsName);
			if (!TestTrue(TEXT("describe_toolsets exists"), Tool.IsValid()))
			{
				return;
			}
			const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
			Arguments->SetArrayField(TEXT("toolset_names"), {MakeShared<FJsonValueString>(First->Name), MakeShared<FJsonValueString>(Second->Name), MakeShared<FJsonValueString>(First->Name), MakeShared<FJsonValueString>(TEXT("unknown"))});
			Arguments->SetBoolField(TEXT("include_schemas"), true);
			const int32 FirstReadsBefore = First->SchemaReadCount;
			const int32 SecondReadsBefore = Second->SchemaReadCount;
			const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(Tool->Run(Arguments).JsonObject, TEXT("text"));
			TestEqual(TEXT("duplicate toolset shares lookup, discovery, and available-name reads"), First->SchemaReadCount - FirstReadsBefore, 3);
			TestEqual(TEXT("other toolset has the same bounded reads"), Second->SchemaReadCount - SecondReadsBefore, 3);
			if (!TestEqual(TEXT("one batch response"), Blocks.Num(), 1))
			{
				return;
			}
			const TSharedPtr<FJsonObject> Answer = ParseObject(Blocks[0]->GetStringField(TEXT("text")));
			if (!TestTrue(TEXT("batch response parses"), Answer.IsValid()))
			{
				return;
			}
			const TSharedPtr<FJsonObject> Toolsets = Answer->GetObjectField(TEXT("toolsets"));
			TestEqual(TEXT("duplicate toolset names collapse"), Toolsets->Values.Num(), 2);
			TestTrue(TEXT("first toolset has its schema"), Toolsets->HasField(First->Name));
			TestTrue(TEXT("second toolset has its schema"), Toolsets->HasField(Second->Name));
			TestEqual(TEXT("unknown toolset has one individual error"), Answer->GetObjectField(TEXT("errors"))->Values.Num(), 1);
			TestTrue(TEXT("unknown toolset error keeps its name"), Answer->GetObjectField(TEXT("errors"))->HasField(TEXT("unknown")));
		});

		It(TEXT("describes every listed toolset in one response with an object input schema on each tool"), [this]
		{
			// The standalone Epic Developer Assistant sends this request with every toolset list_toolsets lists. When the call fails,
			// it falls back to the tool search tools. It leaves out a toolset without a tools array and a tool whose inputSchema is not
			// a JSON object. Its chat service rejects the whole request when any input schema's type is not "object".
			using namespace UE::ModelContextProtocol;
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPrevious = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = true;
			OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPrevious; OnToolSearchEnabledChanged().Broadcast(); };
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			const TSharedPtr<IModelContextProtocolTool> Tool = IModelContextProtocolModule::GetChecked().FindTool(DescribeToolsetsName);
			if (!TestNotNull(TEXT("registry exists"), Registry) || !TestTrue(TEXT("describe_toolsets exists"), Tool.IsValid()))
			{
				return;
			}
			const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
			if (!TestTrue(TEXT("toolset registers"), Registry->RegisterToolset(Toolset)))
			{
				return;
			}
			ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
			TArray<TSharedPtr<FJsonValue>> Names;
			Registry->ForEachToolset([&Names](const FString& Name, const UE::ToolsetRegistry::FToolset& Listed)
			{
				// list_toolsets lists exactly these toolsets.
				if (Listed.AnswersUnattributedCalls())
				{
					Names.Add(MakeShared<FJsonValueString>(Name));
				}
			});
			const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
			Arguments->SetArrayField(TEXT("toolset_names"), Names);
			Arguments->SetBoolField(TEXT("include_schemas"), true);
			const TSharedPtr<FJsonObject> Result = Tool->Run(Arguments).JsonObject;
			const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(Result, TEXT("text"));
			bool bIsError = false;
			Result->TryGetBoolField(TEXT("isError"), bIsError);
			if (!TestFalse(TEXT("the whole catalog is described in one response"), bIsError) || !TestEqual(TEXT("one text response"), Blocks.Num(), 1))
			{
				AddInfo(Blocks.IsEmpty() ? FString() : Blocks[0]->GetStringField(TEXT("text")));
				return;
			}
			const FString Text = Blocks[0]->GetStringField(TEXT("text"));
			const TSharedPtr<FJsonObject> Answer = ParseObject(Text);
			const TSharedPtr<FJsonObject>* Described = nullptr;
			const TSharedPtr<FJsonObject>* Errors = nullptr;
			if (!TestTrue(TEXT("the response has toolsets and errors"), Answer.IsValid() && Answer->TryGetObjectField(TEXT("toolsets"), Described) && Described && Answer->TryGetObjectField(TEXT("errors"), Errors) && Errors) || !Described || !Errors)
			{
				return;
			}
			for (const auto& Error : (*Errors)->Values)
			{
				AddError(FString::Printf(TEXT("describe_toolsets could not describe the listed toolset '%s': %s"), *Error.Key, *Error.Value->AsString()));
			}
			TestEqual(TEXT("every listed toolset is described"), (*Described)->Values.Num(), Names.Num());
			TestTrue(TEXT("the test toolset is described"), (*Described)->HasField(Toolset->Name));
			int32 ToolCount = 0;
			for (const auto& DescribedToolset : (*Described)->Values)
			{
				const TSharedPtr<FJsonObject>* ToolsetObject = nullptr;
				const TArray<TSharedPtr<FJsonValue>>* Tools = nullptr;
				if (!DescribedToolset.Value->TryGetObject(ToolsetObject) || !ToolsetObject || !(*ToolsetObject)->TryGetArrayField(TEXT("tools"), Tools) || !Tools)
				{
					AddError(FString::Printf(TEXT("Toolset '%s' is described without a tools array."), *DescribedToolset.Key));
					continue;
				}
				TArray<FString> ToolsWithoutInputSchema;
				for (const TSharedPtr<FJsonValue>& ToolValue : *Tools)
				{
					++ToolCount;
					const TSharedPtr<FJsonObject>* ToolObject = nullptr;
					const TSharedPtr<FJsonObject>* InputSchema = nullptr;
					if (!ToolValue->TryGetObject(ToolObject) || !ToolObject)
					{
						ToolsWithoutInputSchema.Add(TEXT("(a tool entry that is not an object)"));
					}
					else if (FString SchemaType; !(*ToolObject)->TryGetObjectField(TEXT("inputSchema"), InputSchema) || !InputSchema || !(*InputSchema)->TryGetStringField(TEXT("type"), SchemaType) || SchemaType != TEXT("object"))
					{
						FString ToolName;
						(*ToolObject)->TryGetStringField(TEXT("name"), ToolName);
						ToolsWithoutInputSchema.Add(ToolName);
					}
				}
				if (!ToolsWithoutInputSchema.IsEmpty())
				{
					constexpr int32 MaximumListedTools = 10;
					const int32 ToolsWithoutInputSchemaCount = ToolsWithoutInputSchema.Num();
					ToolsWithoutInputSchema.SetNum(FMath::Min(ToolsWithoutInputSchemaCount, MaximumListedTools));
					AddError(FString::Printf(TEXT("Toolset '%s' describes %d tools without an object input schema: %s%s"), *DescribedToolset.Key, ToolsWithoutInputSchemaCount, *FString::Join(ToolsWithoutInputSchema, TEXT(", ")), ToolsWithoutInputSchemaCount > MaximumListedTools ? TEXT(", ...") : TEXT("")));
				}
			}
			// IsJsonObjectSerializable charges each value in a container against this budget and rejects the response once it runs out.
			constexpr int64 JsonValueBudget = 1048576 - 1;
			int64 JsonValueCount = 0;
			TArray<TSharedPtr<FJsonValue>> Pending = {MakeShared<FJsonValueObject>(Answer)};
			while (!Pending.IsEmpty())
			{
				const TSharedPtr<FJsonValue> Value = Pending.Pop();
				const TSharedPtr<FJsonObject>* Object = nullptr;
				const TArray<TSharedPtr<FJsonValue>>* Array = nullptr;
				if (Value->TryGetObject(Object) && Object)
				{
					JsonValueCount += (*Object)->Values.Num();
					for (const auto& Field : (*Object)->Values)
					{
						Pending.Add(Field.Value);
					}
				}
				else if (Value->TryGetArray(Array) && Array)
				{
					JsonValueCount += Array->Num();
					Pending.Append(*Array);
				}
			}
			AddInfo(FString::Printf(TEXT("Described %d tools in %d toolsets with %lld of the %lld JSON values the response may contain, in %d characters."), ToolCount, (*Described)->Values.Num(), JsonValueCount, JsonValueBudget, Text.Len()));
			if (JsonValueCount > JsonValueBudget / 2)
			{
				AddWarning(TEXT("Describing every listed toolset uses over half of the JSON values describe_toolsets may return in one response."));
			}
		});

		for (const bool bExternal : {false, true})
		for (const bool bNativeFirst : {false, true})
		{
			It(FString::Printf(TEXT("describes case-distinct native tools sharing a %s registry prefix with native first %d"), bExternal ? TEXT("external") : TEXT("local"), bNativeFirst), [this, bExternal, bNativeFirst]
			{
				using namespace UE::ModelContextProtocol;
				UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
				const bool bPrevious = Settings->bEnableToolSearch;
				Settings->bEnableToolSearch = true;
				OnToolSearchEnabledChanged().Broadcast();
				ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPrevious; OnToolSearchEnabledChanged().Broadcast(); };
				UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
				if (!TestNotNull(TEXT("registry exists"), Registry)) { return; }
				const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
				Toolset->Name = TEXT("McpSharedNativePrefixTest");
				Toolset->bAllowCaseDistinctNames = bExternal;
				if (!TestTrue(TEXT("registry tool registers"), Registry->RegisterToolset(Toolset))) { return; }
				ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
				const FString RegistryName = Toolset->Name + TEXT(".Result");
				const TSharedRef<FMockModelContextProtocolTool> Native = MakeShared<FMockModelContextProtocolTool>();
				Native->Name = Toolset->Name + TEXT(".result");
				Native->InputSchema = MakeShared<FJsonObject>();
				Native->InputSchema->SetStringField(TEXT("type"), TEXT("string"));
				IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
				if (!TestTrue(TEXT("native tool registers"), Module.AddTool(Native))) { return; }
				ON_SCOPE_EXIT { Module.RemoveTool(Native); };
				const TSharedPtr<IModelContextProtocolTool> Describe = Module.FindTool(DescribeToolsName);
				if (!TestTrue(TEXT("describe_tools exists"), Describe.IsValid())) { return; }
				const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
				Arguments->SetArrayField(TEXT("tool_names"), {MakeShared<FJsonValueString>(bNativeFirst ? Native->Name : RegistryName), MakeShared<FJsonValueString>(bNativeFirst ? RegistryName : Native->Name)});
				const int32 ReadsBefore = Toolset->SchemaReadCount;
				const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(Describe->Run(Arguments).JsonObject, TEXT("text"));
				TestTrue(TEXT("mixed discovery keeps schema reads bounded"), Toolset->SchemaReadCount - ReadsBefore <= 4);
				if (!TestEqual(TEXT("batch returns one text block"), Blocks.Num(), 1)) { return; }
				const FString BatchAnswer = Blocks[0]->GetStringField(TEXT("text"));
				const TArray<FString> DescribedNames = ReadDescriptionNames(BatchAnswer, TEXT("tools"));
				TestEqual(TEXT("both exact names are described"), DescribedNames.Num(), 2);
				TestEqual(TEXT("neither name is missing"), ReadDescriptionNames(BatchAnswer, TEXT("errors")).Num(), 0);
				const TSharedRef<TJsonReader<>> BatchReader = TJsonReaderFactory<>::Create(BatchAnswer);
				EJsonNotation Notation;
				int32 Depth = 0;
				bool bReadTools = false;
				bool bReadInputSchema = false;
				FString DescriptorKey;
				int32 InputSchemaCount = 0;
				while (BatchReader->ReadNext(Notation))
				{
					if (bReadTools && Depth == 2 && Notation == EJsonNotation::ObjectStart) { DescriptorKey = BatchReader->GetIdentifier(); }
					if (bReadInputSchema && Depth == 4 && Notation == EJsonNotation::String && BatchReader->GetIdentifier().Equals(TEXT("type"), ESearchCase::CaseSensitive))
					{
						++InputSchemaCount;
						TestEqualSensitive(TEXT("Batch input schema stays with its exact descriptor"), BatchReader->GetValueAsString(), DescriptorKey.Equals(RegistryName, ESearchCase::CaseSensitive) ? TEXT("object") : TEXT("string"));
					}
					if (Notation == EJsonNotation::ObjectStart || Notation == EJsonNotation::ArrayStart)
					{
						if (Depth == 1) { bReadTools = BatchReader->GetIdentifier().Equals(TEXT("tools"), ESearchCase::CaseSensitive); }
						if (bReadTools && Depth == 3) { bReadInputSchema = BatchReader->GetIdentifier().Equals(TEXT("inputSchema"), ESearchCase::CaseSensitive); }
						++Depth;
					}
					else if (Notation == EJsonNotation::ObjectEnd || Notation == EJsonNotation::ArrayEnd)
					{
						--Depth;
						if (Depth == 3) { bReadInputSchema = false; }
						if (Depth == 1) { bReadTools = false; }
					}
				}
				TestEqual(TEXT("Both batch descriptors retain their input schema types"), InputSchemaCount, 2);
				for (const FString& Name : {RegistryName, Native->Name})
				{
					TestTrue(TEXT("Batch descriptor key preserves exact spelling"), DescribedNames.ContainsByPredicate([&Name](const FString& Candidate) { return Candidate.Equals(Name, ESearchCase::CaseSensitive); }));
					Arguments->SetArrayField(TEXT("tool_names"), {MakeShared<FJsonValueString>(Name)});
					const TArray<TSharedPtr<FJsonObject>> SingleBlocks = ContentBlocksOfType(Describe->Run(Arguments).JsonObject, TEXT("text"));
					if (!TestEqual(TEXT("single name returns one text block"), SingleBlocks.Num(), 1)) { continue; }
					const TSharedPtr<FJsonObject> Answer = ParseObject(SingleBlocks[0]->GetStringField(TEXT("text")));
					const TSharedPtr<FJsonObject>* Descriptor = nullptr;
					if (!Answer.IsValid() || !Answer->GetObjectField(TEXT("tools"))->TryGetObjectField(Name, Descriptor) || Descriptor == nullptr || !Descriptor->IsValid())
					{
						AddError(TEXT("single descriptor exists"));
						continue;
					}
					TestEqualSensitive(TEXT("each name retains its input schema"), (*Descriptor)->GetObjectField(TEXT("inputSchema"))->GetStringField(TEXT("type")), Name.Equals(RegistryName, ESearchCase::CaseSensitive) ? TEXT("object") : TEXT("string"));
				}
			});
		}

		It(TEXT("describes qualified and top-level tools without collisions"), [this]
		{
			using namespace UE::ModelContextProtocol;
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPrevious = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = true;
			OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPrevious; OnToolSearchEnabledChanged().Broadcast(); };
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("registry exists"), Registry))
			{
				return;
			}
			const TSharedRef<FOutputContractTestToolset> First = MakeShared<FOutputContractTestToolset>();
			First->OutputSchema = MakeReturnValueOutputSchema(FJsonSchemaGenerator::UStructToJsonSchemaObject(FToolsetImage::StaticStruct()).ToSharedRef());
			const FString SiblingName = First->GetToolsetName() + TEXT(".Sibling");
			const TSharedRef<FJsonObject> Sibling = MakeShared<FJsonObject>();
			Sibling->SetStringField(TEXT("name"), SiblingName);
			Sibling->SetObjectField(TEXT("inputSchema"), MakeShared<FJsonObject>());
			First->AdditionalTools.Add(MakeShared<FJsonValueObject>(Sibling));
			const TSharedRef<FOutputContractTestToolset> Second = MakeShared<FOutputContractTestToolset>();
			Second->Name = TEXT("McpOtherDiscoveryTest");
			Second->bBareToolName = true;
			if (!TestTrue(TEXT("first toolset registers"), Registry->RegisterToolset(First)))
			{
				return;
			}
			ON_SCOPE_EXIT { Registry->UnregisterToolset(First); };
			if (!TestTrue(TEXT("second toolset registers"), Registry->RegisterToolset(Second)))
			{
				return;
			}
			ON_SCOPE_EXIT { if (Registry->Find(Second->GetToolsetName()).IsValid()) { Registry->UnregisterToolset(Second); } };
			const TSharedPtr<IModelContextProtocolTool> Tool = IModelContextProtocolModule::GetChecked().FindTool(DescribeToolsName);
			if (!TestTrue(TEXT("describe_tools exists"), Tool.IsValid()))
			{
				return;
			}
			const TSharedRef<FMockModelContextProtocolTool> TopLevel = MakeShared<FMockModelContextProtocolTool>();
			TopLevel->Name = TEXT("Native.Result");
			TopLevel->OutputSchema = MakeShared<FJsonObject>();
			TopLevel->OutputSchema->SetStringField(TEXT("type"), TEXT("object"));
			if (!TestTrue(TEXT("top-level tool registers"), IModelContextProtocolModule::GetChecked().AddTool(TopLevel)))
			{
				return;
			}
			ON_SCOPE_EXIT { IModelContextProtocolModule::GetChecked().RemoveTool(TopLevel); };
			const FString FirstName = First->GetToolsetName() + TEXT(".Result");
			const FString SecondName = Second->GetToolsetName() + TEXT(".Result");
			const TSharedRef<FMockModelContextProtocolTool> CollidingNative = MakeShared<FMockModelContextProtocolTool>();
			CollidingNative->Name = FirstName;
			CollidingNative->InputSchema = MakeShared<FJsonObject>();
			CollidingNative->InputSchema->SetStringField(TEXT("type"), TEXT("string"));
			if (!TestTrue(TEXT("colliding native tool registers"), IModelContextProtocolModule::GetChecked().AddTool(CollidingNative)))
			{
				return;
			}
			ON_SCOPE_EXIT { IModelContextProtocolModule::GetChecked().RemoveTool(CollidingNative); };
			const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
			Arguments->SetArrayField(TEXT("tool_names"), {MakeShared<FJsonValueString>(FirstName), MakeShared<FJsonValueString>(SiblingName), MakeShared<FJsonValueString>(SecondName), MakeShared<FJsonValueString>(DescribeToolsName), MakeShared<FJsonValueString>(TopLevel->Name), MakeShared<FJsonValueString>(FirstName), MakeShared<FJsonValueString>(TEXT("unknown")), MakeShared<FJsonValueString>(First->GetToolsetName() + TEXT(".Missing"))});
			FModelContextProtocolServer Server;
			const FString SessionId = TEXT("describe-tools-session");
			FServerAccessor::AddInitializedSession(Server, SessionId);
			const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
			Parameters->SetStringField(TEXT("name"), DescribeToolsName);
			Parameters->SetObjectField(TEXT("arguments"), Arguments);
			const int32 FirstReadsBefore = First->SchemaReadCount;
			const int32 SecondReadsBefore = Second->SchemaReadCount;
			const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(SendRequest(Server, SessionId, TEXT("tools/call"), Parameters), TEXT("text"));
			TestEqual(TEXT("multiple tools and duplicates share enabled-state and discovery reads"), First->SchemaReadCount - FirstReadsBefore, 2);
			TestEqual(TEXT("other toolset has the same bounded reads"), Second->SchemaReadCount - SecondReadsBefore, 2);
			if (!TestEqual(TEXT("one text response"), Blocks.Num(), 1))
			{
				return;
			}
			const TSharedPtr<FJsonObject> Answer = ParseObject(Blocks[0]->GetStringField(TEXT("text")));
			if (!TestTrue(TEXT("response parses"), Answer.IsValid()))
			{
				return;
			}
			const TSharedPtr<FJsonObject> Tools = Answer->GetObjectField(TEXT("tools"));
			TestEqual(TEXT("duplicate names collapse"), Tools->Values.Num(), 5);
			TestTrue(TEXT("another tool from the same toolset resolves"), Tools->HasField(SiblingName));
			TestEqual(TEXT("unknown names have individual errors"), Answer->GetObjectField(TEXT("errors"))->Values.Num(), 2);
			if (!TestTrue(TEXT("both qualified names resolve"), Tools->HasField(FirstName) && Tools->HasField(SecondName)))
			{
				return;
			}
			TestEqual(TEXT("bare schema name becomes qualified"), Tools->GetObjectField(SecondName)->GetStringField(TEXT("name")), SecondName);
			const TSharedPtr<FJsonObject> Descriptor = Tools->GetObjectField(FirstName);
			TestTrue(TEXT("input schema exists"), Descriptor->HasField(TEXT("inputSchema")));
			TestEqual(TEXT("qualified toolset schema takes precedence over a native name collision"), Descriptor->GetObjectField(TEXT("inputSchema"))->GetStringField(TEXT("type")), TEXT("object"));
			const TSharedPtr<FJsonObject> ProjectedImage = Descriptor->GetObjectField(TEXT("outputSchema"))->GetObjectField(TEXT("properties"))->GetObjectField(TEXT("returnValue"));
			const TArray<TSharedPtr<FJsonValue>>* ProjectedTypes = nullptr;
			if (TestTrue(TEXT("image output uses MCP schema projection"), ProjectedImage->TryGetArrayField(TEXT("type"), ProjectedTypes) && ProjectedTypes->Num() == 2))
			{
				TestEqual(TEXT("image output is an object"), (*ProjectedTypes)[0]->AsString(), TEXT("object"));
				TestEqual(TEXT("image output accepts null"), (*ProjectedTypes)[1]->AsString(), TEXT("null"));
			}
			const TSharedPtr<FJsonObject>* ImageProperties = nullptr;
			const TSharedPtr<FJsonObject>* UriSchema = nullptr;
			TestTrue(TEXT("image output has a URI"), ProjectedImage->TryGetObjectField(TEXT("properties"), ImageProperties) && (*ImageProperties)->TryGetObjectField(TEXT("uri"), UriSchema) && (*UriSchema)->GetStringField(TEXT("type")) == TEXT("string"));
			TestTrue(TEXT("read annotation becomes readOnlyHint"), Descriptor->GetObjectField(TEXT("annotations"))->GetBoolField(TEXT("readOnlyHint")));
			const FString MixedCaseName = FirstName.ToLower();
			const TSharedRef<FJsonObject> MixedCaseArguments = MakeShared<FJsonObject>();
			MixedCaseArguments->SetArrayField(TEXT("tool_names"), {MakeShared<FJsonValueString>(MixedCaseName)});
			const TArray<TSharedPtr<FJsonObject>> MixedCaseBlocks = ContentBlocksOfType(Tool->Run(MixedCaseArguments).JsonObject, TEXT("text"));
			if (TestEqual(TEXT("mixed-case request returns one text response"), MixedCaseBlocks.Num(), 1))
			{
				const TSharedPtr<FJsonObject> MixedCaseAnswer = ParseObject(MixedCaseBlocks[0]->GetStringField(TEXT("text")));
				if (TestTrue(TEXT("mixed-case response parses"), MixedCaseAnswer.IsValid()))
				{
					const TSharedPtr<FJsonObject> MixedCaseTools = MixedCaseAnswer->GetObjectField(TEXT("tools"));
					TestEqual(TEXT("different case does not describe a tool"), MixedCaseTools->Values.Num(), 0);
					TestTrue(TEXT("different case returns an individual error"), MixedCaseAnswer->GetObjectField(TEXT("errors"))->HasField(MixedCaseName));
				}
			}
			TestTrue(TEXT("top-level schema exists"), Tools->GetObjectField(DescribeToolsName)->HasField(TEXT("inputSchema")));
			TestTrue(TEXT("top-level annotations exist"), Tools->GetObjectField(DescribeToolsName)->GetObjectField(TEXT("annotations"))->GetBoolField(TEXT("readOnlyHint")));
			TestTrue(TEXT("top-level input schema is preserved"), Tools->GetObjectField(TopLevel->Name)->GetObjectField(TEXT("inputSchema"))->GetStringField(TEXT("type")) == TEXT("object"));
			TestTrue(TEXT("top-level output schema is preserved"), Tools->GetObjectField(TopLevel->Name)->GetObjectField(TEXT("outputSchema"))->GetStringField(TEXT("type")) == TEXT("object"));
			TopLevel->InputSchema->SetObjectField(TEXT("cycle"), TopLevel->InputSchema);
			ON_SCOPE_EXIT { TopLevel->InputSchema->RemoveField(TEXT("cycle")); };
			const TArray<TSharedPtr<FJsonObject>> UnsafeBlocks = ContentBlocksOfType(Tool->Run(Arguments).JsonObject, TEXT("text"));
			if (!TestEqual(TEXT("unsafe descriptor returns one text response"), UnsafeBlocks.Num(), 1))
			{
				return;
			}
			const TSharedPtr<FJsonObject> UnsafeAnswer = ParseObject(UnsafeBlocks[0]->GetStringField(TEXT("text")));
			if (!TestTrue(TEXT("unsafe descriptor response parses"), UnsafeAnswer.IsValid()))
			{
				return;
			}
			TestTrue(TEXT("unsafe top-level schema has an individual error"), UnsafeAnswer->GetObjectField(TEXT("errors"))->HasField(TopLevel->Name));
			TestTrue(TEXT("valid batch entries survive an unsafe schema"), UnsafeAnswer->GetObjectField(TEXT("tools"))->HasField(FirstName));
			TopLevel->InputSchema->RemoveField(TEXT("cycle"));
			const TSharedRef<FJsonObject> InvalidSibling = MakeShared<FJsonObject>();
			InvalidSibling->SetStringField(TEXT("name"), First->GetToolsetName() + TEXT(".Invalid"));
			InvalidSibling->SetObjectField(TEXT("inputSchema"), InvalidSibling);
			ON_SCOPE_EXIT { InvalidSibling->RemoveField(TEXT("inputSchema")); };
			First->AdditionalTools.Add(MakeShared<FJsonValueObject>(InvalidSibling));
			const TArray<TSharedPtr<FJsonObject>> SiblingBlocks = ContentBlocksOfType(Tool->Run(Arguments).JsonObject, TEXT("text"));
			if (!TestEqual(TEXT("invalid sibling returns one text response"), SiblingBlocks.Num(), 1))
			{
				return;
			}
			const TSharedPtr<FJsonObject> SiblingAnswer = ParseObject(SiblingBlocks[0]->GetStringField(TEXT("text")));
			if (!TestTrue(TEXT("invalid sibling response parses"), SiblingAnswer.IsValid()))
			{
				return;
			}
			TestTrue(TEXT("valid tool survives an invalid sibling schema"), SiblingAnswer->GetObjectField(TEXT("tools"))->HasField(FirstName));
			First->SetNameFilters({FirstName}, {});
			const TArray<TSharedPtr<FJsonObject>> DisabledBlocks = ContentBlocksOfType(Tool->Run(Arguments).JsonObject, TEXT("text"));
			if (!TestEqual(TEXT("disabled tool returns one text response"), DisabledBlocks.Num(), 1))
			{
				return;
			}
			const TSharedPtr<FJsonObject> DisabledAnswer = ParseObject(DisabledBlocks[0]->GetStringField(TEXT("text")));
			if (!TestTrue(TEXT("disabled tool response parses"), DisabledAnswer.IsValid()))
			{
				return;
			}
			TestTrue(TEXT("disabled tool cannot resolve to a colliding native tool"), DisabledAnswer->GetObjectField(TEXT("errors"))->HasField(FirstName));
			TestFalse(TEXT("disabled tool has no descriptor"), DisabledAnswer->GetObjectField(TEXT("tools"))->HasField(FirstName));
			First->SetNameFilters({}, {});
			First->AdditionalTools.Reset();
			InvalidSibling->RemoveField(TEXT("inputSchema"));
			Registry->UnregisterToolset(Second);
			const TSharedPtr<IModelContextProtocolTool> RefreshedTool = IModelContextProtocolModule::GetChecked().FindTool(DescribeToolsName);
			if (!TestTrue(TEXT("refresh keeps describe_tools"), RefreshedTool.IsValid()))
			{
				return;
			}
			const TArray<TSharedPtr<FJsonObject>> RefreshedBlocks = ContentBlocksOfType(RefreshedTool->Run(Arguments).JsonObject, TEXT("text"));
			if (!TestEqual(TEXT("refresh returns one text response"), RefreshedBlocks.Num(), 1))
			{
				return;
			}
			TestTrue(TEXT("removed toolset becomes unavailable"), ParseObject(RefreshedBlocks[0]->GetStringField(TEXT("text")))->GetObjectField(TEXT("errors"))->HasField(SecondName));
			TestFalse(TEXT("source annotations remain unchanged"), First->GetJsonSchema().GetJsonObject()->GetArrayField(TEXT("tools"))[0]->AsObject()->GetObjectField(TEXT("annotations"))->HasField(TEXT("readOnlyHint")));
		});

		It(TEXT("rejects malformed tool name batches without coercion"), [this]
		{
			using namespace UE::ModelContextProtocol;
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPrevious = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = true;
			OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPrevious; OnToolSearchEnabledChanged().Broadcast(); };
			const TSharedPtr<IModelContextProtocolTool> Tool = IModelContextProtocolModule::GetChecked().FindTool(DescribeToolsName);
			if (!TestTrue(TEXT("describe_tools exists"), Tool.IsValid()))
			{
				return;
			}
			TestTrue(TEXT("null parameters fail"), Tool->Run(nullptr).JsonObject->GetBoolField(TEXT("isError")));
			for (const TCHAR* Json : {TEXT("{}"), TEXT("{\"tool_names\":null}"), TEXT("{\"tool_names\":[]}"), TEXT("{\"tool_names\":\"describe_tools\"}"), TEXT("{\"tool_names\":[\"\"]}"), TEXT("{\"tool_names\":[0]}"), TEXT("{\"tool_names\":[true]}"), TEXT("{\"tool_names\":[null]}"), TEXT("{\"tool_names\":[{}]}"), TEXT("{\"tool_names\":[[]]}"), TEXT("{\"tool_names\":[\"describe_tools\",false]}")})
			{
				TestTrue(FString::Printf(TEXT("rejects %s"), Json), Tool->Run(ParseObject(Json)).JsonObject->GetBoolField(TEXT("isError")));
			}
		});
	});

#if !NO_LOGGING
	It(TEXT("escapes producer controls in media diagnostics"), [this]
	{
		AddExpectedError(TEXT("emitted null at media slot"), EAutomationExpectedErrorFlags::Contains, 1);
		const TSharedPtr<FJsonObject> ImageSchema = FJsonSchemaGenerator::UStructToJsonSchemaObject(FToolsetImage::StaticStruct());
		const TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
		Properties->SetObjectField(TEXT("image\nslot"), ImageSchema);
		const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
		Schema->SetObjectField(TEXT("properties"), Properties);
		FStringOutputDevice LogOutput;
		{
			FLogScopedVerbosityOverride VerbosityOverride(&LogModelContextProtocol, ELogVerbosity::VeryVerbose);
			GLog->AddOutputDevice(&LogOutput);
			ON_SCOPE_EXIT { GLog->RemoveOutputDevice(&LogOutput); };
			Transform(TEXT("{\"image\\nslot\":null}"), Schema, TEXT("tool\rname"));
			GLog->FlushThreadedLogs();
		}
		TestTrue(TEXT("tool name controls are escaped"), LogOutput.Contains(TEXT("tool\\u000Dname")));
		TestTrue(TEXT("media pointer controls are escaped"), LogOutput.Contains(TEXT("/image\\u000Aslot")));
		TestFalse(TEXT("raw tool name controls are absent"), LogOutput.Contains(TEXT("tool\rname")));
		TestFalse(TEXT("raw media pointer controls are absent"), LogOutput.Contains(TEXT("/image\nslot")));
	});

#endif

	Describe(TEXT("JsonContainerDepth"), [this]()
	{
		for (const UE::ModelContextProtocol::EProtocolVersion Version : {UE::ModelContextProtocol::EProtocolVersion::Version2025_11_25, UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28})
		{
			for (const FString Shape : {TEXT("array"), TEXT("object"), TEXT("mixed"), TEXT("duplicate")})
			{
				for (const int32 Depth : {UE::ModelContextProtocol::MaximumJsonContainerDepth - 1, UE::ModelContextProtocol::MaximumJsonContainerDepth, UE::ModelContextProtocol::MaximumJsonContainerDepth + 1})
				{
					It(FString::Printf(TEXT("handles %s result containers at depth %d for %s"), *Shape, Depth, UE::ModelContextProtocol::ToString(Version)), [this, Shape, Depth, Version]()
					{
						FString Json = Shape == TEXT("duplicate") ? TEXT("{\"child\":") : TEXT("");
						FString Closings;
						for (int32 Index = Shape == TEXT("duplicate") ? 1 : 0; Index < Depth; ++Index)
						{
							const bool bObject = Shape == TEXT("object") || (Shape == TEXT("mixed") && Index % 2 == 0);
							Json += bObject ? TEXT("{\"child\":") : TEXT("[");
							Closings.InsertAt(0, bObject ? TEXT('}') : TEXT(']'));
						}
						Json += TEXT("0") + Closings;
						if (Shape == TEXT("duplicate")) { Json += TEXT(",\"child\":0}"); }
						const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
						Schema->SetStringField(TEXT("type"), Shape == TEXT("array") ? TEXT("array") : TEXT("object"));
						const FModelContextProtocolToolResult Result = Transform(Json, Schema, TEXT("T"), Version);
						const bool bExceedsLimit = Depth > UE::ModelContextProtocol::MaximumJsonContainerDepth;
						bool bIsError = false;
						Result.JsonObject->TryGetBoolField(TEXT("isError"), bIsError);
						TestEqual(TEXT("the result respects the container boundary"), bIsError, bExceedsLimit);
						const TArray<TSharedPtr<FJsonObject>> TextBlocks = ContentBlocksOfType(Result.JsonObject, TEXT("text"));
						if (!TestEqual(TEXT("the result contains one text block"), TextBlocks.Num(), 1)) { return; }
						TestEqual(TEXT("text is preserved or gives a distinct depth error"), TextBlocks[0]->GetStringField(TEXT("text")), bExceedsLimit ? FString::Printf(TEXT("Tool 'T' result exceeds the maximum JSON container depth of %d."), UE::ModelContextProtocol::MaximumJsonContainerDepth) : Json);
						const bool bStructured = !bExceedsLimit && (Shape != TEXT("array") || Version == UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28);
						TestEqual(TEXT("depth errors publish no structured content"), Result.JsonObject->HasField(TEXT("structuredContent")), bStructured);
						TestEqual(TEXT("depth errors publish no image blocks"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 0);
						const TSharedRef<FJsonObject> Response = MakeShared<FJsonObject>();
						Response->SetObjectField(TEXT("result"), Result.JsonObject);
						TestFalse(TEXT("accepted response envelopes serialize"), SerializeValue(MakeShared<FJsonValueObject>(Response)).IsEmpty());
					});
				}
			}
		}

		It(TEXT("leaves no-schema result strings unrestricted"), [this]()
		{
			FString Json;
			for (int32 Depth = 0; Depth <= UE::ModelContextProtocol::MaximumJsonContainerDepth; ++Depth) { Json += TEXT("["); }
			Json += TEXT("0");
			for (int32 Depth = 0; Depth <= UE::ModelContextProtocol::MaximumJsonContainerDepth; ++Depth) { Json += TEXT("]"); }
			const FModelContextProtocolToolResult Result = Transform(Json, nullptr);
			const TArray<TSharedPtr<FJsonObject>> TextBlocks = ContentBlocksOfType(Result.JsonObject, TEXT("text"));
			if (TestEqual(TEXT("unparsed output remains one text block"), TextBlocks.Num(), 1)) { TestEqual(TEXT("unparsed output stays unchanged"), TextBlocks[0]->GetStringField(TEXT("text")), Json); }
		});

		It(TEXT("checks media fields that extraction discards"), [this]()
		{
			const TSharedPtr<FJsonObject> Schema = FJsonSchemaGenerator::UStructToJsonSchemaObject(FToolsetImage::StaticStruct());
			FString Json = TEXT("{\"mimeType\":\"image/png\",\"data\":\"AA==\",\"extra\":");
			for (int32 Depth = 0; Depth < UE::ModelContextProtocol::MaximumJsonContainerDepth; ++Depth) { Json += TEXT("["); }
			Json += TEXT("0");
			for (int32 Depth = 0; Depth < UE::ModelContextProtocol::MaximumJsonContainerDepth; ++Depth) { Json += TEXT("]"); }
			Json += TEXT("}");
			const FModelContextProtocolToolResult Result = Transform(Json, Schema);
			if (!TestTrue(TEXT("adapter result exists"), Result.JsonObject.IsValid())) { return; }
			bool bIsError = false;
			TestTrue(TEXT("discarded deep fields produce an error field"), Result.JsonObject->TryGetBoolField(TEXT("isError"), bIsError));
			TestTrue(TEXT("discarded deep fields still cause a tool error"), bIsError);
			TestEqual(TEXT("rejection occurs before media publication"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 0);
		});
	});

	Describe(TEXT("RawOutputContract"), [this]
	{
		struct FJsonCase
		{
			const TCHAR* SchemaType;
			const TCHAR* Json;
			EJson ValueType;
		};
		for (const FJsonCase& Case : {FJsonCase{TEXT("object"), TEXT("{\"status\":\"ok\"}"), EJson::Object}, FJsonCase{TEXT("array"), TEXT("[1,\"two\",null]"), EJson::Array}, FJsonCase{TEXT("string"), TEXT("\"hello\""), EJson::String}, FJsonCase{TEXT("number"), TEXT("9007199254740993"), EJson::Number}, FJsonCase{TEXT("boolean"), TEXT("true"), EJson::Boolean}, FJsonCase{TEXT("null"), TEXT("null"), EJson::Null}})
		{
			It(FString::Printf(TEXT("preserves the declared %s result type"), Case.SchemaType), [this, Case]
			{
				const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
				Schema->SetStringField(TEXT("type"), Case.SchemaType);
				const FModelContextProtocolToolResult Result = Transform(Case.Json, Schema, TEXT("T"), UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28);
				const TSharedPtr<FJsonValue> StructuredContent = Result.JsonObject->TryGetField(TEXT("structuredContent"));
				if (TestTrue(TEXT("declared output has structured content"), StructuredContent.IsValid()))
				{
					TestEqual(TEXT("structured output keeps its declared JSON type"), StructuredContent->Type, Case.ValueType);
					if (Case.ValueType == EJson::Number)
					{
						TestEqual(TEXT("structured numeric output keeps its exact value"), StructuredContent->AsString(), Case.Json);
					}
				}
				const TArray<TSharedPtr<FJsonObject>> TextBlocks = ContentBlocksOfType(Result.JsonObject, TEXT("text"));
				if (TestEqual(TEXT("one compatibility text block remains"), TextBlocks.Num(), 1))
				{
					TestEqual(TEXT("compatibility text is unchanged"), TextBlocks[0]->GetStringField(TEXT("text")), Case.Json);
				}
			});
		}

		It(TEXT("rejects malformed or multiple JSON values for declared output"), [this]
		{
			const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
			const TArray<FString> InvalidValues = {TEXT(""), TEXT(" \t\r\n"), TEXT("not JSON"), TEXT("0,1"), TEXT("0 1"), TEXT("0,\"extra\":true"), TEXT("{\"a\":1},{}"), TEXT("0]"), TEXT("{\"a\":1,}"), TEXT("[1,]"), TEXT("{\"a\":1]"), TEXT("[1,2}"), TEXT("{\"extra\":[}}"), TEXT("True"), TEXT("NULL"), TEXT("NaN"), TEXT("Inf"), TEXT("-Inf"), FString::Printf(TEXT("\"%c\""), TCHAR(0x0001))};
			for (const FString& InvalidJson : InvalidValues)
			{
				const FModelContextProtocolToolResult Result = Transform(InvalidJson, Schema);
				bool bIsError = false;
				Result.JsonObject->TryGetBoolField(TEXT("isError"), bIsError);
				TestTrue(FString::Printf(TEXT("declared output rejects %s"), *InvalidJson.ReplaceCharWithEscapedChar()), bIsError);
			}
		});

		It(TEXT("retains deep non-media output without an extraction error"), [this]
		{
			const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
			TSharedRef<FJsonObject> SchemaNode = Schema;
			FString Json;
			for (int32 Depth = 0; Depth < 66; ++Depth)
			{
				SchemaNode->SetStringField(TEXT("type"), TEXT("object"));
				const TSharedRef<FJsonObject> ChildSchema = MakeShared<FJsonObject>();
				const TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
				Properties->SetObjectField(TEXT("value"), ChildSchema);
				SchemaNode->SetObjectField(TEXT("properties"), Properties);
				SchemaNode = ChildSchema;
				Json += TEXT("{\"value\":");
			}
			SchemaNode->SetStringField(TEXT("type"), TEXT("string"));
			Json += TEXT("\"leaf\"");
			for (int32 Depth = 0; Depth < 66; ++Depth)
			{
				Json += TEXT("}");
			}
			const FModelContextProtocolToolResult Result = Transform(Json, Schema);
			bool bIsError = false;
			Result.JsonObject->TryGetBoolField(TEXT("isError"), bIsError);
			TestFalse(TEXT("deep non-media output succeeds"), bIsError);
			TestTrue(TEXT("deep non-media output remains structured"), Result.JsonObject->HasField(TEXT("structuredContent")));
		});

		for (const bool bMalformed : {false, true})
		{
			It(bMalformed ? TEXT("rejects malformed media below the former depth limit") : TEXT("extracts media below the former depth limit"), [this, bMalformed]()
			{
				const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
				TSharedRef<FJsonObject> SchemaNode = Schema;
				FString Json;
				FString Pointer = TEXT("/structuredContent");
				for (int32 Depth = 0; Depth < 66; ++Depth)
				{
					SchemaNode->SetStringField(TEXT("type"), TEXT("object"));
					const TSharedRef<FJsonObject> ChildSchema = MakeShared<FJsonObject>();
					const TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
					Properties->SetObjectField(TEXT("value"), ChildSchema);
					SchemaNode->SetObjectField(TEXT("properties"), Properties);
					SchemaNode = ChildSchema;
					Json += TEXT("{\"value\":");
					Pointer += TEXT("/value");
				}
				SchemaNode->Values = FJsonSchemaGenerator::UStructToJsonSchemaObject(FToolsetImage::StaticStruct())->Values;
				Json += bMalformed ? TEXT("{\"mimeType\":\"image/png\",\"data\":\"\"}") : TEXT("{\"mimeType\":\"image/png\",\"data\":\"AA==\"}");
				for (int32 Depth = 0; Depth < 66; ++Depth) { Json += TEXT("}"); }
				if (bMalformed) { AddExpectedError(TEXT("Extraction error"), EAutomationExpectedErrorFlags::Contains, 1); }
				const FModelContextProtocolToolResult Result = Transform(Json, Schema);
				bool bIsError = false;
				Result.JsonObject->TryGetBoolField(TEXT("isError"), bIsError);
				TestEqual(TEXT("deep media validity determines success"), bIsError, bMalformed);
				TestEqual(TEXT("deep media produces no partial image on failure"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), bMalformed ? 0 : 1);
				if (!bMalformed)
				{
					const TSharedPtr<FJsonValue> Slot = ResolvePointer(Result.JsonObject, Pointer);
					if (TestTrue(TEXT("deep media slot exists"), Slot.IsValid())) { TestTrue(TEXT("deep media slot contains a URI"), GetImageSlotUri(Slot).StartsWith(TEXT("urn:toolresult:"))); }
				}
			});
		}

		It(TEXT("walks a recursive schema against a finite result"), [this]()
		{
			const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
			Schema->SetStringField(TEXT("type"), TEXT("object"));
			const TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
			Properties->SetObjectField(TEXT("next"), Schema);
			Properties->SetObjectField(TEXT("image"), FJsonSchemaGenerator::UStructToJsonSchemaObject(FToolsetImage::StaticStruct()));
			Schema->SetObjectField(TEXT("properties"), Properties);
			ON_SCOPE_EXIT { Properties->RemoveField(TEXT("next")); };
			const FModelContextProtocolToolResult Result = Transform(TEXT("{\"next\":{\"next\":{\"image\":{\"mimeType\":\"image/png\",\"data\":\"AA==\"}}}}"), Schema);
			TestEqual(TEXT("recursive schema extracts one finite image"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 1);
			TestFalse(TEXT("recursive schema result succeeds"), Result.JsonObject->HasField(TEXT("isError")) && Result.JsonObject->GetBoolField(TEXT("isError")));
		});

		for (const int32 ElementCount : {21844, 21845, 21846})
		{
			It(FString::Printf(TEXT("bounds media extraction work for %d array elements"), ElementCount), [this, ElementCount]()
			{
				const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
				Schema->SetStringField(TEXT("type"), TEXT("array"));
				const TSharedRef<FJsonObject> Items = MakeShared<FJsonObject>();
				Items->SetStringField(TEXT("type"), TEXT("object"));
				const TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
				Properties->SetObjectField(TEXT("image"), FJsonSchemaGenerator::UStructToJsonSchemaObject(FToolsetImage::StaticStruct()));
				Items->SetObjectField(TEXT("properties"), Properties);
				Schema->SetObjectField(TEXT("items"), Items);
				FString Json = TEXT("[");
				for (int32 Index = 0; Index < ElementCount; ++Index) { if (Index) { Json += TEXT(","); } Json += TEXT("{}"); }
				Json += TEXT("]");
				const bool bExceedsLimit = ElementCount == 21846;
				if (bExceedsLimit) { AddExpectedError(TEXT("media extraction exceeds the work limit"), EAutomationExpectedErrorFlags::Contains, 1); }
				const FModelContextProtocolToolResult Result = Transform(Json, Schema, TEXT("T"), UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28);
				bool bIsError = false;
				Result.JsonObject->TryGetBoolField(TEXT("isError"), bIsError);
				TestEqual(TEXT("the complete traversal respects the work limit"), bIsError, bExceedsLimit);
				TestEqual(TEXT("work-limit errors publish no partial structured content"), Result.JsonObject->HasField(TEXT("structuredContent")), !bExceedsLimit);
			});
		}

		It(TEXT("preserves a large array without media"), [this]()
		{
			const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
			Schema->SetStringField(TEXT("type"), TEXT("array"));
			const TSharedRef<FJsonObject> Items = MakeShared<FJsonObject>();
			Items->SetStringField(TEXT("type"), TEXT("number"));
			Schema->SetObjectField(TEXT("items"), Items);
			FString Json = TEXT("[");
			for (int32 Index = 0; Index < 65536; ++Index) { if (Index) { Json += TEXT(","); } Json += TEXT("0"); }
			Json += TEXT("]");
			const FModelContextProtocolToolResult Result = Transform(Json, Schema, TEXT("T"), UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28);
			TestFalse(TEXT("non-media array does not exhaust extraction work"), Result.JsonObject->HasField(TEXT("isError")) && Result.JsonObject->GetBoolField(TEXT("isError")));
			if (TestTrue(TEXT("large array retains structured content"), Result.JsonObject->HasField(TEXT("structuredContent")))) { TestEqual(TEXT("all values remain available"), Result.JsonObject->GetArrayField(TEXT("structuredContent")).Num(), 65536); }
		});

		It(TEXT("omits non-object structured content for legacy protocols"), [this]
		{
			const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
			Schema->SetStringField(TEXT("type"), TEXT("string"));
			const FModelContextProtocolToolResult Result = Transform(TEXT("\"legacy\""), Schema);
			TestFalse(TEXT("legacy output omits primitive structured content"), Result.JsonObject->HasField(TEXT("structuredContent")));
			const TArray<TSharedPtr<FJsonObject>> TextBlocks = ContentBlocksOfType(Result.JsonObject, TEXT("text"));
			if (TestEqual(TEXT("legacy output retains one text block"), TextBlocks.Num(), 1))
			{
				TestEqual(TEXT("legacy output retains the primitive text"), TextBlocks[0]->GetStringField(TEXT("text")), FString(TEXT("\"legacy\"")));
			}
		});

		It(TEXT("omits non-object structured content without a negotiated protocol version"), [this]
		{
			const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
			Schema->SetStringField(TEXT("type"), TEXT("string"));
			const FModelContextProtocolToolResult Result = Transform(TEXT("\"version-neutral\""), Schema, TEXT("T"), {});
			TestFalse(TEXT("version-neutral output omits primitive structured content"), Result.JsonObject->HasField(TEXT("structuredContent")));
		});

		It(TEXT("preserves exact numeric values inside structured output"), [this]
		{
			const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
			Schema->SetStringField(TEXT("type"), TEXT("object"));
			const FString Json = TEXT("{\"integer\":9007199254740993,\"fraction\":1.234567890123456789}");
			const FModelContextProtocolToolResult Result = Transform(Json, Schema, TEXT("T"), UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28);
			const TSharedPtr<FJsonValue> Integer = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/integer"));
			const TSharedPtr<FJsonValue> Fraction = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/fraction"));
			if (TestTrue(TEXT("structured integer exists"), Integer.IsValid()))
			{
				TestEqual(TEXT("integer remains a JSON number"), Integer->Type, EJson::Number);
				TestEqual(TEXT("integer precision is preserved"), Integer->AsString(), TEXT("9007199254740993"));
			}
			if (TestTrue(TEXT("structured fraction exists"), Fraction.IsValid()))
			{
				TestEqual(TEXT("fraction remains a JSON number"), Fraction->Type, EJson::Number);
				TestEqual(TEXT("fraction precision is preserved"), Fraction->AsString(), TEXT("1.234567890123456789"));
			}
		});
	});


	for (const bool bWrapped : {false, true})
	{
		for (const FString SchemaKind : {TEXT("deep"), TEXT("cyclic"), TEXT("null field"), TEXT("null element"), TEXT("shared subtree")})
		{
			It(FString::Printf(TEXT("bounds %s schema copies for %s discovery"), *SchemaKind, bWrapped ? TEXT("wrapped") : TEXT("direct")), [this, bWrapped, SchemaKind]()
			{
				using namespace UE::ModelContextProtocol;
				UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
				if (!TestNotNull(TEXT("toolset registry exists"), Registry)) { return; }
				UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
				const bool bPreviousToolSearch = Settings->bEnableToolSearch;
				Settings->bEnableToolSearch = bWrapped;
				TGuardValue<int32> PageSize(PaginationPageSize, 0);
				OnToolSearchEnabledChanged().Broadcast();
				ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; OnToolSearchEnabledChanged().Broadcast(); };
				const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
				Toolset->OutputSchema = MakeShared<FJsonObject>();
				Toolset->OutputSchema->SetStringField(TEXT("type"), TEXT("object"));
				if (SchemaKind == TEXT("cyclic"))
				{
					Toolset->OutputSchema->SetObjectField(TEXT("items"), Toolset->OutputSchema);
				}
				else if (SchemaKind == TEXT("shared subtree"))
				{
					TSharedPtr<FJsonObject> Node = Toolset->OutputSchema;
					for (int32 Depth = 0; Depth < 20; ++Depth)
					{
						const TSharedRef<FJsonObject> Child = MakeShared<FJsonObject>();
						const TSharedRef<FJsonValueObject> Value = MakeShared<FJsonValueObject>(Child);
						Node->SetArrayField(TEXT("items"), {Value, Value});
						Node = Child;
					}
				}
				else if (SchemaKind == TEXT("null field"))
				{
					Toolset->OutputSchema->SetField(TEXT("items"), nullptr);
				}
				else if (SchemaKind == TEXT("null element"))
				{
					Toolset->OutputSchema->SetArrayField(TEXT("items"), {TSharedPtr<FJsonValue>()});
				}
				else
				{
					TSharedPtr<FJsonObject> Node = Toolset->OutputSchema;
					for (int32 Depth = 0; Depth < 70; ++Depth)
					{
						const TSharedRef<FJsonObject> Child = MakeShared<FJsonObject>();
						Child->SetStringField(TEXT("type"), TEXT("object"));
						Node->SetObjectField(TEXT("items"), Child);
						Node = Child;
					}
				}
				ON_SCOPE_EXIT { Toolset->OutputSchema->RemoveField(TEXT("items")); };
				if (!TestTrue(TEXT("the unsafe-schema toolset registers without a recursive copy"), Registry->RegisterToolset(Toolset))) { return; }
				ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
				FModelContextProtocolServer Server;
				const FString SessionId = TEXT("schema-copy-session");
				FServerAccessor::AddInitializedSession(Server, SessionId);
				if (bWrapped)
				{
					const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
					Arguments->SetArrayField(TEXT("toolset_names"), { MakeShared<FJsonValueString>(Toolset->GetToolsetName()) });
					Arguments->SetBoolField(TEXT("include_schemas"), true);
					const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
					Parameters->SetStringField(TEXT("name"), TEXT("describe_toolsets"));
					Parameters->SetObjectField(TEXT("arguments"), Arguments);
					AddExpectedError(TEXT("omitting the output schema"), EAutomationExpectedErrorFlags::Contains, 1);
					const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters);
					if (!TestTrue(TEXT("wrapped discovery returns a result"), Result.IsValid())) { return; }
					bool bIsError = false;
					Result->TryGetBoolField(TEXT("isError"), bIsError);
					TestFalse(TEXT("wrapped discovery preserves the usable toolset"), bIsError);
					const TArray<TSharedPtr<FJsonObject>> TextBlocks = ContentBlocksOfType(Result, TEXT("text"));
					if (!TestEqual(TEXT("wrapped discovery returns schema text"), TextBlocks.Num(), 1)) { return; }
					TSharedPtr<FJsonObject> DescribedSchema;
					if (!TestTrue(TEXT("wrapped discovery schema parses"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(TextBlocks[0]->GetStringField(TEXT("text"))), DescribedSchema))) { return; }
					DescribedSchema = DescribedToolsetOf(DescribedSchema, Toolset->GetToolsetName());
					if (!TestTrue(TEXT("wrapped discovery describes the toolset"), DescribedSchema.IsValid())) { return; }
					const TArray<TSharedPtr<FJsonValue>>* DescribedTools = nullptr;
					if (!TestTrue(TEXT("wrapped discovery contains tools"), DescribedSchema->TryGetArrayField(TEXT("tools"), DescribedTools)) || !TestEqual(TEXT("wrapped discovery contains one tool"), DescribedTools->Num(), 1)) { return; }
					TestFalse(TEXT("wrapped discovery omits only the unsafe output schema"), (*DescribedTools)[0]->AsObject()->HasField(TEXT("outputSchema")));
				}
				else
				{
					const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/list"), MakeShared<FJsonObject>());
					if (!TestTrue(TEXT("direct discovery returns a result"), Result.IsValid())) { return; }
					const TArray<TSharedPtr<FJsonValue>>* Tools = nullptr;
					if (!TestTrue(TEXT("direct discovery contains tools"), Result->TryGetArrayField(TEXT("tools"), Tools))) { return; }
					const FString Name = Toolset->GetToolsetName() + TEXT(".Result");
					const TSharedPtr<FJsonValue>* Tool = Tools->FindByPredicate([&Name](const TSharedPtr<FJsonValue>& Value) { return Value.IsValid() && Value->Type == EJson::Object && Value->AsObject()->GetStringField(TEXT("name")) == Name; });
					if (!TestNotNull(TEXT("direct discovery contains the tool"), Tool)) { return; }
					TestFalse(TEXT("direct discovery omits the unsafe output schema"), (*Tool)->AsObject()->HasField(TEXT("outputSchema")));
				}
				TestTrue(TEXT("schema checking preserves the producer graph"), Toolset->OutputSchema->Values.Contains(TEXT("items")));
			});
		}
	}

	for (const FString Shape : {TEXT("deep"), TEXT("wide"), TEXT("cyclic"), TEXT("null value"), TEXT("shared expansion"), TEXT("depth 127"), TEXT("depth 128"), TEXT("depth 129")})
	{
		It(FString::Printf(TEXT("wrapped discovery preserves a %s input schema without copying it"), *Shape), [this, Shape]()
		{
			using namespace UE::ModelContextProtocol;
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("toolset registry exists"), Registry)) { return; }
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPreviousToolSearch = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = true;
			OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; OnToolSearchEnabledChanged().Broadcast(); };
			const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
			Toolset->InputSchema = MakeShared<FJsonObject>();
			Toolset->InputSchema->SetStringField(TEXT("type"), TEXT("object"));
			TSharedPtr<FJsonObject> Node = Toolset->InputSchema;
			TArray<TSharedPtr<FJsonObject>> DepthParents;
			if (Shape == TEXT("deep") || Shape.StartsWith(TEXT("depth ")))
			{
				const int32 ContainerDepth = Shape == TEXT("deep") ? 74 : FCString::Atoi(*Shape.Right(3));
				for (int32 Depth = 0; Depth < ContainerDepth - 4; ++Depth)
				{
					const TSharedRef<FJsonObject> Child = MakeShared<FJsonObject>();
					Child->SetStringField(TEXT("type"), TEXT("object"));
					DepthParents.Add(Node);
					Node->SetObjectField(TEXT("items"), Child);
					Node = Child;
				}
			}
			else if (Shape == TEXT("wide"))
			{
				TArray<TSharedPtr<FJsonValue>> Values;
				for (int32 Index = 0; Index < 65536; ++Index) { Values.Add(MakeShared<FJsonValueNumber>(Index)); }
				Node->SetArrayField(TEXT("enum"), MoveTemp(Values));
			}
			else if (Shape == TEXT("cyclic")) { Node->SetObjectField(TEXT("items"), Node); }
			else if (Shape == TEXT("shared expansion"))
			{
				for (int32 Depth = 0; Depth < 20; ++Depth)
				{
					const TSharedRef<FJsonObject> Child = MakeShared<FJsonObject>();
					Node->SetObjectField(TEXT("left"), Child);
					Node->SetObjectField(TEXT("right"), Child);
					Node = Child;
				}
			}
			else { Node->SetField(TEXT("items"), nullptr); }
			ON_SCOPE_EXIT { for (const TSharedPtr<FJsonObject>& Parent : DepthParents) { Parent->RemoveField(TEXT("items")); } if (Shape == TEXT("cyclic") || Shape == TEXT("null value")) { Node->RemoveField(TEXT("items")); } };
			Toolset->OutputSchema = FJsonSchemaGenerator::UStructToJsonSchemaObject(FToolsetImage::StaticStruct());
			if (!TestTrue(TEXT("the input-schema toolset registers"), Registry->RegisterToolset(Toolset))) { return; }
			ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
			FModelContextProtocolServer Server;
			const FString SessionId = TEXT("input-copy-session");
			FServerAccessor::AddInitializedSession(Server, SessionId);
			const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
			Arguments->SetArrayField(TEXT("toolset_names"), { MakeShared<FJsonValueString>(Toolset->GetToolsetName()) });
			Arguments->SetBoolField(TEXT("include_schemas"), true);
			const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
			Parameters->SetStringField(TEXT("name"), TEXT("describe_toolsets"));
			Parameters->SetObjectField(TEXT("arguments"), Arguments);
			const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters);
			if (!TestTrue(TEXT("the toolset description exists"), Result.IsValid())) { return; }
			bool bIsError = false;
			Result->TryGetBoolField(TEXT("isError"), bIsError);
			if (Shape == TEXT("cyclic") || Shape == TEXT("null value") || Shape == TEXT("shared expansion") || Shape == TEXT("depth 129"))
			{
				const TArray<TSharedPtr<FJsonObject>> AnswerBlocks = ContentBlocksOfType(Result, TEXT("text"));
				const TSharedPtr<FJsonObject> Answer = AnswerBlocks.Num() == 1 ? ParseObject(AnswerBlocks[0]->GetStringField(TEXT("text"))) : TSharedPtr<FJsonObject>();
				const TSharedPtr<FJsonObject>* Errors = nullptr;
				TestTrue(TEXT("unserializable input schema rejects discovery"), !bIsError && Answer.IsValid() && Answer->TryGetObjectField(TEXT("errors"), Errors) && (*Errors)->HasField(Toolset->GetToolsetName()));
				TestTrue(TEXT("serialization checking preserves the producer graph"), Shape == TEXT("shared expansion") ? Toolset->InputSchema->Values.Contains(TEXT("left")) : Shape == TEXT("depth 129") ? Toolset->InputSchema->Values.Contains(TEXT("items")) : Node->Values.Contains(TEXT("items")));
				return;
			}
			if (!TestFalse(TEXT("input schema size does not reject discovery"), bIsError)) { return; }
			const TArray<TSharedPtr<FJsonObject>> TextBlocks = ContentBlocksOfType(Result, TEXT("text"));
			if (!TestEqual(TEXT("discovery returns schema text"), TextBlocks.Num(), 1)) { return; }
			TSharedPtr<FJsonObject> Described;
			if (!TestTrue(TEXT("the toolset description parses"), FJsonSerializer::Deserialize(TJsonReaderFactory<>::Create(TextBlocks[0]->GetStringField(TEXT("text"))), Described))) { return; }
			Described = DescribedToolsetOf(Described, Toolset->GetToolsetName());
			if (!TestTrue(TEXT("the toolset is described"), Described.IsValid())) { return; }
			const TArray<TSharedPtr<FJsonValue>>* DescribedTools = nullptr;
			if (!TestTrue(TEXT("discovery contains a tool array"), Described->TryGetArrayField(TEXT("tools"), DescribedTools)) || !TestEqual(TEXT("discovery contains one tool"), DescribedTools->Num(), 1)) { return; }
			const TSharedPtr<FJsonObject> Tool = (*DescribedTools)[0]->AsObject();
			if (!TestTrue(TEXT("the described tool exists"), Tool.IsValid())) { return; }
			const TSharedPtr<FJsonObject>* InputSchema = nullptr;
			const TSharedPtr<FJsonObject>* OutputSchema = nullptr;
			if (!TestTrue(TEXT("the input schema exists"), Tool->TryGetObjectField(TEXT("inputSchema"), InputSchema))) { return; }
			if (!TestTrue(TEXT("the output schema exists"), Tool->TryGetObjectField(TEXT("outputSchema"), OutputSchema))) { return; }
			const TArray<TSharedPtr<FJsonValue>>* OutputTypes = nullptr;
			if (!TestTrue(TEXT("the output schema type array exists"), (*OutputSchema)->TryGetArrayField(TEXT("type"), OutputTypes))) { return; }
			TestTrue(TEXT("the input schema remains unchanged"), FJsonValue::CompareEqual(FJsonValueObject(Toolset->InputSchema), FJsonValueObject(*InputSchema)));
			TestEqual(TEXT("the output schema alone is projected"), OutputTypes->Num(), 2);
			TestEqual(TEXT("the producer output schema remains an image"), Toolset->OutputSchema->GetStringField(TEXT("type")), FString(TEXT("object")));
		});
	}

	Describe(TEXT("MediaBase64"), [this]
	{
		using namespace UE::ModelContextProtocol;
		struct FBase64Case
		{
			const TCHAR* Name;
			const TCHAR* Data;
			bool bValid;
		};
		const FBase64Case Cases[] = {
			{TEXT("two padding characters"), TEXT("AA=="), true},
			{TEXT("one padding character"), TEXT("AAA="), true},
			{TEXT("no padding characters"), TEXT("AAAA"), true},
			{TEXT("standard alphabet"), TEXT("+/8="), true},
			{TEXT("PNG fixture"), OutputContractImageData, true},
			{TEXT("missing padding"), TEXT("AA"), false},
			{TEXT("line break"), TEXT("AAAA\nAAAA"), false},
			{TEXT("URL alphabet"), TEXT("-w=="), false},
			{TEXT("excess padding"), TEXT("A==="), false},
			{TEXT("internal padding"), TEXT("AA=A"), false},
			{TEXT("two padding nonzero bits"), TEXT("AB=="), false},
			{TEXT("one padding nonzero bits"), TEXT("AAB="), false},
		};
		for (const FProtocolVersionInfo& VersionInfo : GetProtocolVersions())
		{
			const EProtocolVersion Version = VersionInfo.Version;
			for (const FBase64Case Case : Cases)
			{
				It(FString::Printf(TEXT("%s %s"), ToString(Version), Case.Name), [this, Version, Case]
				{
					const TSharedRef<FJsonObject> Schema = MakeReturnValueOutputSchema(MakeMediaStructSchema(TEXT("ToolsetImage")));
					if (!Case.bValid) { AddExpectedError(TEXT("media slot 'data' is not canonical Base64"), EAutomationExpectedErrorFlags::Contains, 1); }
					const FModelContextProtocolToolResult Result = Transform(SerializeReturnValueObject(MakeMediaJson(TEXT("image/png"), Case.Data)), Schema, TEXT("Base64Tool"), Version);
					if (!TestTrue(TEXT("adapter result exists"), Result.JsonObject.IsValid())) { return; }
					bool bIsError = false;
					Result.JsonObject->TryGetBoolField(TEXT("isError"), bIsError);
					TestEqual(TEXT("error state matches Base64 validity"), bIsError, !Case.bValid);
					const TArray<TSharedPtr<FJsonObject>> Images = ContentBlocksOfType(Result.JsonObject, TEXT("image"));
					TestEqual(TEXT("only valid media produces an image"), Images.Num(), Case.bValid ? 1 : 0);
					if (Case.bValid && Images.Num() == 1) { TestEqual(TEXT("canonical data stays unchanged"), Images[0]->GetStringField(TEXT("data")), FString(Case.Data)); }
					if (!Case.bValid)
					{
						TestFalse(TEXT("invalid media has no structured output"), Result.JsonObject->HasField(TEXT("structuredContent")));
						const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(Result.JsonObject, TEXT("text"));
						if (TestEqual(TEXT("one diagnostic replaces producer output"), Blocks.Num(), 1))
						{
							FString Diagnostic;
							TestTrue(TEXT("diagnostic text exists"), Blocks[0]->TryGetStringField(TEXT("text"), Diagnostic));
							TestTrue(TEXT("diagnostic identifies tool and slot"), Diagnostic.Contains(TEXT("tool 'Base64Tool' result at pointer '/returnValue'")));
						}
					}
					const TUniquePtr<FHttpServerResponse> Response = FServerAccessor::CreateResultResponse(MakeShared<FJsonValueString>(TEXT("base64")), MakeShared<FJsonValueObject>(Result.JsonObject), Version, TEXT("tools/call"));
					if (!TestTrue(TEXT("production response exists"), Response.IsValid())) { return; }
					TestEqual(TEXT("media validation remains a tool response"), Response->Code, EHttpServerResponseCodes::Ok);
					const FString Body(FUTF8ToTCHAR(reinterpret_cast<const ANSICHAR*>(Response->Body.GetData()), Response->Body.Num()));
					const TSharedPtr<FJsonObject> Envelope = ParseObject(Body);
					if (!TestTrue(TEXT("production response is JSON"), Envelope.IsValid())) { return; }
					TestFalse(TEXT("media validation is not a protocol error"), Envelope->HasField(TEXT("error")));
					const TSharedPtr<FJsonObject>* PublishedResult = nullptr;
					if (!TestTrue(TEXT("production response contains a result"), Envelope->TryGetObjectField(TEXT("result"), PublishedResult) && PublishedResult && PublishedResult->IsValid())) { return; }
					if (!PublishedResult) { return; }
					bool bPublishedError = false;
					(*PublishedResult)->TryGetBoolField(TEXT("isError"), bPublishedError);
					TestEqual(TEXT("production preserves tool error state"), bPublishedError, !Case.bValid);
				});
			}
			It(FString::Printf(TEXT("%s discards partial extraction"), ToString(Version)), [this, Version]
			{
				const TSharedRef<FJsonObject> ArraySchema = MakeShared<FJsonObject>();
				ArraySchema->SetStringField(TEXT("type"), TEXT("array"));
				ArraySchema->SetObjectField(TEXT("items"), MakeMediaStructSchema(TEXT("ToolsetImage")));
				const TArray<TSharedPtr<FJsonValue>> Images = {MakeShared<FJsonValueObject>(MakeMediaJson(TEXT("image/png"), TEXT("AA=="))), MakeShared<FJsonValueObject>(MakeMediaJson(TEXT("image/png"), TEXT("AB==")))};
				AddExpectedError(TEXT("media slot 'data' is not canonical Base64"), EAutomationExpectedErrorFlags::Contains, 1);
				const FModelContextProtocolToolResult Result = Transform(SerializeReturnValue(MakeShared<FJsonValueArray>(Images)), MakeReturnValueOutputSchema(ArraySchema), TEXT("Base64Tool"), Version);
				if (!TestTrue(TEXT("adapter result exists"), Result.JsonObject.IsValid())) { return; }
				bool bIsError = false;
				TestTrue(TEXT("error field exists"), Result.JsonObject->TryGetBoolField(TEXT("isError"), bIsError));
				TestTrue(TEXT("second invalid slot rejects the result"), bIsError);
				TestEqual(TEXT("first valid image is not published"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 0);
				TestFalse(TEXT("partial structured output is not published"), Result.JsonObject->HasField(TEXT("structuredContent")));
				const TArray<TSharedPtr<FJsonObject>> Blocks = ContentBlocksOfType(Result.JsonObject, TEXT("text"));
				if (TestEqual(TEXT("one diagnostic replaces the array"), Blocks.Num(), 1))
				{
					FString Diagnostic;
					TestTrue(TEXT("diagnostic text exists"), Blocks[0]->TryGetStringField(TEXT("text"), Diagnostic));
					TestTrue(TEXT("diagnostic identifies second slot"), Diagnostic.Contains(TEXT("'/returnValue/1'")));
				}
			});
			for (const bool bWrapped : {false, true})
			{
				It(FString::Printf(TEXT("%s %s POST rejects malformed media"), ToString(Version), bWrapped ? TEXT("wrapped") : TEXT("direct")), [this, Version, bWrapped]
				{
					UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
					if (!TestNotNull(TEXT("toolset registry exists"), Registry)) { return; }
					UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
					const bool bPreviousToolSearch = Settings->bEnableToolSearch;
					const EProtocolVersion PreviousMaximumProtocolVersion = Settings->MaximumProtocolVersion;
					Settings->MaximumProtocolVersion = Version;
					Settings->bEnableToolSearch = bWrapped;
					OnToolSearchEnabledChanged().Broadcast();
					ON_SCOPE_EXIT { Settings->MaximumProtocolVersion = PreviousMaximumProtocolVersion; Settings->bEnableToolSearch = bPreviousToolSearch; OnToolSearchEnabledChanged().Broadcast(); };
					const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
					Toolset->OutputSchema = MakeReturnValueOutputSchema(MakeMediaStructSchema(TEXT("ToolsetImage")));
					Toolset->JsonResult = SerializeReturnValueObject(MakeMediaJson(TEXT("image/png"), TEXT("AB==")));
					if (!TestTrue(TEXT("test toolset registers"), Registry->RegisterToolset(Toolset))) { return; }
					ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
					FModelContextProtocolServer Server;
					const FString SessionId = TEXT("base64-session");
					if (Version != EProtocolVersion::Version2026_07_28) { FServerAccessor::AddInitializedSession(Server, SessionId, Version); }
					const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
					Parameters->SetStringField(TEXT("name"), bWrapped ? TEXT("call_tool") : TEXT("McpOutputContractTest.Result"));
					const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
					if (bWrapped)
					{
						Arguments->SetStringField(TEXT("toolset_name"), Toolset->GetToolsetName());
						Arguments->SetStringField(TEXT("tool_name"), TEXT("Result"));
						Arguments->SetObjectField(TEXT("arguments"), MakeShared<FJsonObject>());
					}
					Parameters->SetObjectField(TEXT("arguments"), Arguments);
					AddExpectedError(TEXT("media slot 'data' is not canonical Base64"), EAutomationExpectedErrorFlags::Contains, 1);
					const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters, Version);
					TestEqual(TEXT("registered producer executes once"), Toolset->InvocationCount, 1);
					if (!TestTrue(TEXT("POST tool result exists"), Result.IsValid())) { return; }
					bool bIsError = false;
					TestTrue(TEXT("POST tool error field exists"), Result->TryGetBoolField(TEXT("isError"), bIsError));
					TestTrue(TEXT("POST reports a tool error"), bIsError);
					TestEqual(TEXT("POST does not publish malformed media"), ContentBlocksOfType(Result, TEXT("image")).Num(), 0);
					TestFalse(TEXT("POST does not publish producer output"), Result->HasField(TEXT("structuredContent")));
				});
			}
		}
	});

	Describe(TEXT("RegisteredOutputContract"), [this]
	{
		for (const bool bWrapped : {false, true})
		{
			for (const FString ResultKind : {TEXT("non-media"), TEXT("image"), TEXT("no-schema")})
			{
				It(FString::Printf(TEXT("%s %s result matches discovery"), bWrapped ? TEXT("wrapped") : TEXT("direct"), *ResultKind), [this, bWrapped, ResultKind]
				{
					using namespace UE::ModelContextProtocol;
					UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
					if (!TestNotNull(TEXT("toolset registry exists"), Registry))
					{
						return;
					}
					UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
					const bool bPreviousToolSearch = Settings->bEnableToolSearch;
					const int32 PreviousPageSize = PaginationPageSize;
					Settings->bEnableToolSearch = bWrapped;
					PaginationPageSize = 0;
					OnToolSearchEnabledChanged().Broadcast();
					ON_SCOPE_EXIT
					{
						Settings->bEnableToolSearch = bPreviousToolSearch;
						PaginationPageSize = PreviousPageSize;
						OnToolSearchEnabledChanged().Broadcast();
					};
					const TSharedRef<FOutputContractTestToolset> Toolset = MakeShared<FOutputContractTestToolset>();
					const bool bImage = ResultKind == TEXT("image");
					const bool bWithSchema = ResultKind != TEXT("no-schema");
					FString ImageData;
					if (bImage)
					{
						const TSharedPtr<FJsonObject> ImageSchema = FJsonSchemaGenerator::UStructToJsonSchemaObject(FToolsetImage::StaticStruct());
						if (!TestTrue(TEXT("image schema generated"), ImageSchema.IsValid()))
						{
							return;
						}
						// Nested image schemas, such as SceneCaptureResult.image, include an empty image as their default.
						ImageSchema->SetObjectField(TEXT("default"), MakeMediaJson(FString(), FString()));
						Toolset->OutputSchema = MakeReturnValueOutputSchema(ImageSchema.ToSharedRef());
						if (bWrapped)
						{
							Toolset->OutputSchema->SetArrayField(TEXT("type"), {MakeShared<FJsonValueString>(TEXT("object")), MakeShared<FJsonValueString>(TEXT("null"))});
						}
						FToolsetImage Image;
						Image.MimeType = TEXT("image/png");
						ImageData = OutputContractImageData;
						Image.Data = ImageData;
						Image.Label = TEXT("primary");
						const TSharedPtr<FJsonObject> ImageJson = FJsonObjectConverter::UStructToJsonObject(Image);
						if (!TestTrue(TEXT("image payload generated"), ImageJson.IsValid()))
						{
							return;
						}
						Toolset->JsonResult = SerializeReturnValueObject(ImageJson.ToSharedRef());
					}
					else
					{
						Toolset->OutputSchema = bWithSchema ? MakeReturnValueOutputSchema(MakeStringSchema()).ToSharedPtr() : nullptr;
						Toolset->JsonResult = bWithSchema ? TEXT("{\"returnValue\":\"ok\"}") : TEXT("plain output");
					}
					const FString ProducerSchemaBefore = bWithSchema ? SerializeValue(MakeShared<FJsonValueObject>(Toolset->OutputSchema)) : FString();
					if (!TestTrue(TEXT("test toolset registers"), Registry->RegisterToolset(Toolset)))
					{
						return;
					}
					ON_SCOPE_EXIT { Registry->UnregisterToolset(Toolset); };
					FModelContextProtocolServer Server;
					const FString SessionId = TEXT("output-contract-session");
					FServerAccessor::AddInitializedSession(Server, SessionId);
					TSharedPtr<FJsonObject> Catalogue;
					if (bWrapped)
					{
						const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
						Arguments->SetArrayField(TEXT("toolset_names"), { MakeShared<FJsonValueString>(Toolset->GetToolsetName()) });
						Arguments->SetBoolField(TEXT("include_schemas"), true);
						const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
						Parameters->SetStringField(TEXT("name"), TEXT("describe_toolsets"));
						Parameters->SetObjectField(TEXT("arguments"), Arguments);
						const TSharedPtr<FJsonObject> DescriptionResult = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters);
						const TArray<TSharedPtr<FJsonObject>> TextBlocks = ContentBlocksOfType(DescriptionResult, TEXT("text"));
						if (!TestEqual(TEXT("toolset description contains one text block"), TextBlocks.Num(), 1))
						{
							return;
						}
						Catalogue = DescribedToolsetOf(ParseObject(TextBlocks[0]->GetStringField(TEXT("text"))), Toolset->GetToolsetName());
					}
					else
					{
						Catalogue = SendRequest(Server, SessionId, TEXT("tools/list"), MakeShared<FJsonObject>());
					}
					if (!TestTrue(TEXT("discovery result is an object"), Catalogue.IsValid()))
					{
						return;
					}
					const TArray<TSharedPtr<FJsonValue>>* Tools = nullptr;
					if (!TestTrue(TEXT("discovery result contains tools"), Catalogue->TryGetArrayField(TEXT("tools"), Tools)))
					{
						return;
					}
					const FString QualifiedName = Toolset->GetToolsetName() + TEXT(".Result");
					TSharedPtr<FJsonObject> ToolDefinition;
					for (const TSharedPtr<FJsonValue>& Value : *Tools)
					{
						const TSharedPtr<FJsonObject>* Tool = nullptr;
						if (Value.IsValid() && Value->TryGetObject(Tool) && (*Tool)->GetStringField(TEXT("name")) == QualifiedName)
						{
							ToolDefinition = *Tool;
							break;
						}
					}
					if (!TestTrue(TEXT("discovery contains the registered tool"), ToolDefinition.IsValid()))
					{
						return;
					}
					TestEqual(TEXT("output schema presence matches the declaration"), ToolDefinition->HasField(TEXT("outputSchema")), bWithSchema);
					const TSharedRef<FJsonObject> InnerArguments = MakeShared<FJsonObject>();
					InnerArguments->SetStringField(TEXT("marker"), TEXT("preserved"));
					const TSharedRef<FJsonObject> Parameters = MakeShared<FJsonObject>();
					Parameters->SetStringField(TEXT("name"), bWrapped ? TEXT("call_tool") : QualifiedName);
					if (bWrapped)
					{
						const TSharedRef<FJsonObject> Arguments = MakeShared<FJsonObject>();
						Arguments->SetStringField(TEXT("toolset_name"), Toolset->GetToolsetName());
						Arguments->SetStringField(TEXT("tool_name"), TEXT("Result"));
						Arguments->SetObjectField(TEXT("arguments"), InnerArguments);
						Parameters->SetObjectField(TEXT("arguments"), Arguments);
					}
					else
					{
						Parameters->SetObjectField(TEXT("arguments"), InnerArguments);
					}
					const TSharedPtr<FJsonObject> Result = SendRequest(Server, SessionId, TEXT("tools/call"), Parameters);
					TestEqual(TEXT("the registry executes the tool once"), Toolset->InvocationCount, 1);
					TestEqual(TEXT("the registry receives the tool name"), Toolset->ReceivedToolName, TEXT("Result"));
					const TSharedPtr<FJsonObject> ReceivedArguments = ParseObject(Toolset->ReceivedArguments);
					if (TestTrue(TEXT("the registry receives object arguments"), ReceivedArguments.IsValid()))
					{
						TestEqual(TEXT("the registry receives the supplied arguments"), ReceivedArguments->GetStringField(TEXT("marker")), TEXT("preserved"));
					}
					if (!Result.IsValid())
					{
						return;
					}
					bool bIsError = false;
					Result->TryGetBoolField(TEXT("isError"), bIsError);
					TestFalse(TEXT("valid producer output succeeds"), bIsError);
					if (bWithSchema)
					{
						const FString ProducerSchemaAfter = SerializeValue(MakeShared<FJsonValueObject>(Toolset->OutputSchema));
						TestEqual(TEXT("discovery and dispatch preserve the shared producer schema"), ProducerSchemaAfter, ProducerSchemaBefore);
						const TSharedPtr<FJsonValue> DeclaredType = ResolvePointer(ToolDefinition, TEXT("/outputSchema/properties/returnValue/type"));
						const TSharedPtr<FJsonValue> ReturnValue = ResolvePointer(Result, TEXT("/structuredContent/returnValue"));
						if (TestTrue(TEXT("discovery declares the result type"), DeclaredType.IsValid()) && TestTrue(TEXT("the result contains structured output"), ReturnValue.IsValid()))
						{
							const FString ActualType = ReturnValue->Type == EJson::Object ? TEXT("object") : ReturnValue->Type == EJson::String ? TEXT("string") : TEXT("other");
							if (bImage)
							{
								TestEqual(TEXT("media output publishes a nullable type"), DeclaredType->Type, EJson::Array);
								if (DeclaredType->Type == EJson::Array)
								{
									const TArray<TSharedPtr<FJsonValue>>& Types = DeclaredType->AsArray();
									TestTrue(TEXT("media output permits objects"), Types.ContainsByPredicate([](const TSharedPtr<FJsonValue>& Value) { return Value.IsValid() && Value->Type == EJson::String && Value->AsString() == TEXT("object"); }));
									TestTrue(TEXT("media output permits null"), Types.ContainsByPredicate([](const TSharedPtr<FJsonValue>& Value) { return Value.IsValid() && Value->Type == EJson::String && Value->AsString() == TEXT("null"); }));
								}
								TestTrue(TEXT("media output declares uri"), ResolvePointer(ToolDefinition, TEXT("/outputSchema/properties/returnValue/properties/uri")).IsValid());
								TestFalse(TEXT("media output does not declare data"), ResolvePointer(ToolDefinition, TEXT("/outputSchema/properties/returnValue/properties/data")).IsValid());
								for (const TCHAR* Field : {TEXT("mimeType"), TEXT("label"), TEXT("cameraPosition"), TEXT("cameraRotation"), TEXT("fOVDegrees")})
								{
									TestTrue(FString::Printf(TEXT("media output declares %s"), Field), ResolvePointer(ToolDefinition, FString::Printf(TEXT("/outputSchema/properties/returnValue/properties/%s"), Field)).IsValid());
								}
								TestFalse(TEXT("media output omits the image default"), ResolvePointer(ToolDefinition, TEXT("/outputSchema/properties/returnValue/default")).IsValid());
								const TSharedPtr<FJsonValue> Required = ResolvePointer(ToolDefinition, TEXT("/outputSchema/properties/returnValue/required"));
								TestTrue(TEXT("media output requires only uri"), Required.IsValid() && Required->Type == EJson::Array && Required->AsArray().Num() == 1 && Required->AsArray()[0]->AsString() == TEXT("uri"));
								TestTrue(TEXT("media output contains a URI"), GetImageSlotUri(ReturnValue).StartsWith(TEXT("urn:toolresult:")));
							}
							else
							{
								TestEqual(TEXT("structured output matches the published type"), ActualType, DeclaredType->AsString());
							}
						}
					}
					else
					{
						const TArray<TSharedPtr<FJsonObject>> TextBlocks = ContentBlocksOfType(Result, TEXT("text"));
						if (TestEqual(TEXT("undeclared output remains text"), TextBlocks.Num(), 1))
						{
							TestEqual(TEXT("undeclared output text is preserved"), TextBlocks[0]->GetStringField(TEXT("text")), Toolset->JsonResult);
						}
					}
					const TArray<TSharedPtr<FJsonObject>> ImageBlocks = ContentBlocksOfType(Result, TEXT("image"));
					TestEqual(TEXT("image content follows the producer output"), ImageBlocks.Num(), bImage ? 1 : 0);
					if (bImage && ImageBlocks.Num() == 1)
					{
						TestEqual(TEXT("image bytes are preserved"), ImageBlocks[0]->GetStringField(TEXT("data")), ImageData);
					}
				});
			}
		}
	});

	Describe(TEXT("OutputContract"), [this]
	{
		It(TEXT("decodes the shared PNG fixture"), [this]
		{
			TArray<uint8> Compressed;
			if (!TestTrue(TEXT("the image fixture is Base64"), FBase64::Decode(OutputContractImageData, Compressed))) { return; }
			IImageWrapperModule& ImageWrapperModule = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
			const TSharedPtr<IImageWrapper> Image = ImageWrapperModule.CreateImageWrapper(EImageFormat::PNG);
			if (!TestTrue(TEXT("the PNG decoder exists"), Image.IsValid())) { return; }
			if (!TestTrue(TEXT("the fixture has a PNG header"), Image->SetCompressed(Compressed.GetData(), Compressed.Num()))) { return; }
			TestEqual(TEXT("the fixture is one pixel wide"), Image->GetWidth(), int64(1));
			TestEqual(TEXT("the fixture is one pixel high"), Image->GetHeight(), int64(1));
			TArray64<uint8> Pixels;
			if (!TestTrue(TEXT("the PNG fixture decodes"), Image->GetRaw(Pixels))) { return; }
			TestTrue(TEXT("the decoder returns pixel data"), !Pixels.IsEmpty());
		});

		It(TEXT("returns structured content for an advertised non-media schema"), [this]
		{
			const TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(MakeStringSchema());
			const FString JsonString = TEXT("{\"returnValue\":\"ok\"}");
			const FModelContextProtocolToolResult Result = Transform(JsonString, OutputSchema);
			const TSharedPtr<FJsonValue> ReturnValue = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue"));
			if (TestTrue(TEXT("advertised output has structuredContent"), ReturnValue.IsValid()))
			{
				TestEqual(TEXT("returnValue matches the advertised string type"), ReturnValue->Type, EJson::String);
				TestEqual(TEXT("returnValue is preserved"), ReturnValue->AsString(), TEXT("ok"));
			}
			const TArray<TSharedPtr<FJsonObject>> TextBlocks = ContentBlocksOfType(Result.JsonObject, TEXT("text"));
			if (TestEqual(TEXT("one compatibility text block"), TextBlocks.Num(), 1))
			{
				TestEqual(TEXT("compatibility text preserves the result"), TextBlocks[0]->GetStringField(TEXT("text")), JsonString);
			}
		});

		It(TEXT("keeps an image slot's metadata beside its URI"), [this]
		{
			const TSharedPtr<FJsonObject> ImageSchema = FJsonSchemaGenerator::UStructToJsonSchemaObject(FToolsetImage::StaticStruct());
			if (!TestTrue(TEXT("image schema generated"), ImageSchema.IsValid()))
			{
				return;
			}
			const TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(ImageSchema.ToSharedRef());
			FToolsetImage Image;
			Image.MimeType = TEXT("image/png");
			Image.Data = OutputContractImageData;
			Image.Label = TEXT("primary");
			Image.CameraPosition = FVector(1.0, 2.0, 3.0);
			Image.FOVDegrees = 90.0f;
			const TSharedPtr<FJsonObject> ImageJson = FJsonObjectConverter::UStructToJsonObject(Image);
			if (!TestTrue(TEXT("image payload generated"), ImageJson.IsValid()))
			{
				return;
			}
			const FModelContextProtocolToolResult Result = Transform(SerializeReturnValueObject(ImageJson.ToSharedRef()), OutputSchema);
			TestEqual(TEXT("one image content block"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 1);
			const TSharedPtr<FJsonValue> ReturnValue = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue"));
			if (TestTrue(TEXT("image slot exists"), ReturnValue.IsValid()))
			{
				TestTrue(TEXT("the image slot contains a generated URI"), GetImageSlotUri(ReturnValue).StartsWith(TEXT("urn:toolresult:")));
				const TSharedPtr<FJsonValue> MimeType = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/mimeType"));
				TestEqual(TEXT("the image slot keeps the MIME type"), MimeType.IsValid() ? MimeType->AsString() : FString(), FString(TEXT("image/png")));
				const TSharedPtr<FJsonValue> Label = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/label"));
				TestEqual(TEXT("the image slot keeps the label"), Label.IsValid() ? Label->AsString() : FString(), FString(TEXT("primary")));
				TestTrue(TEXT("the image slot keeps the camera position"), ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/cameraPosition")).IsValid());
				const TSharedPtr<FJsonValue> FieldOfView = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/fOVDegrees"));
				TestEqual(TEXT("the image slot keeps the field of view"), FieldOfView.IsValid() ? FieldOfView->AsNumber() : 0.0, 90.0);
			}
		});

		It(TEXT("gives a root image a URI"), [this]
		{
			const TSharedRef<FJsonObject> OutputSchema = MakeMediaStructSchema(TEXT("ToolsetImage"));
			FString JsonString;
			const TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&JsonString);
			FJsonSerializer::Serialize(MakeMediaJson(TEXT("image/png"), OutputContractImageData), Writer);
			const FModelContextProtocolToolResult Result = Transform(JsonString, OutputSchema, TEXT("RootImage"), UE::ModelContextProtocol::EProtocolVersion::Version2026_07_28);
			TestEqual(TEXT("one root image content block"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 1);
			const TSharedPtr<FJsonValue> RootValue = Result.JsonObject->TryGetField(TEXT("structuredContent"));
			if (TestTrue(TEXT("root image structured content exists"), RootValue.IsValid()))
			{
				TestTrue(TEXT("the root image contains a generated URI"), GetImageSlotUri(RootValue).StartsWith(TEXT("urn:toolresult:RootImage:")));
			}
		});

		It(TEXT("gives an image array item a URI"), [this]
		{
			const TSharedRef<FJsonObject> ArraySchema = MakeShared<FJsonObject>();
			ArraySchema->SetStringField(TEXT("type"), TEXT("array"));
			ArraySchema->SetObjectField(TEXT("items"), MakeMediaStructSchema(TEXT("ToolsetImage")));
			const TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(ArraySchema);
			const TArray<TSharedPtr<FJsonValue>> Images = {MakeShared<FJsonValueObject>(MakeMediaJson(TEXT("image/png"), OutputContractImageData))};
			const FModelContextProtocolToolResult Result = Transform(SerializeReturnValue(MakeShared<FJsonValueArray>(Images)), OutputSchema);
			TestEqual(TEXT("one image content block"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 1);
			const TSharedPtr<FJsonValue> Image = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/0"));
			if (TestTrue(TEXT("image array item exists"), Image.IsValid()))
			{
				TestTrue(TEXT("the image item contains a generated URI"), GetImageSlotUri(Image).StartsWith(TEXT("urn:toolresult:")));
			}
		});

		It(TEXT("pairs each image block with its slot through the block's _meta uri"), [this]
		{
			const TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
			Properties->SetObjectField(TEXT("first"), MakeMediaStructSchema(TEXT("ToolsetImage")));
			Properties->SetObjectField(TEXT("second"), MakeMediaStructSchema(TEXT("ToolsetImage")));
			const TSharedRef<FJsonObject> PairSchema = MakeShared<FJsonObject>();
			PairSchema->SetStringField(TEXT("type"), TEXT("object"));
			PairSchema->SetObjectField(TEXT("properties"), Properties);
			const TSharedRef<FJsonObject> Pair = MakeShared<FJsonObject>();
			Pair->SetObjectField(TEXT("second"), MakeMediaJson(TEXT("image/png"), TEXT("AA==")));
			Pair->SetObjectField(TEXT("first"), MakeMediaJson(TEXT("image/png"), OutputContractImageData));
			const FModelContextProtocolToolResult Result = Transform(SerializeReturnValueObject(Pair), MakeReturnValueOutputSchema(PairSchema));
			const TArray<TSharedPtr<FJsonObject>> ImageBlocks = ContentBlocksOfType(Result.JsonObject, TEXT("image"));
			if (!TestEqual(TEXT("two image content blocks"), ImageBlocks.Num(), 2))
			{
				return;
			}
			for (const TPair<const TCHAR*, FString>& Slot : {TPair<const TCHAR*, FString>(TEXT("first"), OutputContractImageData), TPair<const TCHAR*, FString>(TEXT("second"), FString(TEXT("AA==")))})
			{
				const FString SlotUri = GetImageSlotUri(ResolvePointer(Result.JsonObject, FString::Printf(TEXT("/structuredContent/returnValue/%s"), Slot.Key)));
				const TSharedPtr<FJsonObject>* Block = ImageBlocks.FindByPredicate([&SlotUri](const TSharedPtr<FJsonObject>& Candidate)
				{
					const TSharedPtr<FJsonObject>* Metadata = nullptr;
					FString BlockUri;
					return Candidate->TryGetObjectField(TEXT("_meta"), Metadata) && (*Metadata)->TryGetStringField(TEXT("uri"), BlockUri) && BlockUri == SlotUri;
				});
				if (TestTrue(FString::Printf(TEXT("an image block carries the %s slot URI"), Slot.Key), !SlotUri.IsEmpty() && Block != nullptr) && Block != nullptr)
				{
					TestEqual(FString::Printf(TEXT("the %s slot's block holds its bytes"), Slot.Key), (*Block)->GetStringField(TEXT("data")), Slot.Value);
				}
			}
		});

		It(TEXT("returns structured content when an optional image is absent"), [this]
		{
			const TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(MakeMediaStructSchema(TEXT("ToolsetImage")));
			const FModelContextProtocolToolResult Result = Transform(TEXT("{}"), OutputSchema);
			const TSharedPtr<FJsonObject>* StructuredContent = nullptr;
			if (TestTrue(TEXT("valid empty object has structuredContent"), Result.JsonObject->TryGetObjectField(TEXT("structuredContent"), StructuredContent)))
			{
				TestEqual(TEXT("optional field stays absent"), (*StructuredContent)->Values.Num(), 0);
			}
			TestEqual(TEXT("no image content block"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 0);
		});

		It(TEXT("does not report malformed declared output as success"), [this]
		{
			const TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(MakeStringSchema());
			const FModelContextProtocolToolResult Result = Transform(TEXT("not JSON"), OutputSchema);
			bool bIsError = false;
			Result.JsonObject->TryGetBoolField(TEXT("isError"), bIsError);
			TestTrue(TEXT("invalid declared output produces a tool error"), bIsError);
		});

		It(TEXT("uses matching field names for generated image schemas and payloads"), [this]
		{
			const TSharedPtr<FJsonObject> ImageSchema = FJsonSchemaGenerator::UStructToJsonSchemaObject(FToolsetImage::StaticStruct());
			FToolsetImage Image;
			Image.MimeType = TEXT("image/png");
			Image.Data = TEXT("AA==");
			Image.Label = TEXT("primary");
			const TSharedPtr<FJsonObject> ImageJson = FJsonObjectConverter::UStructToJsonObject(Image);
			if (!TestTrue(TEXT("image schema generated"), ImageSchema.IsValid()) || !TestTrue(TEXT("image payload generated"), ImageJson.IsValid()))
			{
				return;
			}
			const TSharedPtr<FJsonObject>* Properties = nullptr;
			if (TestTrue(TEXT("schema properties exist"), ImageSchema->TryGetObjectField(TEXT("properties"), Properties)))
			{
				for (const TCHAR* Field : {TEXT("mimeType"), TEXT("data"), TEXT("label")})
				{
					TestTrue(FString::Printf(TEXT("schema declares %s"), Field), (*Properties)->HasField(Field));
					TestTrue(FString::Printf(TEXT("payload contains %s"), Field), ImageJson->HasField(Field));
				}
			}
		});
	});

	It(TEXT("preserves embedded nulls in media property names"), [this]
	{
		const TCHAR Characters[] = {TEXT('a'), TCHAR(0), TEXT('b')};
		const FString Key = FString::ConstructFromPtrSize(Characters, UE_ARRAY_COUNT(Characters));
		const TSharedRef<FJsonObject> Schema = MakeShared<FJsonObject>();
		Schema->SetStringField(TEXT("type"), TEXT("object"));
		const TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
		Properties->SetObjectField(Key, MakeMediaStructSchema(TEXT("ToolsetImage")));
		Schema->SetObjectField(TEXT("properties"), Properties);

		const FString Json = TEXT("{\"returnValue\":{\"a\":\"unchanged\",\"a\\u0000b\":{\"mimeType\":\"image/png\",\"data\":\"AA==\"}}}");
		const FModelContextProtocolToolResult Result = Transform(Json, MakeReturnValueOutputSchema(Schema));
		TestEqual(TEXT("the complete key selects the media slot"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 1);
		const TSharedPtr<FJsonValue> Sibling = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/a"));
		if (TestTrue(TEXT("the sibling remains present"), Sibling.IsValid()))
		{
			TestEqual(TEXT("the sibling remains unchanged"), Sibling->AsString(), TEXT("unchanged"));
		}
	});

	Describe(TEXT("with no media in the output schema"), [this]
	{
		It(TEXT("keeps TextContent byte-identical while adding structuredContent"), [this]
		{
			TSharedRef<FJsonObject> NonMediaSchema = MakeShared<FJsonObject>();
			NonMediaSchema->SetStringField(TEXT("type"), TEXT("object"));
			NonMediaSchema->SetStringField(TEXT("title"), TEXT("PlainResult"));
			TSharedRef<FJsonObject> Properties = MakeShared<FJsonObject>();
			Properties->SetObjectField(TEXT("Status"), MakeStringSchema());
			NonMediaSchema->SetObjectField(TEXT("properties"), Properties);
			TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(NonMediaSchema);

			TSharedRef<FJsonObject> PayloadInner = MakeShared<FJsonObject>();
			PayloadInner->SetStringField(TEXT("Status"), TEXT("ok"));
			const FString JsonString = SerializeReturnValueObject(PayloadInner);

			FModelContextProtocolToolResult Result = Transform(JsonString, OutputSchema);
			FModelContextProtocolToolResult Expected = UE::ModelContextProtocol::MakeTextResult(JsonString);

			if (!TestTrue(TEXT("the transformed result object exists"), Result.JsonObject.IsValid())) { return; }
			const TSharedPtr<FJsonValue> Content = Result.JsonObject->TryGetField(TEXT("content"));
			const TSharedPtr<FJsonValue> ExpectedContent = Expected.JsonObject->TryGetField(TEXT("content"));
			if (!TestTrue(TEXT("the transformed content exists"), Content.IsValid()) || !TestTrue(TEXT("the expected content exists"), ExpectedContent.IsValid())) { return; }
			TestEqual(TEXT("content is byte-identical"), SerializeValue(Content), SerializeValue(ExpectedContent));
			TestTrue(TEXT("declared output includes structured content"), Result.JsonObject->HasTypedField<EJson::Object>(TEXT("structuredContent")));
		});

		It(TEXT("returns MakeTextResult fallback when the OutputSchema is null"), [this]
		{
			const FString JsonString = TEXT("{\"returnValue\": {\"Status\": \"ok\"}}");
			FModelContextProtocolToolResult Result = Transform(JsonString, nullptr);
			TestTrue(TEXT("result valid"), Result.JsonObject.IsValid());
			TestEqual(TEXT("text-only content"), ContentBlocksOfType(Result.JsonObject, TEXT("text")).Num(), 1);
			TestEqual(TEXT("no extracted media"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 0);
		});
	});

	Describe(TEXT("with a top-level FToolsetImage return type"), [this]
	{
		It(TEXT("extracts the bytes into an ImageContent block and gives returnValue a URI"), [this]
		{
			TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(MakeMediaStructSchema(TEXT("ToolsetImage")));
			const FString JsonString = SerializeReturnValueObject(MakeMediaJson(TEXT("image/png"), TEXT("YWJjMTIz")));

			FModelContextProtocolToolResult Result = Transform(JsonString, OutputSchema, TEXT("CaptureViewport"));

			const TArray<TSharedPtr<FJsonObject>> ImageBlocks = ContentBlocksOfType(Result.JsonObject, TEXT("image"));
			TestEqual(TEXT("one ImageContent block"), ImageBlocks.Num(), 1);
			if (ImageBlocks.Num() == 1)
			{
				FString Mime, Data;
				ImageBlocks[0]->TryGetStringField(TEXT("mimeType"), Mime);
				ImageBlocks[0]->TryGetStringField(TEXT("data"), Data);
				TestEqual(TEXT("mimeType preserved"), Mime, TEXT("image/png"));
				TestEqual(TEXT("base64 data preserved"), Data, TEXT("YWJjMTIz"));
			}

			TSharedPtr<FJsonValue> ReturnValue = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue"));
			if (TestTrue(TEXT("returnValue present in structuredContent"), ReturnValue.IsValid()))
			{
				const FString Uri = GetImageSlotUri(ReturnValue);
				TestTrue(TEXT("URI starts with urn:toolresult:<Tool>"), Uri.StartsWith(TEXT("urn:toolresult:CaptureViewport:")));
				TestTrue(TEXT("URI ends with the JSON Pointer slot path"), Uri.EndsWith(TEXT(":/returnValue")));
			}
		});
	});

	Describe(TEXT("with FToolsetImage nested in a struct"), [this]
	{
		It(TEXT("extracts the nested slot, leaves sibling fields intact, and stamps the JSON Pointer in the URI"), [this]
		{
			TSharedRef<FJsonObject> InnerSchema = MakeShared<FJsonObject>();
			InnerSchema->SetStringField(TEXT("type"), TEXT("object"));
			InnerSchema->SetStringField(TEXT("title"), TEXT("CaptureResult"));
			TSharedRef<FJsonObject> InnerProps = MakeShared<FJsonObject>();
			InnerProps->SetObjectField(TEXT("Caption"), MakeStringSchema());
			InnerProps->SetObjectField(TEXT("Thumbnail"), MakeMediaStructSchema(TEXT("ToolsetImage")));
			InnerSchema->SetObjectField(TEXT("properties"), InnerProps);
			TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(InnerSchema);

			TSharedRef<FJsonObject> InnerValue = MakeShared<FJsonObject>();
			InnerValue->SetStringField(TEXT("Caption"), TEXT("hello"));
			InnerValue->SetObjectField(TEXT("Thumbnail"), MakeMediaJson(TEXT("image/jpeg"), TEXT("ZmFrZQ==")));
			const FString JsonString = SerializeReturnValueObject(InnerValue);

			FModelContextProtocolToolResult Result = Transform(JsonString, OutputSchema, TEXT("CaptureAsset"));

			TestEqual(TEXT("one ImageContent block"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 1);

			TSharedPtr<FJsonValue> Caption = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/Caption"));
			if (TestTrue(TEXT("Caption preserved"), Caption.IsValid()))
			{
				FString CaptionString;
				Caption->TryGetString(CaptionString);
				TestEqual(TEXT("Caption value"), CaptionString, TEXT("hello"));
			}

			TSharedPtr<FJsonValue> Thumbnail = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/Thumbnail"));
			if (TestTrue(TEXT("Thumbnail slot present"), Thumbnail.IsValid()))
			{
				const FString Uri = GetImageSlotUri(Thumbnail);
				TestTrue(TEXT("URI ends with the JSON Pointer nested path"), Uri.EndsWith(TEXT(":/returnValue/Thumbnail")));
			}
		});
	});

	Describe(TEXT("with FToolsetImage deeply nested"), [this]
	{
		It(TEXT("walks struct-in-struct and emits the URI at the deep path"), [this]
		{
			TSharedRef<FJsonObject> ImageNode = MakeMediaStructSchema(TEXT("ToolsetImage"));

			TSharedRef<FJsonObject> InnerStruct = MakeShared<FJsonObject>();
			InnerStruct->SetStringField(TEXT("type"), TEXT("object"));
			TSharedRef<FJsonObject> InnerProps = MakeShared<FJsonObject>();
			InnerProps->SetObjectField(TEXT("Image"), ImageNode);
			InnerStruct->SetObjectField(TEXT("properties"), InnerProps);

			TSharedRef<FJsonObject> OuterStruct = MakeShared<FJsonObject>();
			OuterStruct->SetStringField(TEXT("type"), TEXT("object"));
			TSharedRef<FJsonObject> OuterProps = MakeShared<FJsonObject>();
			OuterProps->SetObjectField(TEXT("Container"), InnerStruct);
			OuterStruct->SetObjectField(TEXT("properties"), OuterProps);

			TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(OuterStruct);

			TSharedRef<FJsonObject> Container = MakeShared<FJsonObject>();
			Container->SetObjectField(TEXT("Image"), MakeMediaJson(TEXT("image/png"), TEXT("AAAA")));
			TSharedRef<FJsonObject> Outer = MakeShared<FJsonObject>();
			Outer->SetObjectField(TEXT("Container"), Container);
			const FString JsonString = SerializeReturnValueObject(Outer);

			FModelContextProtocolToolResult Result = Transform(JsonString, OutputSchema);
			TestEqual(TEXT("one ImageContent block"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 1);

			TSharedPtr<FJsonValue> Slot = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/Container/Image"));
			if (TestTrue(TEXT("deep slot present"), Slot.IsValid()))
			{
				TestTrue(TEXT("URI ends with the JSON Pointer deep path"), GetImageSlotUri(Slot).EndsWith(TEXT(":/returnValue/Container/Image")));
			}
		});
	});

	Describe(TEXT("with an array of FToolsetImage"), [this]
	{
		It(TEXT("extracts every element, indexes paths by position, and produces a block per element"), [this]
		{
			TSharedRef<FJsonObject> ArraySchema = MakeShared<FJsonObject>();
			ArraySchema->SetStringField(TEXT("type"), TEXT("array"));
			ArraySchema->SetObjectField(TEXT("items"), MakeMediaStructSchema(TEXT("ToolsetImage")));
			TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(ArraySchema);

			TArray<TSharedPtr<FJsonValue>> Array;
			Array.Add(MakeShared<FJsonValueObject>(MakeMediaJson(TEXT("image/png"), TEXT("aaaa"))));
			Array.Add(MakeShared<FJsonValueObject>(MakeMediaJson(TEXT("image/jpeg"), TEXT("bbbb"))));
			const FString JsonString = SerializeReturnValue(MakeShared<FJsonValueArray>(Array));

			FModelContextProtocolToolResult Result = Transform(JsonString, OutputSchema);

			const TArray<TSharedPtr<FJsonObject>> ImageBlocks = ContentBlocksOfType(Result.JsonObject, TEXT("image"));
			TestEqual(TEXT("two ImageContent blocks"), ImageBlocks.Num(), 2);
			if (ImageBlocks.Num() == 2)
			{
				FString FirstMime, SecondMime;
				ImageBlocks[0]->TryGetStringField(TEXT("mimeType"), FirstMime);
				ImageBlocks[1]->TryGetStringField(TEXT("mimeType"), SecondMime);
				TestEqual(TEXT("first mime"), FirstMime, TEXT("image/png"));
				TestEqual(TEXT("second mime"), SecondMime, TEXT("image/jpeg"));
			}

			TSharedPtr<FJsonValue> Slot0 = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/0"));
			TSharedPtr<FJsonValue> Slot1 = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/1"));
			TestTrue(TEXT("slot 0 URI uses JSON Pointer index"), GetImageSlotUri(Slot0).EndsWith(TEXT(":/returnValue/0")));
			TestTrue(TEXT("slot 1 URI uses JSON Pointer index"), GetImageSlotUri(Slot1).EndsWith(TEXT(":/returnValue/1")));
		});
	});

	Describe(TEXT("with multiple sibling media slots of different mimeTypes"), [this]
	{
		It(TEXT("preserves each slot's mimeType on its corresponding extracted block"), [this]
		{
			TSharedRef<FJsonObject> InnerSchema = MakeShared<FJsonObject>();
			InnerSchema->SetStringField(TEXT("type"), TEXT("object"));
			TSharedRef<FJsonObject> InnerProps = MakeShared<FJsonObject>();
			InnerProps->SetObjectField(TEXT("Png"), MakeMediaStructSchema(TEXT("ToolsetImage")));
			InnerProps->SetObjectField(TEXT("Jpeg"), MakeMediaStructSchema(TEXT("ToolsetImage")));
			InnerSchema->SetObjectField(TEXT("properties"), InnerProps);
			TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(InnerSchema);

			TSharedRef<FJsonObject> InnerValue = MakeShared<FJsonObject>();
			InnerValue->SetObjectField(TEXT("Png"), MakeMediaJson(TEXT("image/png"), TEXT("AA==")));
			InnerValue->SetObjectField(TEXT("Jpeg"), MakeMediaJson(TEXT("image/jpeg"), TEXT("BA==")));
			const FString JsonString = SerializeReturnValueObject(InnerValue);

			FModelContextProtocolToolResult Result = Transform(JsonString, OutputSchema);

			TSet<FString> SeenMimes;
			for (const TSharedPtr<FJsonObject>& Block : ContentBlocksOfType(Result.JsonObject, TEXT("image")))
			{
				FString Mime;
				Block->TryGetStringField(TEXT("mimeType"), Mime);
				SeenMimes.Add(Mime);
			}
			TestTrue(TEXT("PNG block emitted"), SeenMimes.Contains(TEXT("image/png")));
			TestTrue(TEXT("JPEG block emitted"), SeenMimes.Contains(TEXT("image/jpeg")));
		});
	});

	Describe(TEXT("when a marked slot's runtime value is malformed"), [this]
	{
		It(TEXT("fails the whole call via MakeErrorResult; no partial extraction"), [this]
		{
			TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(MakeMediaStructSchema(TEXT("ToolsetImage")));
			TSharedRef<FJsonObject> InnerValue = MakeShared<FJsonObject>();
			InnerValue->SetStringField(TEXT("mimeType"), TEXT("image/png"));
			InnerValue->SetStringField(TEXT("data"), TEXT(""));  // empty
			const FString JsonString = SerializeReturnValueObject(InnerValue);

			FModelContextProtocolToolResult Result = Transform(JsonString, OutputSchema);
			if (TestTrue(TEXT("result valid"), Result.JsonObject.IsValid()))
			{
				bool bIsError = false;
				Result.JsonObject->TryGetBoolField(TEXT("isError"), bIsError);
				TestTrue(TEXT("isError set"), bIsError);
			}
			TestEqual(TEXT("no ImageContent emitted"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 0);
		});
	});

	Describe(TEXT("URI uniqueness"), [this]
	{
		It(TEXT("two consecutive calls with identical inputs produce different URIs (per-call correlation id)"), [this]
		{
			TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(MakeMediaStructSchema(TEXT("ToolsetImage")));
			const FString JsonString = SerializeReturnValueObject(MakeMediaJson(TEXT("image/png"), TEXT("WA==")));

			FModelContextProtocolToolResult ResultA = Transform(JsonString, OutputSchema);
			FModelContextProtocolToolResult ResultB = Transform(JsonString, OutputSchema);

			TSharedPtr<FJsonValue> SlotA = ResolvePointer(ResultA.JsonObject, TEXT("/structuredContent/returnValue"));
			TSharedPtr<FJsonValue> SlotB = ResolvePointer(ResultB.JsonObject, TEXT("/structuredContent/returnValue"));
			const FString UriA = GetImageSlotUri(SlotA);
			const FString UriB = GetImageSlotUri(SlotB);
			TestTrue(TEXT("first call produces a URI"), UriA.StartsWith(TEXT("urn:toolresult:")));
			TestTrue(TEXT("second call produces a URI"), UriB.StartsWith(TEXT("urn:toolresult:")));
			TestNotEqual(TEXT("URIs differ between calls"), UriA, UriB);
		});
	});

	Describe(TEXT("with a null at the only declared media slot"), [this]
	{
		It(TEXT("skips the slot with a Warning and keeps structured output without ImageContent"), [this]
		{
			TSharedRef<FJsonObject> InnerSchema = MakeShared<FJsonObject>();
			InnerSchema->SetStringField(TEXT("type"), TEXT("object"));
			TSharedRef<FJsonObject> InnerProps = MakeShared<FJsonObject>();
			InnerProps->SetObjectField(TEXT("Caption"), MakeStringSchema());
			InnerProps->SetObjectField(TEXT("Thumbnail"), MakeMediaStructSchema(TEXT("ToolsetImage")));
			InnerSchema->SetObjectField(TEXT("properties"), InnerProps);
			TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(InnerSchema);

			TSharedRef<FJsonObject> InnerValue = MakeShared<FJsonObject>();
			InnerValue->SetStringField(TEXT("Caption"), TEXT("hello"));
			InnerValue->SetField(TEXT("Thumbnail"), MakeShared<FJsonValueNull>());
			const FString JsonString = SerializeReturnValueObject(InnerValue);

			AddExpectedError(TEXT("emitted null at media slot"), EAutomationExpectedErrorFlags::Contains, 1);

			FModelContextProtocolToolResult Result = Transform(JsonString, OutputSchema);

			TestEqual(TEXT("no ImageContent emitted"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 0);
			TestEqual(TEXT("compatibility text remains"), ContentBlocksOfType(Result.JsonObject, TEXT("text")).Num(), 1);
			const TSharedPtr<FJsonValue> Thumbnail = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/Thumbnail"));
			if (TestTrue(TEXT("null media slot stays in structured output"), Thumbnail.IsValid()))
			{
				TestEqual(TEXT("media slot remains null"), Thumbnail->Type, EJson::Null);
			}
			bool bIsError = false;
			Result.JsonObject->TryGetBoolField(TEXT("isError"), bIsError);
			TestFalse(TEXT("call is not an error"), bIsError);
		});
	});

	Describe(TEXT("with a null alongside a populated media slot"), [this]
	{
		It(TEXT("skips the null with a Warning, extracts the populated slot, and preserves the null in structuredContent"), [this]
		{
			TSharedRef<FJsonObject> InnerSchema = MakeShared<FJsonObject>();
			InnerSchema->SetStringField(TEXT("type"), TEXT("object"));
			TSharedRef<FJsonObject> InnerProps = MakeShared<FJsonObject>();
			InnerProps->SetObjectField(TEXT("Png"), MakeMediaStructSchema(TEXT("ToolsetImage")));
			InnerProps->SetObjectField(TEXT("Jpeg"), MakeMediaStructSchema(TEXT("ToolsetImage")));
			InnerSchema->SetObjectField(TEXT("properties"), InnerProps);
			TSharedRef<FJsonObject> OutputSchema = MakeReturnValueOutputSchema(InnerSchema);

			TSharedRef<FJsonObject> InnerValue = MakeShared<FJsonObject>();
			InnerValue->SetObjectField(TEXT("Png"), MakeMediaJson(TEXT("image/png"), TEXT("AA==")));
			InnerValue->SetField(TEXT("Jpeg"), MakeShared<FJsonValueNull>());
			const FString JsonString = SerializeReturnValueObject(InnerValue);

			AddExpectedError(TEXT("emitted null at media slot"), EAutomationExpectedErrorFlags::Contains, 1);

			FModelContextProtocolToolResult Result = Transform(JsonString, OutputSchema);

			TestEqual(TEXT("one ImageContent block extracted"), ContentBlocksOfType(Result.JsonObject, TEXT("image")).Num(), 1);

			TSharedPtr<FJsonValue> PngSlot = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/Png"));
			if (TestTrue(TEXT("Png slot present"), PngSlot.IsValid()))
			{
				TestTrue(TEXT("Png URI ends with the JSON Pointer path"), GetImageSlotUri(PngSlot).EndsWith(TEXT(":/returnValue/Png")));
			}

			TSharedPtr<FJsonValue> JpegSlot = ResolvePointer(Result.JsonObject, TEXT("/structuredContent/returnValue/Jpeg"));
			if (TestTrue(TEXT("Jpeg slot present"), JpegSlot.IsValid()))
			{
				TestEqual(TEXT("Jpeg slot remains JSON null"), static_cast<int32>(JpegSlot->Type), static_cast<int32>(EJson::Null));
			}
		});
	});
	Describe(TEXT("OnGatherInstructions"), [this]
	{
		It(TEXT("forwards the toolset registry instructions to the MCP module"), [this]
		{
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			const IModelContextProtocolModule* Module = IModelContextProtocolModule::Get();
			if (!TestNotNull(TEXT("Registry"), Registry) || !TestNotNull(TEXT("Module"), Module))
			{
				return;
			}

			const FDelegateHandle Handle = Registry->OnGatherInstructions().AddLambda([](TArray<FString>& OutInstructions)
			{
				OutInstructions.Add(TEXT("Registry instruction"));
			});
			ON_SCOPE_EXIT
			{
				Registry->OnGatherInstructions().Remove(Handle);
			};

			TestTrue(TEXT("MCP instructions contain the registry instruction"), Module->GatherInstructions().Contains(TEXT("Registry instruction")));
		});
	});

	// Startup, plugin and GameFeature loads, and editor shutdown register or unregister many toolsets back to back through
	// FToolsetRegistration; rebuilding the whole MCP tool list per change made shutdown measurably slower.
	Describe(TEXT("IncrementalUpdates"), [this]
	{
		for (const bool bToolSearch : {false, true})
		{
			It(FString::Printf(TEXT("leaves other toolsets alone across a %ls registration burst"), bToolSearch ? TEXT("tool-search") : TEXT("eager")), [this, bToolSearch]
			{
				using namespace UE::ModelContextProtocol;
				UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
				if (!TestNotNull(TEXT("toolset registry exists"), Registry))
				{
					return;
				}
				IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
				UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
				const bool bPreviousToolSearch = Settings->bEnableToolSearch;
				Settings->bEnableToolSearch = bToolSearch;
				OnToolSearchEnabledChanged().Broadcast();
				ON_SCOPE_EXIT
				{
					Settings->bEnableToolSearch = bPreviousToolSearch;
					OnToolSearchEnabledChanged().Broadcast();
				};

				// Stays registered across both bursts; a full rebuild per change would generate its schema once per burst toolset.
				int32 ObserverSchemaGenerations = 0;
				const TSharedRef<FRebuildBurstTestToolset> Observer = MakeShared<FRebuildBurstTestToolset>(TEXT("McpIncrementalObserver"), [&ObserverSchemaGenerations]() { ++ObserverSchemaGenerations; });
				if (!TestTrue(TEXT("observer toolset registers"), Registry->RegisterToolset(Observer)))
				{
					return;
				}
				ON_SCOPE_EXIT
				{
					Registry->UnregisterToolset(Observer);
				};

				constexpr int32 BurstSize = 10;
				TArray<TSharedRef<FRebuildBurstTestToolset>> Toolsets;
				for (int32 Index = 0; Index < BurstSize; ++Index)
				{
					Toolsets.Add(MakeShared<FRebuildBurstTestToolset>(FString::Printf(TEXT("McpIncrementalBurst%d"), Index)));
				}
				TArray<TSharedRef<FRebuildBurstTestToolset>> RegisteredToolsets;
				ON_SCOPE_EXIT
				{
					for (const TSharedRef<FRebuildBurstTestToolset>& Toolset : RegisteredToolsets)
					{
						Registry->UnregisterToolset(Toolset);
					}
				};

				const int32 GenerationsBeforeRegister = ObserverSchemaGenerations;
				for (const TSharedRef<FRebuildBurstTestToolset>& Toolset : Toolsets)
				{
					if (!TestTrue(TEXT("burst toolset registers"), Registry->RegisterToolset(Toolset)))
					{
						return;
					}
					RegisteredToolsets.Add(Toolset);
				}
				TestEqual(TEXT("registering a burst of toolsets does not regenerate an unchanged toolset's schema"), ObserverSchemaGenerations - GenerationsBeforeRegister, 0);
				if (!bToolSearch)
				{
					TestTrue(TEXT("a burst toolset's tool is served"), Module.FindTool(Toolsets.Last()->GetToolsetName() + TEXT(".Ping")).IsValid());
				}

				const int32 GenerationsBeforeUnregister = ObserverSchemaGenerations;
				const TArray<TSharedRef<FRebuildBurstTestToolset>> ToolsetsToUnregister = MoveTemp(RegisteredToolsets);
				for (const TSharedRef<FRebuildBurstTestToolset>& Toolset : ToolsetsToUnregister)
				{
					TestTrue(TEXT("burst toolset unregisters"), Registry->UnregisterToolset(Toolset));
				}
				TestEqual(TEXT("unregistering a burst of toolsets does not regenerate an unchanged toolset's schema"), ObserverSchemaGenerations - GenerationsBeforeUnregister, 0);
				TestFalse(TEXT("an unregistered toolset's tool is gone"), Module.FindTool(Toolsets.Last()->GetToolsetName() + TEXT(".Ping")).IsValid());
			});
		}

		It(TEXT("a filter change that disables a toolset removes its tools and restores them when lifted"), [this]
		{
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("toolset registry exists"), Registry))
			{
				return;
			}
			IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPreviousToolSearch = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = false;
			UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT
			{
				Settings->bEnableToolSearch = bPreviousToolSearch;
				UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
			};

			const TSharedRef<FRebuildBurstTestToolset> Toolset = MakeShared<FRebuildBurstTestToolset>(TEXT("McpIncrementalFilterTest"));
			if (!TestTrue(TEXT("toolset registers"), Registry->RegisterToolset(Toolset)))
			{
				return;
			}
			ON_SCOPE_EXIT
			{
				Registry->UnregisterToolset(Toolset);
			};
			const FString ToolName = Toolset->GetToolsetName() + TEXT(".Ping");
			if (!TestTrue(TEXT("the tool is served before the filter"), Module.FindTool(ToolName).IsValid()))
			{
				return;
			}

			Registry->AddBlockedName(Toolset->GetToolsetName());
			TestFalse(TEXT("blocking the toolset removes its tool"), Module.FindTool(ToolName).IsValid());
			Registry->RemoveBlockedName(Toolset->GetToolsetName());
			TestTrue(TEXT("lifting the block restores its tool"), Module.FindTool(ToolName).IsValid());
		});

		It(TEXT("a toolset replaced under the same name serves the replacement's tools"), [this]
		{
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("toolset registry exists"), Registry))
			{
				return;
			}
			IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPreviousToolSearch = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = false;
			UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT
			{
				Settings->bEnableToolSearch = bPreviousToolSearch;
				UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
			};

			const TSharedRef<FRebuildBurstTestToolset> Original = MakeShared<FRebuildBurstTestToolset>(TEXT("McpIncrementalReplaceTest"));
			if (!TestTrue(TEXT("original toolset registers"), Registry->RegisterToolset(Original)))
			{
				return;
			}
			const FString ToolName = Original->GetToolsetName() + TEXT(".Ping");
			const TSharedPtr<IModelContextProtocolTool> OriginalAdapter = Module.FindTool(ToolName);
			if (!TestTrue(TEXT("the original's tool is served"), OriginalAdapter.IsValid()))
			{
				Registry->UnregisterToolset(Original);
				return;
			}

			// The registry replaces a registered toolset that went invalid, as live coding does with a reinstanced class.
			Original->SetValid(false);
			const TSharedRef<FRebuildBurstTestToolset> Replacement = MakeShared<FRebuildBurstTestToolset>(Original->GetToolsetName());
			if (!TestTrue(TEXT("replacement toolset registers"), Registry->RegisterToolset(Replacement)))
			{
				return;
			}
			ON_SCOPE_EXIT
			{
				Registry->UnregisterToolset(Replacement);
			};

			const TSharedPtr<IModelContextProtocolTool> ReplacementAdapter = Module.FindTool(ToolName);
			TestTrue(TEXT("the tool is still served"), ReplacementAdapter.IsValid());
			TestTrue(TEXT("the tool comes from the replacement"), ReplacementAdapter != OriginalAdapter);
		});

		for (const bool bChangeCase : {false, true})
		{
			It(bChangeCase ? TEXT("ignores the old casing when an earlier listener replaces a toolset during the broadcast") : TEXT("serves a replacement that an earlier listener registered during the broadcast"), [this, bChangeCase]
			{
				UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
				if (!TestNotNull(TEXT("toolset registry exists"), Registry))
				{
					return;
				}
				IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
				UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
				const bool bPreviousToolSearch = Settings->bEnableToolSearch;
				Settings->bEnableToolSearch = false;
				UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
				ON_SCOPE_EXIT
				{
					Settings->bEnableToolSearch = bPreviousToolSearch;
					UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
				};

				const TSharedRef<FRebuildBurstTestToolset> Original = MakeShared<FRebuildBurstTestToolset>(TEXT("McpIncrementalStaleEventTest"));
				int32 ReplacementSchemaReads = 0;
				int32 ReadsAfterReplacement = 0;
				const FString ReplacementName = bChangeCase ? Original->GetToolsetName().ToLower() : Original->GetToolsetName();
				const TSharedRef<FRebuildBurstTestToolset> Replacement = MakeShared<FRebuildBurstTestToolset>(ReplacementName, [&ReplacementSchemaReads] { ++ReplacementSchemaReads; });
				// Bound after the adapter manager, so it runs first: multicast delegates broadcast in reverse binding order.
				bool bReplaced = false;
				const FDelegateHandle ReplaceHandle = Registry->OnToolsetRegistryChanged().AddLambda(
					[Registry, Original, Replacement, &bReplaced, &ReplacementSchemaReads, &ReadsAfterReplacement](UE::ToolsetRegistry::EToolsetRegistryChange Change, TConstArrayView<FString> ToolsetNames)
				{
					if (!bReplaced && Change == UE::ToolsetRegistry::EToolsetRegistryChange::Registered && ToolsetNames.Num() == 1 && ToolsetNames[0] == Original->GetToolsetName())
					{
						bReplaced = true;
						Registry->UnregisterToolset(Original);
						Registry->RegisterToolset(Replacement);
						ReadsAfterReplacement = ReplacementSchemaReads;
					}
				});
				ON_SCOPE_EXIT
				{
					Registry->OnToolsetRegistryChanged().Remove(ReplaceHandle);
					Registry->UnregisterToolset(Replacement);
				};

				TestTrue(TEXT("original toolset registers"), Registry->RegisterToolset(Original));
				TestTrue(TEXT("the listener replaced it"), bReplaced);
				if (bChangeCase)
				{
					TestEqual(TEXT("The stale event does not read the replacement schema"), ReplacementSchemaReads, ReadsAfterReplacement);
					TestFalse(TEXT("The original spelling is absent"), Module.FindTool(Original->GetToolsetName() + TEXT(".Ping")).IsValid());
				}
				TestTrue(TEXT("The replacement's spelling is served"), Module.FindTool(Replacement->GetToolsetName() + TEXT(".Ping")).IsValid());
			});
		}

		It(TEXT("removes the old casing when a tool list callback replaces its provider"), [this]
		{
			using namespace UE::ModelContextProtocol;
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("Registry exists"), Registry)) { return; }
			IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPreviousToolSearch = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = false;
			OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; OnToolSearchEnabledChanged().Broadcast(); };
			const TSharedRef<FOutputContractTestToolset> Original = MakeShared<FOutputContractTestToolset>();
			Original->Name = TEXT("McpToolListCaseReplacement");
			const TSharedRef<FRebuildBurstTestToolset> Replacement = MakeShared<FRebuildBurstTestToolset>(Original->GetToolsetName().ToLower());
			const FString OriginalName = Original->GetToolsetName() + TEXT(".Result");
			const FString PendingName = Original->GetToolsetName() + TEXT(".Pending");
			const FString ReplacementName = Replacement->GetToolsetName() + TEXT(".Ping");
			const TSharedRef<FJsonObject> PendingTool = MakeShared<FJsonObject>();
			PendingTool->SetStringField(TEXT("name"), PendingName);
			PendingTool->SetObjectField(TEXT("inputSchema"), ParseObject(TEXT("{\"type\":\"object\"}")));
			Original->AdditionalTools.Add(MakeShared<FJsonValueObject>(PendingTool));
			bool bReplaced = false;
			FSimpleMulticastDelegate& OnToolsListChanged = FServerAccessor::OnToolsListChanged();
			const FDelegateHandle Handle = OnToolsListChanged.AddLambda([&]
			{
				if (!bReplaced && Module.FindTool(OriginalName))
				{
					bReplaced = true;
					TestTrue(TEXT("The callback unregisters the original"), Registry->UnregisterToolset(Original));
					TestTrue(TEXT("The callback registers the replacement"), Registry->RegisterToolset(Replacement));
				}
			});
			ON_SCOPE_EXIT
			{
				OnToolsListChanged.Remove(Handle);
				if (const TSharedPtr<UE::ToolsetRegistry::FToolset> Current = Registry->FindRegistered(Original->GetToolsetName())) { Registry->UnregisterToolset(Current); }
				if (const TSharedPtr<IModelContextProtocolTool> RetiredAdapter = Module.FindTool(OriginalName)) { Module.RemoveTool(RetiredAdapter.ToSharedRef()); }
				if (const TSharedPtr<IModelContextProtocolTool> RetiredAdapter = Module.FindTool(PendingName)) { Module.RemoveTool(RetiredAdapter.ToSharedRef()); }
			};
			TestTrue(TEXT("Original provider registers"), Registry->RegisterToolset(Original));
			TestTrue(TEXT("Tool list notification replaces the provider"), bReplaced);
			TestFalse(TEXT("Retired casing is absent"), Module.FindTool(OriginalName).IsValid());
			TestFalse(TEXT("Pending tools from the retired provider are absent"), Module.FindTool(PendingName).IsValid());
			TestTrue(TEXT("Replacement casing is present"), Module.FindTool(ReplacementName).IsValid());
		});

		It(TEXT("keeps the replacement casing when an eager refresh changes the toolset catalog"), [this]
		{
			using namespace UE::ModelContextProtocol;
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("Registry exists"), Registry)) { return; }
			IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPreviousToolSearch = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = false;
			OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT { Settings->bEnableToolSearch = bPreviousToolSearch; OnToolSearchEnabledChanged().Broadcast(); };
			const TSharedRef<FRebuildBurstTestToolset> Original = MakeShared<FRebuildBurstTestToolset>(TEXT("McpRefreshCaseReplacement"));
			const TSharedRef<FRebuildBurstTestToolset> Replacement = MakeShared<FRebuildBurstTestToolset>(Original->GetToolsetName().ToLower());
			const TSharedRef<FRebuildBurstTestToolset> Additional = MakeShared<FRebuildBurstTestToolset>(TEXT("McpRefreshCaseReplacementAdditional"));
			if (!TestTrue(TEXT("Original provider registers"), Registry->RegisterToolset(Original))) { return; }
			const FString OriginalName = Original->GetToolsetName() + TEXT(".Ping");
			bool bReplaced = false;
			FSimpleMulticastDelegate& OnToolsListChanged = FServerAccessor::OnToolsListChanged();
			const FDelegateHandle Handle = OnToolsListChanged.AddLambda([&]
			{
				if (!bReplaced && Module.FindTool(OriginalName))
				{
					bReplaced = true;
					TestTrue(TEXT("The callback unregisters the original"), Registry->UnregisterToolset(Original));
					TestTrue(TEXT("The callback registers the replacement"), Registry->RegisterToolset(Replacement));
					TestTrue(TEXT("The callback adds a provider"), Registry->RegisterToolset(Additional));
				}
			});
			ON_SCOPE_EXIT
			{
				OnToolsListChanged.Remove(Handle);
				if (const TSharedPtr<UE::ToolsetRegistry::FToolset> Current = Registry->FindRegistered(Original->GetToolsetName())) { Registry->UnregisterToolset(Current); }
				if (Registry->FindRegistered(Additional->GetToolsetName())) { Registry->UnregisterToolset(Additional); }
			};
			Module.RefreshTools();
			TestTrue(TEXT("The refresh replaces the provider"), bReplaced);
			TestFalse(TEXT("Retired casing is absent"), Module.FindTool(OriginalName).IsValid());
			TestTrue(TEXT("Replacement casing is present"), Module.FindTool(Replacement->GetToolsetName() + TEXT(".Ping")).IsValid());
			TestTrue(TEXT("The additional provider is present"), Module.FindTool(Additional->GetToolsetName() + TEXT(".Ping")).IsValid());
		});

		It(TEXT("a toolset reported changed after going invalid stops being served"), [this]
		{
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("toolset registry exists"), Registry))
			{
				return;
			}
			IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPreviousToolSearch = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = false;
			UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT
			{
				Settings->bEnableToolSearch = bPreviousToolSearch;
				UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
			};

			const TSharedRef<FRebuildBurstTestToolset> Toolset = MakeShared<FRebuildBurstTestToolset>(TEXT("McpIncrementalInvalidTest"));
			if (!TestTrue(TEXT("toolset registers"), Registry->RegisterToolset(Toolset)))
			{
				return;
			}
			ON_SCOPE_EXIT
			{
				Toolset->SetValid(true);
				Registry->UnregisterToolset(Toolset);
			};
			const FString ToolName = Toolset->GetToolsetName() + TEXT(".Ping");
			if (!TestTrue(TEXT("the tool is served while the toolset is valid"), Module.FindTool(ToolName).IsValid()))
			{
				return;
			}

			Toolset->SetValid(false);
			Registry->RefreshToolset(Toolset);
			TestFalse(TEXT("the invalid toolset's tool is no longer served"), Module.FindTool(ToolName).IsValid());
		});

		It(TEXT("a tool can take the name of an adapter whose toolset was just unregistered"), [this]
		{
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("toolset registry exists"), Registry))
			{
				return;
			}
			IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPreviousToolSearch = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = false;
			UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT
			{
				Settings->bEnableToolSearch = bPreviousToolSearch;
				UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
			};

			const TSharedRef<FRebuildBurstTestToolset> Toolset = MakeShared<FRebuildBurstTestToolset>(TEXT("McpIncrementalStaleTest"));
			if (!TestTrue(TEXT("toolset registers"), Registry->RegisterToolset(Toolset)))
			{
				return;
			}
			const TSharedRef<FMockModelContextProtocolTool> Replacement = MakeShared<FMockModelContextProtocolTool>();
			Replacement->Name = Toolset->GetToolsetName() + TEXT(".Ping");
			if (!TestTrue(TEXT("the adapter is registered before the toolset goes away"), Module.FindTool(Replacement->Name).IsValid()))
			{
				Registry->UnregisterToolset(Toolset);
				return;
			}

			TestTrue(TEXT("toolset unregisters"), Registry->UnregisterToolset(Toolset));
			TestTrue(TEXT("a same-named tool is accepted"), Module.AddTool(Replacement));
			ON_SCOPE_EXIT
			{
				Module.RemoveTool(Replacement);
			};
			TestTrue(TEXT("the replacement tool keeps the name"), Module.FindTool(Replacement->Name) == Replacement);
		});

		It(TEXT("a just-registered toolset keeps its tool names against a later tool"), [this]
		{
			UE::ToolsetRegistry::FToolsetRegistry* Registry = UE::ToolsetRegistry::FToolsetRegistry::Get();
			if (!TestNotNull(TEXT("toolset registry exists"), Registry))
			{
				return;
			}
			IModelContextProtocolModule& Module = IModelContextProtocolModule::GetChecked();
			UModelContextProtocolSettings* Settings = GetMutableDefault<UModelContextProtocolSettings>();
			const bool bPreviousToolSearch = Settings->bEnableToolSearch;
			Settings->bEnableToolSearch = false;
			UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
			ON_SCOPE_EXIT
			{
				Settings->bEnableToolSearch = bPreviousToolSearch;
				UE::ModelContextProtocol::OnToolSearchEnabledChanged().Broadcast();
			};

			const TSharedRef<FRebuildBurstTestToolset> Toolset = MakeShared<FRebuildBurstTestToolset>(TEXT("McpIncrementalPrecedenceTest"));
			const TSharedRef<FMockModelContextProtocolTool> Competitor = MakeShared<FMockModelContextProtocolTool>();
			Competitor->Name = Toolset->GetToolsetName() + TEXT(".Ping");
			if (!TestTrue(TEXT("toolset registers"), Registry->RegisterToolset(Toolset)))
			{
				return;
			}
			ON_SCOPE_EXIT
			{
				Module.RemoveTool(Competitor);
				Registry->UnregisterToolset(Toolset);
			};

#if !NO_LOGGING
			AddExpectedMessagePlain(TEXT("is already registered"), ELogVerbosity::Warning);
#endif
			TestFalse(TEXT("a same-named tool is rejected"), Module.AddTool(Competitor));
			const TSharedPtr<IModelContextProtocolTool> Registered = Module.FindTool(Competitor->Name);
			TestTrue(TEXT("the toolset adapter owns the name"), Registered.IsValid() && Registered != Competitor);
		});
	});
}

#endif  // WITH_DEV_AUTOMATION_TESTS
