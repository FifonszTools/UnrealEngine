// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Containers/UnrealString.h"
#include "Containers/Map.h"
#include "GenericPlatform/HttpRequestCommon.h"
#include "GenericPlatform/HttpResponseCommon.h"
#include "Interfaces/IHttpResponse.h"

/**
* Wasm implementation of an Http request
*/
class FWasmHttpRequest : public FHttpRequestCommon
{
public:
	// implementation friends
	friend class FWasmHttpResponse;

	//~ Begin IHttpBase Interface
	virtual const FString& GetURL() const override;
	virtual FString GetURLParameter(const FString& ParameterName) const override;
	virtual FString GetHeader(const FString& HeaderName) const override;
	virtual TArray<FString> GetAllHeaders() const override;
	virtual FString GetContentType() const override;
	virtual uint64 GetContentLength() const override;
	virtual const TArray<uint8>& GetContent() const override;

	virtual const FString& GetEffectiveURL() const override;
	virtual EHttpFailureReason GetFailureReason() const override;
	//~ End IHttpBase Interface


	virtual void FinishRequest() override;
	virtual bool SetupRequest() override;
	virtual void AbortRequest() override;
	virtual bool StartThreadedRequestImpl() override;
	virtual bool IsThreadedRequestComplete() override;
	virtual void TickThreadedRequest(float DeltaSeconds) override;

	//~ Begin IHttpRequest Interface
	virtual FString GetVerb() const override;
	virtual void SetVerb(const FString& InVerb) override;
	virtual void SetURL(const FString& InURL) override;
	virtual void SetContent(const TArray<uint8>& ContentPayload) override;
	virtual void SetContent(TArray<uint8>&& ContentPayload) override;
	virtual void SetContentAsString(const FString& ContentString) override;
	virtual bool SetContentAsStreamedFile(const FString& Filename) override;
	virtual bool SetContentFromStream(TSharedRef<FArchive> Stream) override;
	virtual void SetHeader(const FString& HeaderName, const FString& HeaderValue) override;
	virtual void AppendToHeader(const FString& HeaderName, const FString& AdditionalHeaderValue) override;
	virtual bool ProcessRequest() override;
	virtual void CancelRequest() override;
	virtual EHttpRequestStatus::Type GetStatus() const override;
	virtual const FHttpResponsePtr GetResponse() const override;
	virtual void Tick(float DeltaSeconds) override;
	virtual float GetElapsedTime() const override;

	virtual bool SetResponseBodyReceiveStream(TSharedRef<FArchive> Stream) override;
	virtual void SetTimeout(float InTimeoutSecs) override;
	virtual void ClearTimeout() override;
	virtual TOptional<float> GetTimeout() const override;
	virtual void SetDelegateThreadPolicy(EHttpRequestDelegateThreadPolicy InThreadPolicy) override;
	virtual EHttpRequestDelegateThreadPolicy GetDelegateThreadPolicy() const override;
	virtual void ProcessRequestUntilComplete() override;
	virtual FHttpResponsePtr CreateResponse() override;
	virtual void MockResponseData() override;
	//~ End IHttpRequest Interface

	/**
	* Marks request as completed.
	*/
	inline void MarkAsCompleted()
	{
		bCompleted = true;
	}

	/**
	* Constructor
	*/
	FWasmHttpRequest();

	/**
	* Destructor.
	*/
	virtual ~FWasmHttpRequest();


private:

	/**
	* Create the session connection and initiate the web request
	*
	* @return true if the request was started
	*/
	bool StartRequest();

	/**
	* Process state for a finished request that no longer needs to be ticked
	* Calls the completion delegate
	*/
	void FinishedRequest();

	/**
	* Close session/request handles and unregister callbacks
	*/
	virtual void CleanupRequest() override;

	static void StaticReceiveCallback(void *arg, void *buffer, uint32 size, void* httpHeaders, int httpStatusCode);
	void ReceiveCallback(void *arg, void *buffer, uint32 size, void* httpHeaders, int httpStatusCode);
	static void StaticErrorCallback(void* arg, int httpStatusCode, const char* httpStatusText);
	void ErrorCallback(void* arg, int httpStatusCode, const char* httpStatusText);
	static void StaticProgressCallback(void* arg, int Loaded, int Total);
	void ProgressCallback(void* arg, int Loaded, int Total);

private:
	/** The response object which we will use to pair with this request */
	TSharedPtr<class FWasmHttpResponse> Response;

	/** BYTE array payload to use with the request. Typically for a POST */
	TArray<uint8> RequestPayload;

	/** Current status of request being processed */
	EHttpRequestStatus::Type CompletionStatus;

	/** Cached URL */
	FString			URL;
	/** Cached verb */
	FString			Verb;
	/** Set to true if request has been canceled */
	bool			bCanceled;
	/** Set to true when request has been completed */
	bool			bCompleted;
	/** Number of bytes sent already */
	uint32			BytesSent;
	/** Mapping of header section to values. */
	TMap<FString, FString> Headers;
	/** Total elapsed time in seconds since the start of the request */
	float ElapsedTime;
};

// expose WasmJavaScriptFx.js functions
extern "C" {
	void Register_OnBeforeUnload(void *arg, void(*callback)(void*));
	void UnRegister_OnBeforeUnload(void *arg, void(*callback)(void*));
}


/**
* Wasm implementation of an Http response
*/
class FWasmHttpResponse : public FHttpResponseCommon
{

public:
	// implementation friends
	friend class FWasmHttpRequest;


	//~ Begin IHttpBase Interface
	virtual const FString& GetURL() const override;
	virtual FString GetURLParameter(const FString& ParameterName) const override;
	virtual FString GetHeader(const FString& HeaderName) const override;
	virtual TArray<FString> GetAllHeaders() const override;
	virtual FString GetContentType() const override;
	virtual uint64 GetContentLength() const override;

	virtual EHttpRequestStatus::Type GetStatus() const override;
	virtual const FString& GetEffectiveURL() const override;
	virtual EHttpFailureReason GetFailureReason() const override;

	//~ End IHttpBase Interface

	//~ Begin IHttpResponse Interface
	virtual int32 GetResponseCode() const override;
	//~ End IHttpResponse Interface

	/**
	* Check whether a response is ready or not.
	*/
	bool IsReady() const;

	/**
	* Constructor
	*
	* @param InRequest - original request that created this response
	*/
	FWasmHttpResponse(FWasmHttpRequest& InRequest);

	/**
	* Destructor
	*/
	virtual ~FWasmHttpResponse();


private:

	/** Request that owns this response */
	FWasmHttpRequest& Request;

	/** Caches how many bytes of the response we've read so far */
	int32 TotalBytesRead;
	/** Cached code from completed response */
	int32 HttpCode;
	/** Cached content length from completed response */
	int32 ContentLength;
	/** True when the response has finished async processing */
	int32 volatile bIsReady;
	/** True if the response was successfully received/processed */
	int32 volatile bSucceeded;

};
