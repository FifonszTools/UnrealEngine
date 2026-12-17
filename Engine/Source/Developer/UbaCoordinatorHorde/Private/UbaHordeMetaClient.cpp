// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "UbaHordeMetaClient.h"
#include "UbaHordeDemandUtils.h"
#include "UbaHordeConfig.h"
#include "Horde.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/App.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/ScopeExit.h"
#include "HttpServerConstants.h"

DEFINE_LOG_CATEGORY(LogUbaHorde);

FUbaHordeMetaClient::~FUbaHordeMetaClient()
{
	CancelRequests();
}

void FUbaHordeMetaClient::CancelRequests()
{
	TArray<FHttpRequestRef> Requests;
	{
		FScopeLock Lock(&RequestState->Lock);
		RequestState->bStopping = true;
		Requests = MoveTemp(RequestState->Requests);
		Requests.Append(MoveTemp(RequestState->DemandRequests));
	}
	// Cancellation can execute a completion delegate. Do not hold the registry lock.
	for (const FHttpRequestRef& Request : Requests)
	{
		Request->CancelRequest();
	}
}

void FUbaHordeMetaClient::CancelAllocationRequests()
{
	TArray<FHttpRequestRef> Requests;
	{
		FScopeLock Lock(&RequestState->Lock);
		RequestState->bStoppingAllocation = true;
		Requests = MoveTemp(RequestState->Requests);
	}
	// Cancellation can execute a completion delegate. Do not hold the registry lock.
	for (const FHttpRequestRef& Request : Requests)
	{
		Request->CancelRequest();
	}
}

FHttpRequestPtr FUbaHordeMetaClient::CreateRequestWithoutLogin(const TCHAR* Verb, const TCHAR* Path)
{
	// Never logs in: callers hold locks that shutdown waits on
	FScopeLock Lock(&HttpClientLock);
	if (RequestState->bStopping || RequestState->bClientNeedsRefresh || !HttpClient)
	{
		return nullptr;
	}
	return HttpClient->CreateRequest(Verb, Path);
}

FHttpRequestPtr FUbaHordeMetaClient::CreateRequest(const TCHAR* Verb, const TCHAR* Path, FString* OutServerUrl)
{
	if (RequestState->bStopping || RequestState->bStoppingAllocation)
	{
		return nullptr;
	}
	{
		FScopeLock RefreshScopeLock(&RefreshLock);
		if (RequestState->bClientNeedsRefresh && !RefreshHttpClientLocked())
		{
			return nullptr;
		}
	}
	FScopeLock Lock(&HttpClientLock);
	if (!HttpClient)
	{
		return nullptr;
	}
	if (OutServerUrl)
	{
		*OutServerUrl = ServerUrl;
	}
	return HttpClient->CreateRequest(Verb, Path);
}

bool FUbaHordeMetaClient::ProcessRequest(const FHttpRequestRef& Request, bool bIsDemand)
{
	// ProcessRequest resets the HTTP cancellation flag, so starting and registering
	// a request must be serialized with cancellation.
	FScopeLock Lock(&RequestState->Lock);
	if (RequestState->bStopping || (!bIsDemand && RequestState->bStoppingAllocation))
	{
		return false;
	}
	TArray<FHttpRequestRef>& Requests = bIsDemand ? RequestState->DemandRequests : RequestState->Requests;
	Requests.Add(Request);
	if (!Request->ProcessRequest())
	{
		Requests.Remove(Request);
		return false;
	}
	return true;
}

bool FUbaHordeMetaClient::RefreshHttpClient()
{
	FScopeLock RefreshScopeLock(&RefreshLock);
	return RefreshHttpClientLocked();
}

bool FUbaHordeMetaClient::RefreshExpiredHttpClient()
{
	if (!IsLoginExpired())
	{
		return false;
	}
	FScopeLock RefreshScopeLock(&RefreshLock);
	// Time limited, so shutdown never waits on the user for this login
	return IsLoginExpired() && RefreshHttpClientLocked(true);
}

bool FUbaHordeMetaClient::RefreshHttpClientLocked(bool bTimeLimited)
{
	// After allocation stops, a login queued here would block shutdown
	if (RequestState->bStopping || RequestState->bStoppingAllocation)
	{
		return false;
	}
	FString NewServerUrl;
	FString ServerUrlConfigSource;
	if (FHorde::GetServerUrl(NewServerUrl, &ServerUrlConfigSource))
	{
		UE_LOGF(LogUbaHorde, Display, "Getting Horde server URL succeeded [URL: %ls, Source: %ls]", *NewServerUrl, *ServerUrlConfigSource);
	}
	else
	{
		UE_LOGF(LogUbaHorde, Warning, "Getting Horde server URL failed [Source: %ls]", *ServerUrlConfigSource);
		return false;
	}

	// Try to connect to Horde with HTTP and v2 API, without holding HttpClientLock
	TUniquePtr<FHordeHttpClient> NewHttpClient = MakeUnique<FHordeHttpClient>(NewServerUrl);

	if (!NewHttpClient->Login(bTimeLimited || FApp::IsUnattended()))
	{
		UE_LOGF(LogUbaHorde, Warning, "Login to Horde server [URL: %ls, Source: %ls] failed", *NewServerUrl, *ServerUrlConfigSource);
		return false;
	}

	{
		FScopeLock Lock(&HttpClientLock);
		ServerUrl = MoveTemp(NewServerUrl);
		HttpClient = MoveTemp(NewHttpClient);
	}
	bHasLoggedIn = true;
	RequestState->bClientNeedsRefresh.store(false);

	return true;
}

FString FUbaHordeMetaClient::BuildHordeRequestJsonBody(const FString& PoolId, EUbaHordeConnectionMode ConnectionMode, EUbaHordeEncryption Encryption, const TCHAR* ConditionSuffix, bool bExclusiveAccess, bool bAllowWine, const TCHAR* RequestId)
{
	// Construct JSON body for Horde request, e.g. '{ "connection": { "modePreference": "relay", "encryption": "aes" } }'
	const TSharedPtr<FJsonObject> RequestJNode = MakeShared<FJsonObject>();
	{
		if (!PoolId.IsEmpty() || bExclusiveAccess)
		{
			const TSharedPtr<FJsonObject> RequirementsJNode = MakeShared<FJsonObject>();
			{
				if (!PoolId.IsEmpty())
				{
					RequirementsJNode->SetStringField(TEXT("pool"), PoolId);
				}

				FString Condition;
#if PLATFORM_WINDOWS
				Condition.Appendf(TEXT("(OSFamily == 'Windows' || WineEnabled == '%s')"), bAllowWine ? TEXT("true") : TEXT("false"));
#elif PLATFORM_MAC
				Condition.Append(TEXT("OSFamily == 'MacOS'"));
#elif PLATFORM_LINUX
				Condition.Append(TEXT("OSFamily == 'Linux'"));
#endif
				if (ConditionSuffix && *ConditionSuffix != TEXT('\0'))
				{
					Condition.Appendf(TEXT(" %s"), ConditionSuffix);
				}
				RequirementsJNode->SetStringField(TEXT("condition"), Condition);

				RequirementsJNode->SetBoolField(TEXT("exclusive"), bExclusiveAccess);
			}
			RequestJNode->SetObjectField(TEXT("requirements"), RequirementsJNode);
		}

		const TSharedPtr<FJsonObject> ConnectionJNode = MakeShared<FJsonObject>();
		{
			ConnectionJNode->SetStringField(TEXT("modePreference"), LexToString(ConnectionMode));
			if (Encryption != EUbaHordeEncryption::None)
			{
				ConnectionJNode->SetStringField(TEXT("encryption"), LexToString(Encryption));
			}

			const TSharedPtr<FJsonObject> PortsJNode = MakeShared<FJsonObject>();
			{
				PortsJNode->SetNumberField(TEXT("UbaPort"), (double)FHordeRemoteMachineInfo::UbaPort);
				PortsJNode->SetNumberField(TEXT("UbaProxyPort"), (double)FHordeRemoteMachineInfo::UbaProxyPort);
			}
			ConnectionJNode->SetObjectField(TEXT("ports"), PortsJNode);
		}
		RequestJNode->SetObjectField(TEXT("connection"), ConnectionJNode);

		// Lets Horde tell retries from new requests
		if (RequestId && *RequestId)
		{
			RequestJNode->SetStringField(TEXT("requestId"), RequestId);
		}
	}

	FString JsonContent;
	const TSharedRef<TJsonWriter<>> JsonWriter = TJsonWriterFactory<>::Create(&JsonContent);
	FJsonSerializer::Serialize(RequestJNode.ToSharedRef(), JsonWriter);
	return JsonContent;
}

TSharedPtr<FUbaHordeMetaClient::HordeClusterPromise> FUbaHordeMetaClient::RequestClusterId(const FString& HordeRequestJsonBody)
{
	TSharedPtr<HordeClusterPromise> Promise = MakeShared<HordeClusterPromise>();

	FHttpRequestPtr Request = CreateRequest(TEXT("POST"), TEXT("api/v2/compute/_cluster"));

	if (!Request)
	{
		return nullptr;
	}

	Request->SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy::CompleteOnHttpThread);
	Request->SetContentAsString(HordeRequestJsonBody);
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));

	Request->OnProcessRequestComplete().BindLambda(
		[State = RequestState, Promise](FHttpRequestPtr CompletedRequest, FHttpResponsePtr HttpResponse, bool bConnectedSuccessfully)
		{
			FHordeClusterInfo Info;

			ON_SCOPE_EXIT
			{
				{
					FScopeLock Lock(&State->Lock);
					State->Requests.Remove(CompletedRequest.ToSharedRef());
				}
				Promise->SetValue(MakeTuple(HttpResponse, Info));
			};

			if (!bConnectedSuccessfully || !HttpResponse.IsValid())
			{
				UE_LOGF(LogUbaHorde, Display, "No response from Horde");
				return;
			}

			const EHttpServerResponseCodes ResponseCode = (EHttpServerResponseCodes)HttpResponse->GetResponseCode();
			const FString ResponseStr = HttpResponse->GetContentAsString();

			if (ResponseCode == EHttpServerResponseCodes::Denied)
			{
				UE_LOGF(LogUbaHorde, Display, "Token expired, refreshing");
				State->bClientNeedsRefresh.store(true);
				return;
			}

			Info.ClusterId = UbaHordeDemand::ParseClusterId((int32)ResponseCode, ResponseStr);
			if (Info.ClusterId.IsEmpty() && (ResponseCode == EHttpServerResponseCodes::ServiceUnavail || ResponseCode == EHttpServerResponseCodes::TooManyRequests))
			{
				UE_LOGF(LogUbaHorde, Verbose, "Horde agent request returned with HTTP/%d: %ls", (int32)ResponseCode, *ResponseStr);
			}
			else if (Info.ClusterId.IsEmpty())
			{
				// Display verbosity only, since this should not fail a CIS job
				UE_LOGF(LogUbaHorde, Display, "Horde did not resolve a cluster ID (HTTP/%d): %ls", (int32)ResponseCode, *ResponseStr);
			}
		});

	if (!ProcessRequest(Request.ToSharedRef()))
	{
		return nullptr;
	}

	return Promise;
}

TSharedPtr<FUbaHordeMetaClient::HordeMachinePromise> FUbaHordeMetaClient::RequestMachine(const FString& HordeRequestJsonBody, const TCHAR* ClusterId)
{
	TSharedPtr<HordeMachinePromise> Promise = MakeShared<HordeMachinePromise>();
	FString RequestServerUrl;

	const FString ResourcePath = FString::Format(TEXT("api/v2/compute/{0}"), { ClusterId != nullptr && *ClusterId != TEXT('\0') ? ClusterId : TEXT("default")});
	FHttpRequestPtr Request = CreateRequest(TEXT("POST"), *ResourcePath, &RequestServerUrl);

	if (!Request)
	{
		return nullptr;
	}

	Request->SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy::CompleteOnHttpThread);
	Request->SetContentAsString(HordeRequestJsonBody);
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));

	Request->OnProcessRequestComplete().BindLambda(
		[State = RequestState, Promise, ClusterId = FString(ClusterId), RequestServerUrl](FHttpRequestPtr CompletedRequest, FHttpResponsePtr HttpResponse, bool bConnectedSuccessfully)
		{
			FHordeRemoteMachineInfo Info;

			ON_SCOPE_EXIT
			{
				{
					FScopeLock Lock(&State->Lock);
					State->Requests.Remove(CompletedRequest.ToSharedRef());
				}
				Promise->SetValue(MakeTuple(HttpResponse, Info));
			};

			Info.Ip = TEXT("");
			Info.Port = 0xFFFF;
			Info.bRunsWindowOS = false;
			FMemory::Memset(Info.Nonce, 0, sizeof(Info.Nonce));

			if (!bConnectedSuccessfully || !HttpResponse.IsValid())
			{
				UE_LOGF(LogUbaHorde, Display, "No response from Horde");
				return;
			}

			const EHttpServerResponseCodes ResponseCode = (EHttpServerResponseCodes)HttpResponse->GetResponseCode();
			const FString ResponseStr = HttpResponse->GetContentAsString();

			if (ResponseCode == EHttpServerResponseCodes::NotFound ||
				ResponseCode == EHttpServerResponseCodes::ServiceUnavail ||
				ResponseCode == EHttpServerResponseCodes::TooManyRequests)
			{
				UE_LOGF(LogUbaHorde, Verbose, "Horde agent request returned with HTTP/%d: %ls", EnumToUnderlyingType(ResponseCode), *ResponseStr);
				return;
			}

			if (ResponseCode == EHttpServerResponseCodes::Denied)
			{
				UE_LOGF(LogUbaHorde, Display, "Token expired, refreshing");
				State->bClientNeedsRefresh.store(true);
				return;
			}

			TSharedPtr<FJsonValue> OutJson;
			TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(ResponseStr);

			if (!FJsonSerializer::Deserialize(Reader, OutJson, FJsonSerializer::EFlags::None))
			{
				// Report invalid response body with Display verbosity only, since this should not fail a CIS job
				UE_LOGF(LogUbaHorde, Display, "Invalid response body for remote helper request (HTTP/%d): %ls", (int32)ResponseCode, *ResponseStr);
				return;
			}

			TSharedPtr<FJsonValue> NonceValue = OutJson->AsObject()->TryGetField(TEXT("nonce"));
			TSharedPtr<FJsonValue> IpValue = OutJson->AsObject()->TryGetField(TEXT("ip"));
			TSharedPtr<FJsonValue> PortValue = OutJson->AsObject()->TryGetField(TEXT("port"));

			if (!NonceValue.Get() || !IpValue.Get() || !PortValue.Get())
			{
				// Report invalid response body with Display verbosity only, since this should not fail a CIS job
				UE_LOGF(LogUbaHorde, Display, "Missing \"nonce\", \"ip\", or \"port\" entry in response body (HTTP/%d): %ls", (int32)ResponseCode, *ResponseStr);
				return;
			}

			// Check for optional port mapping array
			if (TSharedPtr<FJsonValue> PortsValue = OutJson->AsObject()->TryGetField(TEXT("ports")))
			{
				for (auto Iter = PortsValue->AsObject()->Values.CreateConstIterator(); Iter; ++Iter)
				{
					FHordeRemoteMachineInfo::FPortInfo& PortInfo = Info.Ports.Add(FString(Iter.Key()));
					if (TSharedPtr<FJsonValue> PortInfoPortValue = Iter.Value()->AsObject()->TryGetField(TEXT("port")))
					{
						PortInfo.Port = (uint16)PortInfoPortValue->AsNumber();
					}
					if (TSharedPtr<FJsonValue> PortInfoAgentPortValue = Iter.Value()->AsObject()->TryGetField(TEXT("agentPort")))
					{
						PortInfo.AgentPort = (uint16)PortInfoAgentPortValue->AsNumber();
					}
				}
			}

			// Check for connection mode and address - "connectionAddress" field is meaningless without a mode other than the default one
			if (TSharedPtr<FJsonValue> ConnectionModeValue = OutJson->AsObject()->TryGetField(TEXT("connectionMode")))
			{
				if (LexFromString(Info.ConnectionMode, *ConnectionModeValue->AsString()))
				{
					if (TSharedPtr<FJsonValue> ConnectionAddressValue = OutJson->AsObject()->TryGetField(TEXT("connectionAddress")))
					{
						Info.ConnectionAddress = ConnectionAddressValue->AsString();
					}
				}
			}

			FString OsFamily(TEXT("UNKNOWN-OS"));

			uint16 LogicalCores = 0;
			uint16 PhysicalCores = 0;

			if (TSharedPtr<FJsonValue> PropertiesValue = OutJson->AsObject()->TryGetField(TEXT("properties")))
			{
				for (const TSharedPtr<FJsonValue>& PropertyEntryValue : PropertiesValue->AsArray())
				{
					checkf(PropertyEntryValue.Get(), TEXT("null pointer in JSON array object of node \"properties\""));
					const FString PropertyElementString = PropertyEntryValue->AsString();
					if (PropertyElementString.StartsWith(TEXT("OSFamily=")))
					{
						OsFamily = *PropertyElementString + 9;
						if (OsFamily == TEXT("Windows"))
						{
							Info.bRunsWindowOS = true;
						}
					}
					if (PropertyElementString.StartsWith(TEXT("LogicalCores=")))
					{
						LogicalCores = (uint16)FCString::Atoi(*PropertyElementString + 13);
					}
					if (PropertyElementString.StartsWith(TEXT("PhysicalCores=")))
					{
						PhysicalCores = (uint16)FCString::Atoi(*PropertyElementString + 14);
					}
				}
			}

			if (LogicalCores)
			{
				Info.LogicalCores = LogicalCores;
			}
			else if (PhysicalCores)
			{
				Info.LogicalCores = PhysicalCores * 2;
			}
			else
			{
				Info.LogicalCores = 16; // Wild guess
			}

			// Log summary of assigned Horde machine
			FString NonceString = NonceValue->AsString();
			FString IpString = IpValue->AsString();
			uint16 PortNumber = (uint16)PortValue->AsNumber();

			// Return final response information
			Info.Ip = IpString;
			Info.Port = PortNumber;
			FString::ToHexBlob(NonceString, Info.Nonce, HORDE_NONCE_SIZE);

			TStringBuilder<512> HordeMachineSummary;
			HordeMachineSummary.Appendf(TEXT("UBA Horde machine assigned (%s) on '%s' [%s:%u]"), *OsFamily, *ClusterId, *Info.GetConnectionAddress(), (uint32)Info.GetConnectionPort().Port);

#if WITH_SSL
			if (TSharedPtr<FJsonValue> EncryptionValue = OutJson->AsObject()->TryGetField(TEXT("encryption")))
			{
				if (LexFromString(Info.Encryption, *EncryptionValue->AsString()))
				{
					if (Info.Encryption == EUbaHordeEncryption::AES)
					{
						TSharedPtr<FJsonValue> KeyValue = OutJson->AsObject()->TryGetField(TEXT("key"));
						FString KeyString = KeyValue ? KeyValue->AsString() : FString();
						if (KeyString.IsEmpty())
						{
							HordeMachineSummary << TEXT(" [AES key missing]");
						}
						else if (KeyString.Len() != sizeof(Info.Key) * 2)
						{
							HordeMachineSummary << TEXT(" [AES key corrupted]");
						}
						else
						{
							FString::ToHexBlob(KeyString, Info.Key, sizeof(Info.Key));
							HordeMachineSummary << TEXT(" [AES key received]");
						}
					}
				}
			}
#endif

			if (TSharedPtr<FJsonValue> LeaseIdValue = OutJson->AsObject()->TryGetField(TEXT("leaseId")))
			{
				Info.LeaseLink = FString::Format(TEXT("{0}lease/{1}"), { RequestServerUrl, LeaseIdValue->AsString() });
				HordeMachineSummary << TEXT(": ") << Info.LeaseLink;
			}

			UE_LOGF(LogUbaHorde, Display, "%ls", HordeMachineSummary.ToString());
		});

	if (!ProcessRequest(Request.ToSharedRef()))
	{
		return nullptr;
	}

	return Promise;
}

TSharedPtr<FUbaHordeMetaClient::HordeCacheServerPromise> FUbaHordeMetaClient::RequestCacheServer(const TCHAR* ClusterId)
{
	TSharedPtr<HordeCacheServerPromise> Promise = MakeShared<HordeCacheServerPromise>();

	const FString ResourcePath = FString::Format(TEXT("api/v2/compute/{0}/uba-cache"), { ClusterId != nullptr && *ClusterId != TEXT('\0') ? ClusterId : TEXT("default") });
	FHttpRequestPtr Request = CreateRequest(TEXT("POST"), *ResourcePath);

	if (!Request)
	{
		return nullptr;
	}

	Request->SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy::CompleteOnHttpThread);
	Request->SetContentAsString(TEXT("{}"));
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));

	Request->OnProcessRequestComplete().BindLambda(
		[State = RequestState, Promise](FHttpRequestPtr CompletedRequest, FHttpResponsePtr HttpResponse, bool bConnectedSuccessfully)
		{
			FHordeCacheServerInfo Info;

			ON_SCOPE_EXIT
			{
				{
					FScopeLock Lock(&State->Lock);
					State->Requests.Remove(CompletedRequest.ToSharedRef());
				}
				Promise->SetValue(MakeTuple(HttpResponse, Info));
			};

			if (!bConnectedSuccessfully || !HttpResponse.IsValid())
			{
				UE_LOGF(LogUbaHorde, Display, "No response from Horde for cache server request");
				return;
			}

			const EHttpServerResponseCodes ResponseCode = (EHttpServerResponseCodes)HttpResponse->GetResponseCode();
			const FString ResponseStr = HttpResponse->GetContentAsString();

			if (ResponseCode == EHttpServerResponseCodes::ServiceUnavail || ResponseCode == EHttpServerResponseCodes::TooManyRequests)
			{
				UE_LOGF(LogUbaHorde, Verbose, "Horde cache server request returned with HTTP/%d: %ls", (int32)ResponseCode, *ResponseStr);
				return;
			}

			if (ResponseCode == EHttpServerResponseCodes::Denied)
			{
				UE_LOGF(LogUbaHorde, Display, "Token expired during cache server request");
				return;
			}

			TSharedPtr<FJsonValue> OutJson;
			TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(ResponseStr);

			if (!FJsonSerializer::Deserialize(Reader, OutJson, FJsonSerializer::EFlags::None))
			{
				UE_LOGF(LogUbaHorde, Display, "Invalid response body for cache server request (HTTP/%d): %ls", (int32)ResponseCode, *ResponseStr);
				return;
			}

			TSharedPtr<FJsonValue> CacheEndpointValue = OutJson->AsObject()->TryGetField(TEXT("cacheEndpoint"));
			if (!CacheEndpointValue.Get())
			{
				UE_LOGF(LogUbaHorde, Display, "Missing \"cacheEndpoint\" in cache server response (HTTP/%d): %ls", (int32)ResponseCode, *ResponseStr);
				return;
			}

			Info.CacheEndpoint = CacheEndpointValue->AsString();

			if (TSharedPtr<FJsonValue> KeyValue = OutJson->AsObject()->TryGetField(TEXT("cacheSessionKey")))
			{
				Info.CacheSessionKey = KeyValue->AsString();
			}

			if (TSharedPtr<FJsonValue> WriteAccessValue = OutJson->AsObject()->TryGetField(TEXT("writeAccess")))
			{
				Info.bWriteAccess = WriteAccessValue->AsBool();
			}

			UE_LOGF(LogUbaHorde, Display, "Horde cache server assigned: %ls (WriteAccess: %ls)", *Info.CacheEndpoint, Info.bWriteAccess ? TEXT("true") : TEXT("false"));
		});

	if (!ProcessRequest(Request.ToSharedRef()))
	{
		return nullptr;
	}

	return Promise;
}

TSharedPtr<FUbaHordeMetaClient::HordeResourceNeedsPromise> FUbaHordeMetaClient::DeclareResourceNeeds(const TCHAR* ClusterId, const FString& JsonBody, FHttpRequestPtr& OutRequest)
{
	TSharedPtr<HordeResourceNeedsPromise> Promise = MakeShared<HordeResourceNeedsPromise>();

	FHttpRequestPtr Request = CreateRequestWithoutLogin(TEXT("POST"), *FString::Printf(TEXT("api/v2/compute/%s/resource-needs"), ClusterId));
	if (!Request)
	{
		return nullptr;
	}

	Request->SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy::CompleteOnHttpThread);
	Request->SetContentAsString(JsonBody);
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));

	Request->OnProcessRequestComplete().BindLambda(
		[State = RequestState, Promise](FHttpRequestPtr CompletedRequest, FHttpResponsePtr HttpResponse, bool bConnectedSuccessfully)
		{
			bool bAccepted = false;

			ON_SCOPE_EXIT
			{
				{
					FScopeLock Lock(&State->Lock);
					State->DemandRequests.Remove(CompletedRequest.ToSharedRef());
				}
				Promise->SetValue(bAccepted);
			};

			if (!bConnectedSuccessfully || !HttpResponse.IsValid())
			{
				UE_LOGF(LogUbaHorde, Verbose, "No response from Horde for resource needs");
				return;
			}

			const int32 ResponseCode = HttpResponse->GetResponseCode();
			if (ResponseCode == (int32)EHttpServerResponseCodes::Denied)
			{
				State->bClientNeedsRefresh.store(true);
			}
			else if (ResponseCode == (int32)EHttpServerResponseCodes::NotFound)
			{
				State->bResourceNeedsUnsupported.store(true);
			}
			bAccepted = ResponseCode >= 200 && ResponseCode < 300;
			UE_CLOGF(!bAccepted, LogUbaHorde, Verbose, "Horde resource needs request returned with HTTP/%d: %ls", ResponseCode, *HttpResponse->GetContentAsString());
		});

	if (!ProcessRequest(Request.ToSharedRef(), true))
	{
		return nullptr;
	}
	OutRequest = Request; // Only once started, so it always matches a report in flight

	return Promise;
}
