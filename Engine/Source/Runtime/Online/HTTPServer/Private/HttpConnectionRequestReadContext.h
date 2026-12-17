// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once
#include "CoreMinimal.h"
#include "HttpConnectionContext.h"
#include "HttpConnectionStream.h"

struct FHttpServerRequest;
struct FHttpConnection;

class FSocket;

DECLARE_LOG_CATEGORY_EXTERN(LogHttpConnectionRequestReadContext, Log, All);

struct FHttpConnectionRequestReadContext final : public FHttpConnectionContext
{
public:

	/**
	 * Constructor
	 *
	 * @param InStream The underlying connection, which must outlive this context
	 */
	explicit FHttpConnectionRequestReadContext(IHttpConnectionStream& InStream);

	/**
	 * Constructor for reading straight from a plain socket
	 *
	 * @param InSocket The underlying connection, which the caller keeps ownership of
	 */
	FHttpConnectionRequestReadContext(FSocket* InSocket);

	/**
	 * Reads a request from the connection

	 * @param DeltaTime The elapsed time since the last invocation
	 * @return The state of the read context
	 */
	EHttpConnectionContextState ReadStream(float DeltaTime);

	/**
	 * Gets the internally stored request object
	 */
	FORCEINLINE TSharedPtr<FHttpServerRequest> GetRequest() const
	{
		return Request;
	}

	/**
	 * Whether the request line of the current read named the HEAD method, even if a later step rejected the request.
	 */
	FORCEINLINE bool IsHeadRequest() const
	{
		return bIsHeadRequest;
	}

	bool HasOnlyEmptyLines() const
	{
		return HeaderBytes.IsEmpty() && !bParseHeaderComplete;
	}

	FORCEINLINE bool HasPartialInterimResponse() const
	{
		return InterimResponseBytesSent > 0 && (InterimResponseBytesSent < InterimResponseBytes.Num() || Stream.GetPendingSendSize() > 0);
	}

	/** Removes complete leading empty lines before deciding whether retained bytes can start a request. */
	void DiscardRetainedLeadingEmptyLines();

	/**
	 * Resets the internal state, keeping the bytes of a pipelined request.
	 * Should be called for every read.
	 */
	void ResetContext();
	void AbandonRequest();

	/**
	 * Whether bytes received after the previous request are waiting to be parsed.
	 * These bytes can begin the next request without another socket read.
	 */
	FORCEINLINE bool HasRetainedRequestBytes() const
	{
		return RetainedBytesOffset < RetainedBytes.Num();
	}

	/**
	 * Get the time in seconds spent waiting for the socket to be readable.
	 */
	float GetSecondsWaitingForReadableSocket() const
	{
		return SecondsWaitingForReadableSocket;
	}

	/**
	 * Add time (in seconds) spent waiting for the socket to be readable.
	 */
	void AddSecondsWaitingForReadableSocket(float Seconds)
	{
		SecondsWaitingForReadableSocket += Seconds;
	}

	/**
	 * Reset the time spent waiting for the socket to be readable.
	 */
	void ResetSecondsWaitingForReadableSocket()
	{
		SecondsWaitingForReadableSocket = 0.f;
	}

private:

	/** Scans new request-line bytes and checks the target's length in octets. */
	bool ValidateIncrementalRequestTargetLength(int32 MaxRequestTargetBytes);

	/**
	 * Validates comma-separated list fields against the empty-element limit.
	 *
	 * @param InRequest The request to validate
	 * @return true if within limits, false if rejected with 400
	 */
	bool ValidateCommaSeparatedListFields(const FHttpServerRequest& InRequest);

	/**
	 * Parses the request header
	 *
	 * @param  ByteBuffer The bytes to parse
	 * @param  BufferLen The length of the supplied byte buffer
	 * @return true if no error was encountered, false otherwise 
	 */
	bool ParseHeader(const uint8* ByteBuffer, int32 BufferLen, int32& OutBytesConsumed);

	/**
	 * Parses the request body
	 *
	 * @param  ByteBuffer The bytes to parse
	 * @param  BufferLen The length of the supplied byte buffer
	 * @param  OutBytesConsumed The number of bytes that belong to this request body
	 * @return true if no error was encountered, false otherwise
	 */
	bool ParseBody(const uint8* ByteBuffer, int32 BufferLen, int32& OutBytesConsumed);

	/**
	 * Parses received bytes up to the end of the current request
	 *
	 * @param  ByteBuffer The bytes to parse
	 * @param  BufferLen The length of the supplied byte buffer
	 * @param  OutBytesConsumed The number of bytes that belong to this request
	 * @return true if no error was encountered, false otherwise
	 */
	bool ParseBytes(const uint8* ByteBuffer, int32 BufferLen, int32& OutBytesConsumed);

	/**
	 * Decodes chunked transfer coding (RFC 9112 Section 7.1) as its bytes arrive
	 *
	 * @param  ByteBuffer The bytes to decode
	 * @param  BufferLen The length of the supplied byte buffer
	 * @param  OutBytesConsumed The number of bytes that belong to this request body
	 * @return true if no error was encountered, false otherwise
	 */
	bool ParseChunkedBody(const uint8* ByteBuffer, int32 BufferLen, int32& OutBytesConsumed);

	/**
	 * Replaces the chunked framing fields with the decoded length (RFC 9112 Section 7.1.3)
	 */
	void CompleteChunkedBody();

	/**
	 * Determines the request body framing from Transfer-Encoding (RFC 9112 Sections 6.1 and 6.3)
	 *
	 * @param InRequest The request to read
	 * @return true if the framing is supported, false otherwise
	 */
	bool ParseTransferEncoding(const FHttpServerRequest& InRequest);

	/**
	 * Determines whether InRequest is valid
	 * @param InRequest The request to validate
	 * eg: Requests with an invalid Content-Length are invalid, with a 400
	 * eg: GET requests with a non-zero Content-Length are invalid, with a 400
	 * eg: PUT and POST requests without a Content-Length are invalid, with a 411
	 *
	 * @return true if InRequest is valid, false otherwise
	 */
	bool IsRequestValid(const FHttpServerRequest& InRequest);

	/**
	* Builds an FHttpServerRequest from the caller-supplied http header string
	*
	* @param RequestHeader The complete http request header string
	* @return An instantiated request object with valid input, nullptr otherwise
	*/
	TSharedPtr<FHttpServerRequest> BuildRequest(const FString& RequestHeader);

	/** Result of reading the Content-Length header of a request */
	enum class EContentLengthParseResult : uint8
	{
		/** The request has no Content-Length header */
		Missing,
		/** The request has one valid length, possibly listed more than once */
		Valid,
		/** The field value cannot be parsed as one supported length */
		Invalid
	};

	/**
	 * Gets the expected Content-Length of InRequest, validated against RFC 9112 Section 6.3

	 * @param InRequest The request to read
	 * @param OutContentLength Set to the respective content length when returns Valid
	 * @return Whether the content length is missing, valid, or invalid
	 */
	static EContentLengthParseResult ParseContentLength(const FHttpServerRequest& InRequest, int32& OutContentLength);

private:

	/** Set only by the socket constructor, which has to supply the stream itself */
	TUniquePtr<IHttpConnectionStream> OwnedStream;
	/** The underlying connection */
	IHttpConnectionStream& Stream;
	/** Internal request state. */
	TSharedPtr<FHttpServerRequest> Request;
	/** Whether the header has been fully parsed */
	bool bParseHeaderComplete = false;
	/** Whether the body has been fully parsed */
	bool bParseBodyComplete = false;
	bool bStrictParsing = true;
	/** Whether the request line named HEAD, kept after the request object is discarded so an error response sends no content */
	bool bIsHeadRequest = false;
	/** State variable which stores incoming header bytes */
	TArray<uint8> HeaderBytes;
	int32 RequestLineStart = 0;
	int32 RequestLineScanOffset = 0;
	int32 RequestTargetStart = INDEX_NONE;
	int32 RequestTargetEnd = INDEX_NONE;
	/** State variable which tracks bytes read for an incoming request */
	int32 IncomingRequestBodyBytesToRead = 0;
	/** Bytes received after a complete request, which begin the next request on this connection */
	TArray<uint8> RetainedBytes;
	int32 RetainedBytesOffset = 0;

	/** The position of the chunked body decoder within the chunked-body grammar */
	enum class EChunkedBodyState : uint8
	{
		ChunkSize,
		ChunkExtension,
		ChunkSizeLineFeed,
		ChunkData,
		ChunkDataCarriageReturn,
		ChunkDataLineFeed,
		TrailerLineStart,
		TrailerLine,
		TrailerLineFeed,
		FinalLineFeed,
		Complete
	};

	/** Whether the request body uses the chunked transfer coding */
	bool bChunkedRequestBody = false;
	/** The chunked body decoder state */
	EChunkedBodyState ChunkedBodyState = EChunkedBodyState::ChunkSize;
	/** The size, or the remaining data bytes, of the current chunk */
	int64 ChunkBytesRemaining = 0;
	/** The number of hexadecimal digits in the current chunk-size */
	int32 ChunkSizeDigits = 0;
	/** The number of bytes in the current chunk-size line */
	int32 ChunkLineBytes = 0;
	TArray<uint8> ChunkExtensionBytes;
	/** The number of bytes in the trailer section */
	int32 TrailerSectionBytes = 0;
	/** Whether the current trailer field line has reached its colon */
	bool bTrailerFieldNameComplete = false;
	/** The number of bytes in the current trailer field name */
	int32 TrailerFieldNameBytes = 0;

	/** A 100 (Continue) response that is not yet fully written */
	TArray<uint8> InterimResponseBytes;
	/** The number of InterimResponseBytes already written */
	int32 InterimResponseBytesSent = 0;

	/**
	 * Writes any pending 100 (Continue) response
	 *
	 * @return false if the socket failed, true otherwise
	 */
	bool FlushInterimResponse();

	/**
	 * Prepares a 100 (Continue) response for a request whose complete header section expects one (RFC 9110 Section 10.1.1)
	 */
	void QueueContinueResponse();
	/** The time spent waiting for the socket to be readable. */
	float SecondsWaitingForReadableSocket = 0.f;
};
