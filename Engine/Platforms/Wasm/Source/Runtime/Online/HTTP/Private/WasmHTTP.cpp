// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WasmHTTP.h"
#include "Misc/EngineVersion.h"
#include "Http.h"
#include "HttpManager.h"
#include "Misc/App.h"
#include "GenericPlatform/GenericPlatformHttp.h"

#include "WasmJavaScriptFx.h"

// @todo This needs a massive overhaul using the FHttpRequestCommon changes

/****************************************************************************
* FWasmHttpRequest implementation
***************************************************************************/

FWasmHttpRequest::FWasmHttpRequest()
	:	CompletionStatus(EHttpRequestStatus::NotStarted)
	,	bCanceled(false)
	,	bCompleted(false)
	,	BytesSent(0)
	,	ElapsedTime(0.0f)
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::FWasmHttpRequest()");
	// Add default headers
	const TMap<FString, FString>& DefaultHeaders = FHttpModule::Get().GetDefaultHeaders();
	for (TMap<FString, FString>::TConstIterator It(DefaultHeaders); It; ++It)
	{
		SetHeader(It.Key(), It.Value());
	}
}


FWasmHttpRequest::~FWasmHttpRequest()
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::~FWasmHttpRequest()");
}


const FString& FWasmHttpRequest::GetURL() const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::GetURL() - %ls", *URL);
	return URL;
}

const FString& FWasmHttpRequest::GetEffectiveURL() const
{
	// @todo wasm - figure this out
	unimplemented();
	return URL;
}

EHttpFailureReason FWasmHttpRequest::GetFailureReason() const
{
	// @todo wasm - figure this out
	unimplemented();
	return EHttpFailureReason::None;
}


void FWasmHttpRequest::SetURL(const FString& InURL)
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::SetURL() - %ls", *InURL);
	URL = InURL;
}


FString FWasmHttpRequest::GetURLParameter(const FString& ParameterName) const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::GetURLParameter() - %ls", *ParameterName);

	TArray<FString> StringElements;

	int32 NumElems = URL.ParseIntoArray(StringElements, TEXT("&"), true);
	check(NumElems == StringElements.Num());

	FString ParamValDelimiter(TEXT("="));
	for (int Idx = 0; Idx < NumElems; ++Idx )
	{
		FString Param, Value;
		if (StringElements[Idx].Split(ParamValDelimiter, &Param, &Value) && Param == ParameterName)
		{
			return Value;
		}
	}

	return FString();
}


FString FWasmHttpRequest::GetHeader(const FString& HeaderName) const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::GetHeader() - %ls", *HeaderName);

	FString Result;

	const FString* Header = Headers.Find(HeaderName);

	if (Header != NULL)
	{
		Result = *Header;
	}

	return Result;
}


void FWasmHttpRequest::SetHeader(const FString& HeaderName, const FString& HeaderValue)
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::SetHeader() - %ls / %ls", *HeaderName, *HeaderValue);
	Headers.Add(HeaderName, HeaderValue);
}


TArray<FString> FWasmHttpRequest::GetAllHeaders() const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::GetAllHeaders()");

	TArray<FString> Result;
	for (TMap<FString, FString>::TConstIterator It(Headers); It; ++It)
	{
		Result.Add(It.Key() + TEXT(": ") + It.Value());
	}
	return Result;
}


const TArray<uint8>& FWasmHttpRequest::GetContent() const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::GetContent()");

	return RequestPayload;
}


void FWasmHttpRequest::SetContent(const TArray<uint8>& ContentPayload)
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::SetContent()");

	RequestPayload = ContentPayload;
}

void FWasmHttpRequest::SetContent(TArray<uint8>&& ContentPayload)
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::SetContent()");

	RequestPayload = MoveTemp(ContentPayload);
}


FString FWasmHttpRequest::GetContentType() const
{
	return GetHeader(TEXT( "Content-Type" ));
}


uint64 FWasmHttpRequest::GetContentLength() const
{
	int Len = RequestPayload.Num();
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::GetContentLength() - %i", Len);

	return Len;
}


void FWasmHttpRequest::SetContentAsString(const FString& ContentString)
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::SetContentAsString() - %ls", *ContentString);

	FTCHARToUTF8 Converter(*ContentString);
	RequestPayload.SetNum(Converter.Length());
	FMemory::Memcpy(RequestPayload.GetData(), (uint8*)(ANSICHAR*)Converter.Get(), RequestPayload.Num());
}


bool FWasmHttpRequest::SetContentAsStreamedFile(const FString& Filename)
{
	// TODO: Not implemented.
	UE_LOGF(LogHttp, Warning, "FWasmHttpRequest::SetContentAsStreamedFile is not implemented");
	return false;
}


bool FWasmHttpRequest::SetContentFromStream(TSharedRef<FArchive> Stream)
{
	UE_LOGF(LogHttp, Warning, "FWasmHttpRequest::SetContentFromStream is not implemented");
	return false;
}


void FWasmHttpRequest::AppendToHeader(const FString& HeaderName, const FString& AdditionalHeaderValue)
{
	if (!HeaderName.IsEmpty() && !AdditionalHeaderValue.IsEmpty())
	{
		FString* PreviousValue = Headers.Find(HeaderName);
		FString NewValue;
		if (PreviousValue != nullptr && !PreviousValue->IsEmpty())
		{
			NewValue = (*PreviousValue) + TEXT(", ");
		}
		NewValue += AdditionalHeaderValue;

		SetHeader(HeaderName, NewValue);
	}
}

FString FWasmHttpRequest::GetVerb() const
{
	return Verb;
}


void FWasmHttpRequest::SetVerb(const FString& InVerb)
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::SetVerb() - %ls", *InVerb);

	Verb = InVerb.ToUpper();
}

void FWasmHttpRequest::StaticReceiveCallback(void *arg, void *buffer, uint32 size, void* httpHeaders, int httpStatusCode)
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::StaticReceiveDataCallback()");

	FWasmHttpRequest* Request = reinterpret_cast<FWasmHttpRequest*>(arg);

	return Request->ReceiveCallback(arg, buffer, size, httpHeaders, httpStatusCode);
}

void FWasmHttpRequest::ReceiveCallback(void *arg, void *buffer, uint32 size, void* httpHeaders, int httpStatusCode)
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::ReceiveDataCallback()");
	UE_LOGF(LogHttp, Verbose, "Response size: %d", size);

	check(Response.IsValid());

	if (Response.IsValid())
	{
		Response->Payload.AddUninitialized(size);

		// headers
		FString Header(ANSI_TO_TCHAR(httpHeaders));
		Header = Header.Replace(TEXT("\r"), TEXT(""));
		FString HeaderChunk, HeaderLeftovers;
		while (Header.Split(TEXT("\n"), &HeaderChunk, &HeaderLeftovers))
		{
			if (!HeaderChunk.IsEmpty())
			{
				UE_LOGF(LogHttp, Verbose, "%p: Received response header '%ls'.", this, *HeaderChunk);

				FString HeaderKey, HeaderValue;
				if (HeaderChunk.Split(TEXT(":"), &HeaderKey, &HeaderValue))
				{
					FString* PreviousValue = Response->Headers.Find(HeaderKey);
					FString NewValue;
					if (PreviousValue != nullptr && !PreviousValue->IsEmpty())
					{
						NewValue = (*PreviousValue) + TEXT(", ");
					}
					HeaderValue.TrimStartInline();
					NewValue += HeaderValue;
					Response->Headers.Add(HeaderKey, NewValue);
					OnHeaderReceived().ExecuteIfBound(SharedThis(this), HeaderKey, HeaderValue);
				}
			}
			if (!HeaderLeftovers.IsEmpty())
			{
				Header = HeaderLeftovers;
			}
			else
			{
				break;
			}
		}

		// save
		UE_LOGF(LogHttp, Verbose, "Saving payload...");

		FMemory::Memcpy(static_cast<uint8*>(Response->Payload.GetData()), buffer, size);
		Response->TotalBytesRead = size;
		Response->HttpCode = httpStatusCode;

		UE_LOGF(LogHttp, Verbose, "Payload length: %d", Response->Payload.Num());

		MarkAsCompleted();
	}
}

void FWasmHttpRequest::StaticErrorCallback(void* arg, int httpStatusCode, const char* httpStatusText)
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::StaticErrorDataCallback()");

	FWasmHttpRequest* Request = reinterpret_cast<FWasmHttpRequest*>(arg);
	return Request->ErrorCallback(arg, httpStatusCode, httpStatusText);
}

void FWasmHttpRequest::ErrorCallback(void* arg, int httpStatusCode, const char* httpStatusText)
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::ErrorDataCallback() HttpStatusCode: %d", httpStatusCode);

	check(Response.IsValid());

	if (Response.IsValid())
	{
		Response->Payload.Empty();
		Response->TotalBytesRead = 0;
		Response->HttpCode = httpStatusCode;
		MarkAsCompleted();
	}

}

void FWasmHttpRequest::StaticProgressCallback(void* arg, int Loaded, int Total)
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::StaticProgressCallback()");

	FWasmHttpRequest* Request = reinterpret_cast<FWasmHttpRequest*>(arg);

	return Request->ProgressCallback(arg, Loaded, Total);
}

void FWasmHttpRequest::ProgressCallback(void* arg, int Loaded, int Total)
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::ProgressCallback()");

	if (GetVerb() == TEXT("GET"))
	{
		if (Response.IsValid())
		{
			Response->TotalBytesRead = Loaded;
			OnRequestProgress64().ExecuteIfBound(SharedThis(this), 0, Response->TotalBytesRead);
		}
	}
	else
	{
		BytesSent = Loaded;
		OnRequestProgress64().ExecuteIfBound(SharedThis(this), BytesSent, 0);
	}

	UE_LOGF(LogHttp, Verbose, "Loaded: %d, Total: %d", Loaded, Total);
}

extern "C" void Register_OnBeforeUnload(void *ctx, void(*callback)(void*))
{
	UE_Register_OnBeforeUnload(ctx,callback);
}

extern "C" void UnRegister_OnBeforeUnload(void *ctx, void(*callback)(void*))
{
	UE_UnRegister_OnBeforeUnload(ctx,callback);
}

bool FWasmHttpRequest::StartRequest()
{
	if( UE_LOG_ACTIVE(LogHttp, Verbose) )
	{
		const TCHAR* zurl = *URL;
		const TCHAR* zverb = *Verb;
		EM_ASM({
			console.log( "FWasmHttpRequest::StartRequest()" + $0);

			console.log( "- URL='" + $1 + "'");
			console.log( "- Verb='" + $2 + "'");
			console.log( "- Custom headers are " + $3 );
			console.log( "- Payload size=" + $4 );
		}, this, zurl, zverb, Headers.Num() ? TEXT("present") : TEXT("NOT present"), RequestPayload.Num());
	}

	if (!FHttpModule::Get().IsHttpEnabled())
	{
		UE_LOGF(LogHttp, Verbose, "Http disabled. Skipping request. url=%ls", *GetURL());
		return false;
	}// Prevent overlapped requests using the same instance
	else if (CompletionStatus == EHttpRequestStatus::Processing)
	{
		UE_LOGF(LogHttp, Warning, "ProcessRequest failed. Still processing last request.");
		return false;
	}
	// Nothing to do without a valid URL
	else if (URL.IsEmpty())
	{
		UE_LOGF(LogHttp, Log, "Cannot process HTTP request: URL is empty");
		return false;
	}

	TArray<FString> AllHeaders = GetAllHeaders();

	// Create a String which emscripten can understand.
	FString RequestHeaders = FString::Join(AllHeaders, TEXT("%"));

	// set up verb (note that Verb is expected to be uppercase only)
	if (Verb == TEXT("POST"))
	{
		// If we don't pass any other Content-Type, RequestPayload is assumed to be URL-encoded by this time
		// (if we pass, don't check here and trust the request)
		check(!GetHeader("Content-Type").IsEmpty() || FGenericPlatformHttp::IsURLEncoded(RequestPayload));

		UE_MakeHTTPDataRequest(this, TCHAR_TO_ANSI(*URL), "POST", (char*)RequestPayload.GetData(), RequestPayload.Num(),TCHAR_TO_ANSI(*RequestHeaders), 1, 0, StaticReceiveCallback, StaticErrorCallback, StaticProgressCallback);
	}
	else if (Verb == TEXT("PUT"))
	{
		UE_LOGF(LogHttp, Log, "TODO: PUT");

		//TODO: PUT

		// reset the counter
		BytesSent = 0;
		return false;
	}
	else if (Verb == TEXT("GET"))
	{
		UE_MakeHTTPDataRequest(this, TCHAR_TO_ANSI(*URL), "GET", NULL, 0,TCHAR_TO_ANSI(*RequestHeaders), 1, 1, StaticReceiveCallback, StaticErrorCallback, StaticProgressCallback);
	}
	else if (Verb == TEXT("HEAD"))
	{
		UE_LOGF(LogHttp, Log, "TODO: HEAD");

		//TODO: HEAD
		return false;
	}
	else if (Verb == TEXT("DELETE"))
	{

		// If we don't pass any other Content-Type, RequestPayload is assumed to be URL-encoded by this time
		// (if we pass, don't check here and trust the request)
		check(!GetHeader("Content-Type").IsEmpty() || FGenericPlatformHttp::IsURLEncoded(RequestPayload));

		//TODO: DELETE

		UE_LOGF(LogHttp, Log, "TODO: DELETE");
		return false;
	}
	else
	{
		UE_LOGF(LogHttp, Fatal, "Unsupported verb '%ls", *Verb);
		UE_DEBUG_BREAK();
	}

	return true;
}

bool FWasmHttpRequest::ProcessRequest()
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::ProcessRequest()");

	bool bStarted = false;
	if (!FHttpModule::Get().GetHttpManager().IsDomainAllowed(URL))
	{
		UE_LOGF(LogHttp, Warning, "ProcessRequest failed. URL '%ls' is not using a allowlisted domain. %p", *URL, this);
	}
	else if (!StartRequest())
	{
		UE_LOGF(LogHttp, Warning, "Processing HTTP request failed. Increase verbosity for additional information.");
	}
	else
	{
		bStarted = true;
	}

	if (!bStarted)
	{
		// No response since connection failed
		Response = nullptr;
		// Cleanup and call delegate
		FinishedRequest();
	}
	else
	{
		// Mark as in-flight to prevent overlapped requests using the same object
		CompletionStatus = EHttpRequestStatus::Processing;
		// Response object to handle data that comes back after starting this request
		Response = MakeShareable(new FWasmHttpResponse(*this));
		// Add to global list while being processed so that the ref counted request does not get deleted
		FHttpModule::Get().GetHttpManager().AddThreadedRequest(SharedThis(this));
		// reset timeout
		ElapsedTime = 0.0f;

		UE_LOGF(LogHttp, Verbose, "Request %p is waiting for processing", this);
	}

	return bStarted;
}

void FWasmHttpRequest::FinishedRequest()
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::FinishedRequest()");

	// if completed, get more info
	if (bCompleted)
	{
		if (Response.IsValid())
		{
			Response->bSucceeded = EHttpResponseCodes::IsOk(Response->HttpCode);
			Response->ContentLength = Response->TotalBytesRead;
		}
	}

	// if just finished, mark as stopped async processing
	if (Response.IsValid())
	{
		Response->bIsReady = true;
	}

	// Clean up session/request handles that may have been created
	CleanupRequest();

	if (Response.IsValid())
	{
		UE_LOGF(LogHttp, Verbose, "%p: request has been successfully processed. HTTP code: %d, content length: %d, actual payload size: %d", 
			this, Response->HttpCode, Response->ContentLength, Response->Payload.Num() );

		// Mark last request attempt as completed successfully
		CompletionStatus = Response->bSucceeded ? EHttpRequestStatus::Succeeded : EHttpRequestStatus::Failed;
		// Call delegate with valid request/response objects
		OnProcessRequestComplete().ExecuteIfBound(SharedThis(this),Response,Response->bSucceeded);
	}
	else
	{
		// Mark last request attempt as completed but failed
		CompletionStatus = EHttpRequestStatus::Failed;
		// No response since connection failed
		Response = NULL;
		// Call delegate with failure
		OnProcessRequestComplete().ExecuteIfBound(SharedThis(this), NULL, false);
	}
	// Remove from global list since processing is now complete
	FHttpModule::Get().GetHttpManager().RemoveRequest(SharedThis(this));
}


void FWasmHttpRequest::CleanupRequest()
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::CleanupRequest()");
	if (CompletionStatus == EHttpRequestStatus::Processing)
	{
		CancelRequest();
	}
}


void FWasmHttpRequest::CancelRequest()
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::CancelRequest()");
	bCanceled = true;
}


EHttpRequestStatus::Type FWasmHttpRequest::GetStatus() const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::GetStatus()");
	return CompletionStatus;
}

const FHttpResponsePtr FWasmHttpRequest::GetResponse() const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpRequest::GetResponse()");
	return Response;
}


void FWasmHttpRequest::Tick(float DeltaSeconds)
{
	// check for true completion/cancellation
	if (bCompleted || bCanceled)
	{
		FinishedRequest();
		return;
	}

	// keep track of elapsed seconds
	ElapsedTime += DeltaSeconds;
	const float HttpTimeout = FHttpModule::Get().GetHttpTotalTimeout();
	if (HttpTimeout > 0 && ElapsedTime >= HttpTimeout)
	{
		UE_LOGF(LogHttp, Warning, "Timeout processing Http request. %p",
			this);

		// finish it off since it is timeout
		FinishedRequest();
	}
}

float FWasmHttpRequest::GetElapsedTime() const
{
	return ElapsedTime;
}


bool FWasmHttpRequest::SetResponseBodyReceiveStream(TSharedRef<FArchive> Stream)
{
	unimplemented();
	return false;

}

void FWasmHttpRequest::SetTimeout(float InTimeoutSecs)
{
	unimplemented();

}

void FWasmHttpRequest::ClearTimeout()
{
	unimplemented();

}

TOptional<float> FWasmHttpRequest::GetTimeout() const
{
	unimplemented();
	return false;
}

void FWasmHttpRequest::SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy InThreadPolicy)
{
	unimplemented();

}

EHttpRequestDelegateThreadPolicy FWasmHttpRequest::GetDelegateThreadPolicy() const
{
	unimplemented();
	return EHttpRequestDelegateThreadPolicy::CompleteOnGameThread;
}

void FWasmHttpRequest::ProcessRequestUntilComplete()
{
	unimplemented();
}

void FWasmHttpRequest::FinishRequest()
{
	unimplemented();
}
bool FWasmHttpRequest::SetupRequest()
{
	unimplemented();
	return false;
}

void FWasmHttpRequest::AbortRequest()
{
	unimplemented();
}

bool FWasmHttpRequest::StartThreadedRequestImpl()
{
	unimplemented();
	return false;
}

bool FWasmHttpRequest::IsThreadedRequestComplete()
{
	unimplemented();
	return false;
}

void FWasmHttpRequest::TickThreadedRequest(float DeltaSeconds)
{
	unimplemented();
}

FHttpResponsePtr FWasmHttpRequest::CreateResponse()
{
	unimplemented();
	
	return MakeShared<FWasmHttpResponse>(*this);
}

void FWasmHttpRequest::MockResponseData()
{
	TSharedPtr<FWasmHttpResponse> LocalResponse = StaticCastSharedPtr<FWasmHttpResponse>(ResponseCommon);
	LocalResponse->bSucceeded = true;
}


/****************************************************************************
* FWasmHttpResponse implementation
**************************************************************************/

FWasmHttpResponse::FWasmHttpResponse(FWasmHttpRequest& InRequest)
	: FHttpResponseCommon(InRequest)
	,	Request(InRequest)
	,	TotalBytesRead(0)
	,	HttpCode(EHttpResponseCodes::Unknown)
	,	ContentLength(0)
	,	bIsReady(0)
	,	bSucceeded(0)
{
}


FWasmHttpResponse::~FWasmHttpResponse()
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpResponse::~FWasmHttpResponse()");
}


const FString& FWasmHttpResponse::GetURL() const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpResponse::GetURL()");
	return Request.GetURL();
}


FString FWasmHttpResponse::GetURLParameter(const FString& ParameterName) const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpResponse::GetURLParameter()");

	return Request.GetURLParameter(ParameterName);
}


FString FWasmHttpResponse::GetHeader(const FString& HeaderName) const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpResponse::GetHeader()");

	FString Result(TEXT(""));

	if (!bIsReady)
	{
		UE_LOGF(LogHttp, Warning, "Can't get cached header [%ls]. Response still processing. %p",
			*HeaderName, &Request);
	}
	else if (const FString* Header = Headers.Find(HeaderName))
	{
		return *Header;
	}

	return Result;
}


TArray<FString> FWasmHttpResponse::GetAllHeaders() const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpResponse::GetAllHeaders()");

	TArray<FString> Result;

	if (!bIsReady)
	{
		UE_LOGF(LogHttp, Warning, "Can't get cached headers. Response still processing. %p",&Request);
	}
	else
	{
		for (TMap<FString, FString>::TConstIterator It(Headers); It; ++It)
		{
			Result.Add(It.Key() + TEXT(": ") + It.Value());
		}
	}

	return Result;
}


FString FWasmHttpResponse::GetContentType() const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpResponse::GetContentType()");

	return GetHeader(TEXT("Content-Type"));
}


uint64 FWasmHttpResponse::GetContentLength() const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpResponse::GetContentLength()");

	return ContentLength;
}

int32 FWasmHttpResponse::GetResponseCode() const
{
	UE_LOGF(LogHttp, Verbose, "FWasmHttpResponse::GetResponseCode()");

	return HttpCode;
}

bool FWasmHttpResponse::IsReady() const
{
	if (bIsReady)
	{
		UE_LOGF(LogHttp, Verbose, "FWasmHttpResponse::IsReady()");
	}

	return bIsReady;
}

EHttpRequestStatus::Type FWasmHttpResponse::GetStatus() const
{
	unimplemented();
	return EHttpRequestStatus::Failed;
}

const FString& FWasmHttpResponse::GetEffectiveURL() const
{
	unimplemented();
	static FString Ret;
	return Ret;
}

EHttpFailureReason FWasmHttpResponse::GetFailureReason() const
{
	unimplemented();
	return EHttpFailureReason::None;
}
