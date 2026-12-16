// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GenericPlatform/GenericPlatformBackgroundHttpRequest.h"
#include "GenericPlatform/GenericPlatformBackgroundHttpResponse.h"
#include "Algo/AllOf.h"
#include "Interfaces/IHttpResponse.h"
#include "Interfaces/IHttpRequest.h"
#include "HttpModule.h"
#include "BackgroundHttpModule.h"

FGenericPlatformBackgroundHttpRequest::FGenericPlatformBackgroundHttpRequest()
	: RequestWrapper(nullptr)
{
}

FGenericPlatformBackgroundHttpRequest::~FGenericPlatformBackgroundHttpRequest()
{
	RequestWrapper.Reset();
}

bool FGenericPlatformBackgroundHttpRequest::HandleDelayedProcess()
{
	//Our request may already have a response result from associating with another already completed request. If so, lets not spin up our RequestWrapper.
	if (!GetResponse().IsValid())
	{
		//If we already have a Request Wrapper, lets keep it. Otherwise spin it up now.
		if (!RequestWrapper.IsValid())
		{
			RequestWrapper.Reset(new FGenericPlatformBackgroundHttpWrapper(SharedThis(this), NumberOfTotalRetries));
		}

		if (ensureAlwaysMsgf(RequestWrapper.IsValid(), TEXT("Failure creating FGenericPlatformBackgroundHttpWrapper! Can not process BackgroundHttp request! RequestID:%s"), *GetRequestID()))
		{
			//Start request wrapper
			RequestWrapper->MakeRequest();
		}
	}

	return RequestWrapper.IsValid() || GetResponse().IsValid();
}

void FGenericPlatformBackgroundHttpRequest::CancelRequest()
{
	RequestWrapper.Reset();
	FBackgroundHttpRequestImpl::CancelRequest();
}

void FGenericPlatformBackgroundHttpRequest::FGenericPlatformBackgroundHttpRequest::CompleteWithExistingResponseData(FBackgroundHttpResponsePtr BackgroundResponse)
{
	//Remove our request wrapper immediately so the Response cleans up ASAP instead of the user having to delete this task to clean up the Http Response.
	RequestWrapper.Reset();

	FBackgroundHttpRequestImpl::CompleteWithExistingResponseData(BackgroundResponse);
}

FGenericPlatformBackgroundHttpRequest::FGenericPlatformBackgroundHttpWrapper::FGenericPlatformBackgroundHttpWrapper(FBackgroundHttpRequestPtr Request, int MaxRetriesToAttempt)
	: OriginalRequest(Request)
	, CurrentRetryNumber(0)
	, MaxRetries(MaxRetriesToAttempt)
	, LastProgressUpdateBytes(0)
{
}

FGenericPlatformBackgroundHttpRequest::FGenericPlatformBackgroundHttpWrapper::~FGenericPlatformBackgroundHttpWrapper()
{
	CleanUpHttpRequest();
}

void FGenericPlatformBackgroundHttpRequest::FGenericPlatformBackgroundHttpWrapper::MakeRequest()
{
	if (ensureAlwaysMsgf(OriginalRequest.IsValid(), TEXT("Call to MakeRequest in BackgroundHttpWrapper without associating it to a valid BackgroundHttpRequest! Should never happen!")))
	{
		//If we have an existing HttpRequest, lets clear it out before creating a new one
		CleanUpHttpRequest();

		//Create new Request
		HttpRequest = FHttpModule::Get().CreateRequest();
		HttpRequest->OnProcessRequestComplete().BindRaw(this, &FGenericPlatformBackgroundHttpRequest::FGenericPlatformBackgroundHttpWrapper::HttpRequestComplete);
		HttpRequest->OnRequestProgress64().BindRaw(this, &FGenericPlatformBackgroundHttpRequest::FGenericPlatformBackgroundHttpWrapper::UpdateHttpProgress);

		const FString& RequestURL = GetURLForCurrentRetryNumber();
		if (!RequestURL.IsEmpty())
		{
			//Reset this value as we are restarting our progress
			LastProgressUpdateBytes = 0;

			HttpRequest->SetVerb(TEXT("GET"));
			HttpRequest->SetURL(RequestURL);
			if (const FBackgroundHttpRange RequestRange = OriginalRequest.Pin()->GetRange(); RequestRange.IsSet())
			{
				HttpRequest->SetHeader(TEXT("Range"), FString::Printf(TEXT("bytes=%llu-%llu"), RequestRange.Offset, RequestRange.Offset + RequestRange.Size - 1));
				// The range addresses the unencoded file
				HttpRequest->SetHeader(TEXT("Accept-Encoding"), TEXT("identity"));
			}
			HttpRequest->ProcessRequest();
		}
		else
		{
			UE_LOGF(LogBackgroundHttpRequest, Display, "No valid URL for Request. (No valid URL, or out of Retries) - RequestID:%ls | RetryNumber:%d | MaxRetries:%d", *OriginalRequest.Pin()->GetRequestID(), CurrentRetryNumber, MaxRetries);

			//We don't have a valid URL, so just error immediately
			HttpRequestComplete(HttpRequest, nullptr, false);
		}
	}
}

void FGenericPlatformBackgroundHttpRequest::FGenericPlatformBackgroundHttpWrapper::CleanUpHttpRequest()
{
	if (HttpRequest.IsValid())
	{
		HttpRequest->OnProcessRequestComplete().Unbind();
		HttpRequest->OnRequestProgress64().Unbind();
		HttpRequest->CancelRequest();

		HttpRequest.Reset();
	}
}

const FString FGenericPlatformBackgroundHttpRequest::FGenericPlatformBackgroundHttpWrapper::GetURLForCurrentRetryNumber()
{
	FString ReturnedURL = FString();

	int URLIndexToUse = CurrentRetryNumber;

	//Don't find a valid URL if we are already passed our retry count
	if (HasRetriesRemaining())
	{
		const TArray<FString>& RequestURLList = OriginalRequest.IsValid() ? OriginalRequest.Pin()->GetURLList() : TArray<FString>();
		if (RequestURLList.Num() > 0)
		{
			//If our number is too high, lets loop back around to the start of the list
			while ((URLIndexToUse >= 0) && (!RequestURLList.IsValidIndex(URLIndexToUse)))
			{
				URLIndexToUse -= RequestURLList.Num();
			}
		}

		if (RequestURLList.IsValidIndex(URLIndexToUse))
		{
			ReturnedURL = RequestURLList[URLIndexToUse];
		}
	}

	return ReturnedURL;
}

void FGenericPlatformBackgroundHttpRequest::FGenericPlatformBackgroundHttpWrapper::HttpRequestComplete(FHttpRequestPtr HttpRequestIn, FHttpResponsePtr HttpResponse, bool bSuccess)
{
	const FBackgroundHttpRequestPtr Request = OriginalRequest.Pin();
	if (ensureAlwaysMsgf(Request.IsValid(), TEXT("Received HttpRequestComplete callback with invalid OriginalRequest pointer! Can not complete request!")))
	{
		// A server that ignores the Range header answers 200 with the whole file, which is not what was asked for
		const FBackgroundHttpRange RequestRange = Request->GetRange();
		if (bSuccess && RequestRange.IsSet() && HttpResponse.IsValid())
		{
			const uint64 LastByte = RequestRange.Offset + RequestRange.Size - 1;
			const FString ContentRange = HttpResponse->GetHeader(TEXT("Content-Range"));
			const FString ExpectedContentRange = FString::Printf(TEXT("bytes %llu-%llu/"), RequestRange.Offset, LastByte);

			// The complete length is "*" or a number past the last byte
			const FString CompleteLength = ContentRange.StartsWith(ExpectedContentRange) ? ContentRange.RightChop(ExpectedContentRange.Len()) : FString();
			const bool bValidContentRange = CompleteLength == TEXT("*")
				|| (!CompleteLength.IsEmpty() && Algo::AllOf(CompleteLength, [](TCHAR Char) { return FChar::IsDigit(Char); }) && FCString::Strtoui64(*CompleteLength, nullptr, 10) > LastByte);

			// An encoded body does not hold the requested bytes of the unencoded file
			const FString ContentEncoding = HttpResponse->GetHeader(TEXT("Content-Encoding")).TrimStartAndEnd();
			const bool bIsEncoded = !ContentEncoding.IsEmpty() && !ContentEncoding.Equals(TEXT("identity"), ESearchCase::IgnoreCase);

			if (HttpResponse->GetResponseCode() != EHttpResponseCodes::PartialContent || static_cast<uint64>(HttpResponse->GetContent().Num()) != RequestRange.Size
				|| !bValidContentRange || bIsEncoded)
			{
				UE_LOGF(LogBackgroundHttpRequest, Warning, "Ranged request got code %d with %d bytes, Content-Range '%ls' and Content-Encoding '%ls', expected 206 with %llu bytes, '%ls' followed by * or a length past %llu and no encoding - RequestID:%ls", HttpResponse->GetResponseCode(), HttpResponse->GetContent().Num(), *ContentRange, *ContentEncoding, RequestRange.Size, *ExpectedContentRange, LastByte, *Request->GetRequestID());
				bSuccess = false;
			}
		}

		//Create a new FGenericPlatformBackgroundHttpRequest from the HttpRequest/Response
		// Ranges of one URL need their own temp file; a whole file keeps the temp file of its URL
		const FString TempFileRequestID = RequestRange.IsSet() ? Request->GetRequestID() : FString();
		FBackgroundHttpResponsePtr ConstructedResponse = MakeShareable(new FGenericPlatformBackgroundHttpResponse(HttpRequestIn, HttpResponse, bSuccess, TempFileRequestID));

		//Let the FGenericPlatformBackgroundHttpResponse drive if this succeeded or not
		const bool bRequestWasSuccessful = EHttpResponseCodes::IsOk(ConstructedResponse->GetResponseCode());

		UE_LOGF(LogBackgroundHttpRequest, Display, "Underlying HttpRequest complete - RequestID:%ls | bRequestWasSuccessfull:%d | CurrentRetryNumber:%d | MaxRetries:%d", *Request->GetRequestID(), (int)(bRequestWasSuccessful), CurrentRetryNumber, MaxRetries);

		//Attempt a retry on failure
		if (!bRequestWasSuccessful && HasRetriesRemaining())
		{
			++CurrentRetryNumber;
			MakeRequest();
		}
		else
		{
			//Pass constructed response to our BackgroundRequest so it can complete itself using this response
			Request->CompleteWithExistingResponseData(ConstructedResponse);
		}
	}
}

bool FGenericPlatformBackgroundHttpRequest::FGenericPlatformBackgroundHttpWrapper::HasRetriesRemaining() const
{
	return (CurrentRetryNumber <= MaxRetries);
}

void FGenericPlatformBackgroundHttpRequest::FGenericPlatformBackgroundHttpWrapper::UpdateHttpProgress(FHttpRequestPtr UnderlyingHttpRequest, uint64 BytesSent, uint64 BytesReceived)
{
	if (ensureAlwaysMsgf(OriginalRequest.IsValid(), TEXT("Received UpdateHttpProgress callback with invalid OriginalRequest pointer! Can not update request progress!")))
	{
		ensureAlwaysMsgf((BytesReceived >= LastProgressUpdateBytes), TEXT("Invalid Byte Difference in UpdateHttpProgress -- LastProgressUpdateBytes:%llu | BytesSent:%llu | BytesReceived:%llu"), LastProgressUpdateBytes, BytesSent, BytesReceived);
		const uint64 ByteDifference = BytesReceived - LastProgressUpdateBytes;
		LastProgressUpdateBytes = BytesReceived;

		UE_LOGF(LogBackgroundHttpRequest, VeryVerbose, "HttpRequest Progress Update- RequestID:%ls | BytesSent: %llu | BytesReceived:%llu | BytesReceivedSinceLastUpdate:%llu", *OriginalRequest.Pin()->GetRequestID(), BytesSent, BytesReceived, ByteDifference);

		OriginalRequest.Pin()->OnProgressUpdated().ExecuteIfBound(OriginalRequest.Pin(), BytesReceived, ByteDifference);
	}
}
