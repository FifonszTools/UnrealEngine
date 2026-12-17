// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HttpConnectionRequestReadContext.h"
#include "Algo/AllOf.h"
#include "Containers/ArrayView.h"
#include "HAL/IConsoleManager.h"
#include "HttpServerConfig.h"
#include "HttpServerConstants.h"
#include "HttpServerConstantsPrivate.h"
#include "HttpServerFieldSyntax.h"
#include "HttpServerHttpVersion.h"
#include "HttpServerRequest.h"
#include "HttpConnectionContext.h"
#include "IPAddress.h"
#include "PlatformHttp.h"
#include "Sockets.h"
#include "SocketSubsystem.h"

DEFINE_LOG_CATEGORY(LogHttpConnectionRequestReadContext)

static TAutoConsoleVariable<bool> CVarHttpServerStrictParsingEnabled(TEXT("HTTPServer.StrictParsingEnabled"), true, TEXT("Disable to accept legacy method spelling, request separators, relaxed target characters and missing or empty Host fields. Framing, scheme and byte limits still apply."));

static TAutoConsoleVariable<bool> CVarHttpServerPipeliningEnabled(
	TEXT("HTTPServer.PipeliningEnabled"),
	true,
	TEXT("Whether bytes a client sends after the end of a request are read as its next request (RFC 9112 section 9.3.2). When disabled, such a request is answered with 400.")
);

namespace HttpRequestHeaderUtils
{
	static bool IsHttpOptionalWhitespace(const TCHAR Character)
	{
		return Character == TEXT(' ') || Character == TEXT('\t');
	}

	static FString TrimHttpOptionalWhitespace(const FString& Value)
	{
		int32 Start = 0;
		int32 End = Value.Len();
		while (Start < End && IsHttpOptionalWhitespace(Value[Start]))
		{
			++Start;
		}
		while (End > Start && IsHttpOptionalWhitespace(Value[End - 1]))
		{
			--End;
		}
		return Value.Mid(Start, End - Start);
	}

	/**
	 * Maps each header section octet to one code unit, so the start-line and field lines are split on octets as RFC 9112 section 2.2 requires.
	 * Malformed UTF-8 cannot become a delimiter, such as the '?' that the UTF-8 decoder substitutes, before the elements are extracted.
	 */
	static FString OctetsToString(const uint8* Octets, const int32 NumOctets)
	{
		// Writes the character array directly, because AppendChar would drop a NUL octet that BuildRequest must reject.
		FString OctetString;
		if (NumOctets > 0)
		{
			TArray<TCHAR, FString::AllocatorType>& Chars = OctetString.GetCharArray();
			Chars.SetNumUninitialized(NumOctets + 1);
			for (int32 Index = 0; Index < NumOctets; ++Index)
			{
				Chars[Index] = static_cast<TCHAR>(Octets[Index]);
			}
			Chars[NumOctets] = TCHAR('\0');
		}
		return OctetString;
	}

	/** Decodes one element that octet parsing extracted from `OctetsToString` output as UTF-8, the encoding handlers receive. */
	static FString DecodeElement(const FStringView OctetElement)
	{
		TArray<uint8> Octets;
		Octets.SetNumUninitialized(OctetElement.Len());
		for (int32 Index = 0; Index < OctetElement.Len(); ++Index)
		{
			Octets[Index] = static_cast<uint8>(OctetElement[Index]);
		}
		const FUTF8ToTCHAR Decoded(reinterpret_cast<const ANSICHAR*>(Octets.GetData()), Octets.Num());
		return FString::ConstructFromPtrSize(Decoded.Get(), Decoded.Length());
	}

	// RFC 9110 sections 5.6.1, 5.6.4 and 10.1.1: commas inside quoted expectation values
	// and quoted-pairs do not delimit members.
	template <typename VisitMemberType>
	static bool VisitCommaSeparatedMembers(FStringView Value, bool bAllowQuotedValues, VisitMemberType VisitMember)
	{
		int32 MemberStart = 0;
		bool bInQuotes = false;
		for (int32 Index = 0; Index < Value.Len(); ++Index)
		{
			const TCHAR Character = Value[Index];
			if (bInQuotes && Character == TEXT('\\'))
			{
				++Index;
			}
			else if (bAllowQuotedValues && Character == TEXT('"'))
			{
				bInQuotes = !bInQuotes;
			}
			else if (!bInQuotes && Character == TEXT(','))
			{
				if (!VisitMember(Value.Mid(MemberStart, Index - MemberStart)))
				{
					return false;
				}
				MemberStart = Index + 1;
			}
		}
		// An unterminated quoted value is never interpreted as a standalone expectation.
		return VisitMember(Value.RightChop(MemberStart));
	}

	static FStringView TrimMemberWhitespace(FStringView Value)
	{
		while (!Value.IsEmpty() && IsHttpOptionalWhitespace(Value[0]))
		{
			Value.RightChopInline(1);
		}
		while (!Value.IsEmpty() && IsHttpOptionalWhitespace(Value[Value.Len() - 1]))
		{
			Value = Value.Left(Value.Len() - 1);
		}
		return Value;
	}

	static bool TryParseContentLengthValue(FStringView Value, int32& OutContentLength)
	{
		if (Value.IsEmpty())
		{
			return false;
		}

		int32 ContentLength = 0;
		for (const TCHAR Character : Value)
		{
			if (Character < TEXT('0') || Character > TEXT('9'))
			{
				return false;
			}

			const int32 Digit = Character - TEXT('0');
			if (ContentLength > (MAX_int32 - Digit) / 10)
			{
				return false;
			}
			ContentLength = ContentLength * 10 + Digit;
		}

		OutContentLength = ContentLength;
		return true;
	}
}

namespace HttpRequestChunkedUtils
{
	/** The longest chunk-size line, with its chunk extensions and CRLF, that a request may send */
	static constexpr int32 MaxChunkLineBytes = 4096;
	/** The longest trailer section, with its final empty line, that a request may send */
	static constexpr int32 MaxTrailerSectionBytes = 16 * 1024;

	static int32 HexDigitValue(const uint8 Character)
	{
		if (Character >= '0' && Character <= '9')
		{
			return Character - '0';
		}
		if (Character >= 'a' && Character <= 'f')
		{
			return Character - 'a' + 10;
		}
		if (Character >= 'A' && Character <= 'F')
		{
			return Character - 'A' + 10;
		}
		return -1;
	}

	/** Field values and chunk extensions allow HTAB, SP, visible characters, and obs-text */
	static bool IsControlCharacter(const uint8 Character)
	{
		return (Character < ' ' && Character != '\t') || Character == 0x7f;
	}

	static bool AreChunkExtensionsValid(TConstArrayView<uint8> Bytes)
	{
		int32 Index = 0;
		const auto SkipWhitespace = [Bytes, &Index]()
		{
			while (Index < Bytes.Num() && HttpRequestHeaderUtils::IsHttpOptionalWhitespace(Bytes[Index]))
			{
				++Index;
			}
		};
		const auto ConsumeToken = [Bytes, &Index]()
		{
			const int32 Start = Index;
			while (Index < Bytes.Num() && UE::HttpServer::FieldSyntax::IsTokenCharacter(Bytes[Index]))
			{
				++Index;
			}
			return Index > Start;
		};

		while (Index < Bytes.Num())
		{
			SkipWhitespace();
			if (Index == Bytes.Num() || Bytes[Index++] != ';')
			{
				return false;
			}
			SkipWhitespace();
			if (!ConsumeToken())
			{
				return false;
			}
			const int32 NameEnd = Index;
			SkipWhitespace();
			if (Index == Bytes.Num() || Bytes[Index] != '=')
			{
				Index = NameEnd;
				continue;
			}
			++Index;
			SkipWhitespace();
			if (Index == Bytes.Num())
			{
				return false;
			}
			if (Bytes[Index] != '"')
			{
				if (!ConsumeToken())
				{
					return false;
				}
				continue;
			}

			++Index;
			while (Index < Bytes.Num() && Bytes[Index] != '"')
			{
				uint8 Character = Bytes[Index++];
				if (Character == '\\')
				{
					if (Index == Bytes.Num())
					{
						return false;
					}
					Character = Bytes[Index++];
				}
				if (IsControlCharacter(Character))
				{
					return false;
				}
			}
			if (Index == Bytes.Num())
			{
				return false;
			}
			++Index;
		}
		return true;
	}
}

namespace HttpRequestTargetUtils
{
	static bool IsAsciiAlpha(const TCHAR Character)
	{
		return (Character >= TEXT('a') && Character <= TEXT('z')) || (Character >= TEXT('A') && Character <= TEXT('Z'));
	}

	static bool IsAsciiDigit(const TCHAR Character)
	{
		return Character >= TEXT('0') && Character <= TEXT('9');
	}

	static bool IsHexDigit(const TCHAR Character)
	{
		return IsAsciiDigit(Character) || (Character >= TEXT('a') && Character <= TEXT('f')) || (Character >= TEXT('A') && Character <= TEXT('F'));
	}

	/** RFC 3986 Section 2.2 and 2.3: unreserved / sub-delims, the literal characters of reg-name (Section 3.2.2). */
	static bool IsRegNameCharacter(const TCHAR Character)
	{
		return IsAsciiAlpha(Character) || IsAsciiDigit(Character) || (Character != TEXT('\0') && FCString::Strchr(TEXT("-._~!$&'()*+,;="), Character) != nullptr);
	}

	/** RFC 3986 Section 2.1: every '%' starts a pct-encoded triplet; other characters must satisfy the predicate. */
	template <typename PredicateType>
	static bool IsValidPercentEncodedComponent(const FStringView Text, PredicateType&& IsAllowed)
	{
		for (int32 Index = 0; Index < Text.Len(); ++Index)
		{
			if (Text[Index] == TEXT('%'))
			{
				if (Index + 2 >= Text.Len() || !IsHexDigit(Text[Index + 1]) || !IsHexDigit(Text[Index + 2]))
				{
					return false;
				}
				Index += 2;
			}
			else if (!IsAllowed(Text[Index]))
			{
				return false;
			}
		}
		return true;
	}

	static TArray<FStringView> SplitOnColon(const FStringView Text)
	{
		TArray<FStringView> Groups;
		if (Text.IsEmpty())
		{
			return Groups;
		}
		int32 Start = 0;
		for (int32 Index = 0; Index <= Text.Len(); ++Index)
		{
			if (Index == Text.Len() || Text[Index] == TEXT(':'))
			{
				Groups.Add(Text.Mid(Start, Index - Start));
				Start = Index + 1;
			}
		}
		return Groups;
	}

	/** RFC 3986 Section 3.2.2: dec-octet, without leading zeros. */
	static bool IsValidDecimalOctet(const FStringView Text)
	{
		if (Text.IsEmpty() || Text.Len() > 3 || (Text.Len() > 1 && Text[0] == TEXT('0')))
		{
			return false;
		}
		int32 Value = 0;
		for (const TCHAR Character : Text)
		{
			if (!IsAsciiDigit(Character))
			{
				return false;
			}
			Value = Value * 10 + (Character - TEXT('0'));
		}
		return Value <= 255;
	}

	/** RFC 3986 Section 3.2.2: IPv4address = dec-octet "." dec-octet "." dec-octet "." dec-octet */
	static bool IsValidIpv4Address(const FStringView Text)
	{
		int32 OctetCount = 0;
		int32 Start = 0;
		for (int32 Index = 0; Index <= Text.Len(); ++Index)
		{
			if (Index == Text.Len() || Text[Index] == TEXT('.'))
			{
				if (++OctetCount > 4 || !IsValidDecimalOctet(Text.Mid(Start, Index - Start)))
				{
					return false;
				}
				Start = Index + 1;
			}
		}
		return OctetCount == 4;
	}

	static bool IsValidIpv6HexGroup(const FStringView Group)
	{
		return !Group.IsEmpty() && Group.Len() <= 4 && Algo::AllOf(Group, IsHexDigit);
	}

	/** Counts the 16-bit pieces in a run of IPv6 groups, where a trailing IPv4 address supplies two pieces. */
	static TOptional<int32> CountIpv6Pieces(TConstArrayView<FStringView> Groups)
	{
		if (Groups.IsEmpty())
		{
			return 0;
		}
		for (int32 Index = 0; Index + 1 < Groups.Num(); ++Index)
		{
			if (!IsValidIpv6HexGroup(Groups[Index]))
			{
				return {};
			}
		}
		if (IsValidIpv6HexGroup(Groups.Last()))
		{
			return Groups.Num();
		}
		if (IsValidIpv4Address(Groups.Last()))
		{
			return Groups.Num() + 1;
		}
		return {};
	}

	/** RFC 3986 Section 3.2.2: IPv6address, with at most one "::" elision. */
	static bool IsValidIpv6Address(const FStringView Text)
	{
		const int32 ElisionIndex = Text.Find(TEXT("::"));
		if (ElisionIndex == INDEX_NONE)
		{
			const TOptional<int32> Pieces = CountIpv6Pieces(SplitOnColon(Text));
			return Pieces.IsSet() && Pieces.GetValue() == 8;
		}

		const FStringView Before = Text.Left(ElisionIndex);
		const FStringView After = Text.RightChop(ElisionIndex + 2);
		if (After.Find(TEXT("::")) != INDEX_NONE)
		{
			return false;
		}
		const TArray<FStringView> BeforeGroups = SplitOnColon(Before);
		if (!Algo::AllOf(BeforeGroups, IsValidIpv6HexGroup))
		{
			return false;
		}
		const TOptional<int32> AfterPieces = CountIpv6Pieces(SplitOnColon(After));
		return AfterPieces.IsSet() && BeforeGroups.Num() + AfterPieces.GetValue() < 8;
	}

	/** RFC 3986 Section 3.2.2: IPvFuture = "v" 1*HEXDIG "." 1*( unreserved / sub-delims / ":" ) */
	static bool IsValidIpvFuture(const FStringView Text)
	{
		if (Text.Len() < 4 || (Text[0] != TEXT('v') && Text[0] != TEXT('V')))
		{
			return false;
		}
		int32 DotIndex = INDEX_NONE;
		if (!Text.FindChar(TEXT('.'), DotIndex) || DotIndex < 2 || DotIndex + 1 == Text.Len())
		{
			return false;
		}
		return Algo::AllOf(Text.Mid(1, DotIndex - 1), IsHexDigit)
			&& Algo::AllOf(Text.RightChop(DotIndex + 1), [](const TCHAR Character) { return IsRegNameCharacter(Character) || Character == TEXT(':'); });
	}

	/** RFC 3986 Section 3.2.3: port = *DIGIT, introduced by ":" when present. */
	static bool IsValidOptionalPort(const FStringView Suffix)
	{
		return Suffix.IsEmpty() || (Suffix[0] == TEXT(':') && Algo::AllOf(Suffix.RightChop(1), IsAsciiDigit));
	}

	/**
	 * RFC 3986 Section 3.2.2 and 3.2.3: uri-host [ ":" port ], the syntax of the RFC 9110 Section 7.2 Host field value
	 * and of an http(s) authority without userinfo. bOutHasHost reports whether the host is non-empty.
	 */
	static bool IsValidHostAndOptionalPort(const FStringView Text, bool& bOutHasHost)
	{
		bOutHasHost = false;
		if (Text.StartsWith(TEXT('[')))
		{
			int32 CloseIndex = INDEX_NONE;
			if (!Text.FindChar(TEXT(']'), CloseIndex))
			{
				return false;
			}
			const FStringView Address = Text.Mid(1, CloseIndex - 1);
			const FStringView Suffix = Text.RightChop(CloseIndex + 1);
			int32 UnusedIndex = INDEX_NONE;
			if (Suffix.FindChar(TEXT(']'), UnusedIndex) || !(IsValidIpv6Address(Address) || IsValidIpvFuture(Address)) || !IsValidOptionalPort(Suffix))
			{
				return false;
			}
			bOutHasHost = true;
			return true;
		}

		int32 ColonIndex = INDEX_NONE;
		const FStringView Name = Text.FindChar(TEXT(':'), ColonIndex) ? Text.Left(ColonIndex) : Text;
		const FStringView Suffix = Text.RightChop(Name.Len());
		// IPv4address is a subset of reg-name, so one reg-name check accepts both forms.
		if (!IsValidPercentEncodedComponent(Name, IsRegNameCharacter) || !IsValidOptionalPort(Suffix))
		{
			return false;
		}
		bOutHasHost = !Name.IsEmpty();
		return true;
	}

	static bool IsValidConnectAuthority(const FStringView Target)
	{
		bool bHasHost = false;
		if (!IsValidHostAndOptionalPort(Target, bHasHost) || !bHasHost)
		{
			return false;
		}
		int32 ColonIndex = INDEX_NONE;
		if (!Target.FindLastChar(TEXT(':'), ColonIndex) || (Target.StartsWith(TEXT('[')) && Target.EndsWith(TEXT(']'))))
		{
			return false;
		}
		uint32 Port = 0;
		for (const TCHAR Digit : Target.RightChop(ColonIndex + 1))
		{
			Port = Port * 10 + (Digit - TEXT('0'));
			if (Port > 65535)
			{
				return false;
			}
		}
		return Port != 0;
	}

	/** RFC 9110 Section 7.2 and RFC 9112 Section 3.2: an empty Host is valid when the target URI has no authority. */
	static bool IsValidHostFieldValue(const FStringView Value)
	{
		if (Value.IsEmpty())
		{
			return true;
		}
		bool bHasHost = false;
		return !Value.StartsWith(TEXT(':')) && IsValidHostAndOptionalPort(Value, bHasHost);
	}

	/** RFC 3986 Section 3.1: scheme = ALPHA *( ALPHA / DIGIT / "+" / "-" / "." ) */
	static bool IsValidScheme(const FStringView Scheme)
	{
		if (Scheme.IsEmpty() || !IsAsciiAlpha(Scheme[0]))
		{
			return false;
		}
		return Algo::AllOf(Scheme, [](const TCHAR Character) { return IsAsciiAlpha(Character) || IsAsciiDigit(Character) || Character == TEXT('+') || Character == TEXT('-') || Character == TEXT('.'); });
	}

	/**
	 * Converts an RFC 9112 Section 3.2.2 absolute-form request-target into the origin-form used for routing and returns
	 * its authority, which RFC 9112 Section 3.2.2 makes take precedence over the Host field.
	 * The http and https schemes need a non-empty host
	 * (RFC 9110 Section 4.2.1) and no userinfo (RFC 9110 Section 4.2.4).
	 */
	static bool TryConvertAbsoluteFormTarget(const FString& Target, const EHttpServerRequestVerbs Verb, const bool bIsSecure, FString& OutOriginForm, FString& OutAuthority, bool& bOutMisdirected)
	{
		int32 SchemeEnd = INDEX_NONE;
		if (!Target.FindChar(TEXT(':'), SchemeEnd) || !IsValidScheme(FStringView(Target).Left(SchemeEnd)))
		{
			return false;
		}
		const FStringView Scheme = FStringView(Target).Left(SchemeEnd);
		const bool bIsHttp = Scheme.Equals(TEXT("http"), ESearchCase::IgnoreCase);
		const bool bIsHttps = Scheme.Equals(TEXT("https"), ESearchCase::IgnoreCase);
		const bool bIsHttpScheme = bIsHttp || bIsHttps;
		FStringView PathAndQuery = FStringView(Target).RightChop(SchemeEnd + 1);
		const bool bHasAuthority = PathAndQuery.StartsWith(TEXT("//"));
		if (bIsHttpScheme && !bHasAuthority)
		{
			return false;
		}

		if (bHasAuthority)
		{
			// RFC 3986 Section 3.2: the authority ends at the next "/", "?" or "#"; GetUrlDomainAndPort implements that rule.
			OutAuthority = FGenericPlatformHttp::GetUrlDomainAndPort(Target);
			FStringView HostAndPort(OutAuthority);
			int32 UserInfoEnd = INDEX_NONE;
			if (HostAndPort.FindChar(TEXT('@'), UserInfoEnd))
			{
				if (bIsHttpScheme || !IsValidPercentEncodedComponent(HostAndPort.Left(UserInfoEnd), [](const TCHAR Character) { return IsRegNameCharacter(Character) || Character == TEXT(':'); }))
				{
					return false;
				}
				HostAndPort = HostAndPort.RightChop(UserInfoEnd + 1);
			}
			bool bHasHost = false;
			if (!IsValidHostAndOptionalPort(HostAndPort, bHasHost) || (bIsHttpScheme && !bHasHost))
			{
				return false;
			}
			PathAndQuery.RightChopInline(2 + OutAuthority.Len());
		}

		bOutMisdirected = bIsSecure ? !bIsHttps : !bIsHttp;
		if (PathAndQuery.IsEmpty() && Verb == EHttpServerRequestVerbs::VERB_OPTIONS)
		{
			// RFC 9112 Section 3.2.4 and RFC 9110 Section 4.2.3: an empty OPTIONS path names the server, like asterisk-form.
			OutOriginForm = TEXT("*");
		}
		else if (PathAndQuery.StartsWith(TEXT('/')))
		{
			OutOriginForm = FString(PathAndQuery);
		}
		else
		{
			OutOriginForm = TEXT("/") + FString(PathAndQuery);
		}
		return true;
	}
}

FHttpConnectionRequestReadContext::FHttpConnectionRequestReadContext(IHttpConnectionStream& InStream)
	: Stream(InStream)
{
}

FHttpConnectionRequestReadContext::FHttpConnectionRequestReadContext(FSocket* InSocket)
	: OwnedStream(MakeUnique<FHttpSocketConnectionStream>(InSocket))
	, Stream(*OwnedStream)
{
}

void FHttpConnectionRequestReadContext::DiscardRetainedLeadingEmptyLines()
{
	while (RetainedBytes.Num() - RetainedBytesOffset >= 2 && RetainedBytes[RetainedBytesOffset] == '\r' && RetainedBytes[RetainedBytesOffset + 1] == '\n')
	{
		RetainedBytesOffset += 2;
	}
	if (RetainedBytesOffset != 0 && RetainedBytesOffset == RetainedBytes.Num())
	{
		RetainedBytes.Empty();
		RetainedBytesOffset = 0;
	}
}

void FHttpConnectionRequestReadContext::ResetContext()
{
	Request = nullptr;
	ElapsedIdleTime = 0.0f;
	SecondsWaitingForReadableSocket = 0.f;
	ErrorBuilder.Empty();
	ErrorCode = EHttpServerResponseCodes::Unknown;
	HeaderBytes.Empty();
	RequestLineStart = 0;
	RequestLineScanOffset = 0;
	RequestTargetStart = INDEX_NONE;
	RequestTargetEnd = INDEX_NONE;
	IncomingRequestBodyBytesToRead = 0;

	bParseHeaderComplete = false;
	bParseBodyComplete = false;
	bIsHeadRequest = false;

	// RetainedBytes and its cursor survive the reset, because they hold the start of the next request on this connection.
	bChunkedRequestBody = false;
	ChunkedBodyState = EChunkedBodyState::ChunkSize;
	ChunkBytesRemaining = 0;
	ChunkSizeDigits = 0;
	ChunkLineBytes = 0;
	ChunkExtensionBytes.Reset();
	TrailerSectionBytes = 0;
	bTrailerFieldNameComplete = false;
	TrailerFieldNameBytes = 0;

	InterimResponseBytes.Empty();
	InterimResponseBytesSent = 0;
}

void FHttpConnectionRequestReadContext::AbandonRequest()
{
	ResetContext();
	RetainedBytes.Empty();
	RetainedBytesOffset = 0;
}

EHttpConnectionContextState FHttpConnectionRequestReadContext::ReadStream(float DeltaTime)
{
	ElapsedIdleTime += DeltaTime;

	if (HasPartialInterimResponse())
	{
		if (!FlushInterimResponse())
		{
			return EHttpConnectionContextState::Error;
		}
		if (HasPartialInterimResponse())
		{
			return EHttpConnectionContextState::Continue;
		}
	}

	const auto FinishReadStep = [this]() -> EHttpConnectionContextState
	{
		const bool bRequestComplete = bParseHeaderComplete && bParseBodyComplete;
		if (InterimResponseBytesSent < InterimResponseBytes.Num())
		{
			if (bRequestComplete && InterimResponseBytesSent == 0)
			{
				// RFC 9110 Section 10.1.1 lets a server omit 100 (Continue) once it has the content.
				InterimResponseBytes.Empty();
			}
			else if (!FlushInterimResponse())
			{
				return EHttpConnectionContextState::Error;
			}
		}

		// A partly written 100 (Continue) response must finish before the final response starts.
		if (bRequestComplete && InterimResponseBytesSent >= InterimResponseBytes.Num() && !HasPartialInterimResponse())
		{
			check(Request);
			return EHttpConnectionContextState::Done;
		}
		return EHttpConnectionContextState::Continue;
	};

	if (bParseHeaderComplete && bParseBodyComplete)
	{
		return FinishReadStep();
	}

	// Bytes that arrived with the previous request can hold this request in part or in full.
	// The socket does not signal them again, so they are parsed before the next receive.
	if (HasRetainedRequestBytes())
	{
		ElapsedIdleTime = 0.0f;
		int32 BytesConsumed = 0;
		if (!ParseBytes(RetainedBytes.GetData() + RetainedBytesOffset, RetainedBytes.Num() - RetainedBytesOffset, BytesConsumed))
		{
			return EHttpConnectionContextState::Error;
		}
		RetainedBytesOffset += BytesConsumed;
		if (RetainedBytesOffset == RetainedBytes.Num())
		{
			RetainedBytes.Empty();
			RetainedBytesOffset = 0;
		}
		if (bParseHeaderComplete && bParseBodyComplete)
		{
			return FinishReadStep();
		}
	}

	const uint32 ByteBufferSize = 1024 * 64; // 64k - safe value to remain under SCA limit (/analyze:stacksize 81940)
	uint8 ByteBuffer[ByteBufferSize] = { 0 };
	int32 BytesRead = 0;
	if (!Stream.Recv(ByteBuffer, sizeof(ByteBuffer) - 1, BytesRead))
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_SOCKET_RECV_FAILURE);
		return EHttpConnectionContextState::Error;
	}

	if (0 == BytesRead)
	{
		return FinishReadStep();
	}
	else
	{
		UE_LOGF(LogHttpConnectionRequestReadContext, Verbose,
			"ElapsedIdleTime\t %f", ElapsedIdleTime);
		ElapsedIdleTime = 0.0f;
	}

	int32 BytesConsumed = 0;
	if (!ParseBytes(ByteBuffer, BytesRead, BytesConsumed))
	{
		return EHttpConnectionContextState::Error;
	}
	// RFC 9112 Section 9.3.2 lets a client send its next request before this response.
	// Those bytes belong to the next request, so they wait until this request is answered.
	if (BytesConsumed < BytesRead)
	{
		if (!CVarHttpServerPipeliningEnabled.GetValueOnAnyThread())
		{
			AddError(UE_HTTP_SERVER_ERROR_STR_MISMATCHED_CONTENT_LENGTH_BODY_TOO_LARGE, EHttpServerResponseCodes::BadRequest);
			return EHttpConnectionContextState::Error;
		}
		check(bParseHeaderComplete && bParseBodyComplete);
		check(!HasRetainedRequestBytes());
		RetainedBytes.Append(ByteBuffer + BytesConsumed, BytesRead - BytesConsumed);
	}

	return FinishReadStep();
}

bool FHttpConnectionRequestReadContext::ParseBytes(const uint8* ByteBuffer, int32 BufferLen, int32& OutBytesConsumed)
{
	OutBytesConsumed = 0;
	if (!bParseHeaderComplete)
	{
		int32 HeaderBytesConsumed = 0;
		if (!ParseHeader(ByteBuffer, BufferLen, HeaderBytesConsumed))
		{
			return false;
		}
		OutBytesConsumed += HeaderBytesConsumed;
		if (!bParseHeaderComplete)
		{
			return true;
		}
		QueueContinueResponse();
	}

	if (!bParseBodyComplete)
	{
		int32 BodyBytesConsumed = 0;
		if (!ParseBody(ByteBuffer + OutBytesConsumed, BufferLen - OutBytesConsumed, BodyBytesConsumed))
		{
			return false;
		}
		OutBytesConsumed += BodyBytesConsumed;
	}

	return true;
}

bool FHttpConnectionRequestReadContext::ValidateIncrementalRequestTargetLength(const int32 MaxRequestTargetBytes)
{
	// A trailing CR can still become a leading empty line on the next read.
	if (HeaderBytes.Num() == 1 && HeaderBytes[0] == '\r')
	{
		return true;
	}

	for (; RequestTargetEnd == INDEX_NONE && RequestLineScanOffset < HeaderBytes.Num(); ++RequestLineScanOffset)
	{
		const uint8 Byte = HeaderBytes[RequestLineScanOffset];
		if (Byte == '\r' || Byte == '\n')
		{
			RequestTargetEnd = RequestLineScanOffset;
		}
		else if (Byte == ' ' || (!bStrictParsing && Byte == '\t'))
		{
			if (RequestTargetStart == INDEX_NONE)
			{
				if (!bStrictParsing && RequestLineScanOffset == RequestLineStart)
				{
					++RequestLineStart;
					continue;
				}
				const FAnsiStringView Method(reinterpret_cast<const ANSICHAR*>(HeaderBytes.GetData() + RequestLineStart), RequestLineScanOffset - RequestLineStart);
				bIsHeadRequest = Method.Equals(ANSITEXTVIEW("HEAD"), bStrictParsing ? ESearchCase::CaseSensitive : ESearchCase::IgnoreCase);
				RequestTargetStart = RequestLineScanOffset + 1;
			}
			else if (!bStrictParsing && RequestLineScanOffset == RequestTargetStart)
			{
				++RequestTargetStart;
			}
			else
			{
				RequestTargetEnd = RequestLineScanOffset;
			}
		}
	}

	const int32 TargetEnd = RequestTargetEnd == INDEX_NONE ? RequestLineScanOffset : RequestTargetEnd;
	if (MaxRequestTargetBytes > 0 && RequestTargetStart != INDEX_NONE && TargetEnd - RequestTargetStart > MaxRequestTargetBytes)
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_URI_TOO_LONG, EHttpServerResponseCodes::UriTooLong);
		return false;
	}
	return true;
}

bool FHttpConnectionRequestReadContext::ValidateCommaSeparatedListFields(const FHttpServerRequest& InRequest)
{
	const TCHAR* CommaListFieldNames[] = {
		UE_HTTP_SERVER_HEADER_KEYS_CONNECTION,
		UE_HTTP_SERVER_HEADER_KEYS_TRANSFER_ENCODING,
		UE_HTTP_SERVER_HEADER_KEYS_CONTENT_LENGTH,
		UE_HTTP_SERVER_HEADER_KEYS_EXPECT,
	};
	for (const TCHAR* FieldName : CommaListFieldNames)
	{
		const TArray<FString>* FieldValues = InRequest.Headers.Find(FieldName);
		if (!FieldValues)
		{
			continue;
		}
		const bool bAllowQuotedValues = FCString::Strcmp(FieldName, UE_HTTP_SERVER_HEADER_KEYS_EXPECT) == 0;
		int32 EmptyElementCount = 0;
		for (const FString& FieldLineValue : *FieldValues)
		{
			if (!HttpRequestHeaderUtils::VisitCommaSeparatedMembers(FieldLineValue, bAllowQuotedValues,
				[&EmptyElementCount](FStringView Member)
				{
					return !HttpRequestHeaderUtils::TrimMemberWhitespace(Member).IsEmpty() || ++EmptyElementCount <= UE::HttpServer::FieldSyntax::MaxEmptyListElements;
				}))
			{
				AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_HEADER, EHttpServerResponseCodes::BadRequest);
				return false;
			}
		}
	}
	return true;
}

bool FHttpConnectionRequestReadContext::ParseHeader(const uint8* ByteBuffer, int32 BufferLen, int32& OutBytesConsumed)
{
	OutBytesConsumed = 0;

	const FHttpServerConnectionConfig ConnectionConfig = FHttpServerConfig::GetConnectionConfig();
	const int32 MaxRequestTargetBytes = ConnectionConfig.MaxRequestTargetBytes;
	const int32 MaxRequestHeaderBytes = ConnectionConfig.MaxRequestHeaderBytes;

	const int32 PreviousHeaderBytesLen = HeaderBytes.Num();
	if (PreviousHeaderBytesLen == 0)
	{
		bStrictParsing = CVarHttpServerStrictParsingEnabled.GetValueOnAnyThread();
	}
	while (OutBytesConsumed < BufferLen)
	{
		// RFC 9112 section 2.2 permits ignoring empty lines before the request line.
		if (HeaderBytes.Num() == 1 && HeaderBytes[0] == '\r' && ByteBuffer[OutBytesConsumed] == '\n')
		{
			HeaderBytes.Reset();
			++OutBytesConsumed;
			continue;
		}
		if (MaxRequestHeaderBytes > 0 && HeaderBytes.Num() >= MaxRequestHeaderBytes)
		{
			break;
		}
		HeaderBytes.Add(ByteBuffer[OutBytesConsumed++]);
		const int32 HeaderBytesLen = HeaderBytes.Num();
		if (HeaderBytesLen >= 4 && HeaderBytes[HeaderBytesLen - 4] == '\r' && HeaderBytes[HeaderBytesLen - 3] == '\n' && HeaderBytes[HeaderBytesLen - 2] == '\r' && HeaderBytes[HeaderBytesLen - 1] == '\n')
		{
			// We found the terminator
			bParseHeaderComplete = true;
			// The bytes after the terminator belong to the body or to the next request.
			break;
		}
	}

	if (!ValidateIncrementalRequestTargetLength(MaxRequestTargetBytes))
	{
		return false;
	}
	if (!bParseHeaderComplete && MaxRequestHeaderBytes > 0 && HeaderBytes.Num() >= MaxRequestHeaderBytes && !(HeaderBytes.Num() == 1 && HeaderBytes[0] == '\r'))
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_REQUEST_HEADER_FIELDS_TOO_LARGE, UE::HttpServer::Private::RequestHeaderFieldsTooLarge);
		return false;
	}

	if (bParseHeaderComplete)
	{
		// Remove the empty line, but retain the first trailing \r\n
		HeaderBytes.SetNum(HeaderBytes.Num() - 2);

		// BuildRequest parses the octets and decodes each element after extracting it.
		const FString IncomingRequestHeaderStr = HttpRequestHeaderUtils::OctetsToString(HeaderBytes.GetData(), HeaderBytes.Num());
		Request = BuildRequest(IncomingRequestHeaderStr);
		if (!Request)
		{
			// Error if we cannot build a request object
			return false;
		}

		if (!IsRequestValid(*Request))
		{
			// Error if request object is invalid
			return false;
		}

		if (!bChunkedRequestBody)
		{
			ParseContentLength(*Request.Get(), IncomingRequestBodyBytesToRead);
		}
		return true;
	}

	for (int32 CharacterIndex = FMath::Max(0, PreviousHeaderBytesLen - 1); CharacterIndex < HeaderBytes.Num(); ++CharacterIndex)
	{
		const uint8 Character = HeaderBytes[CharacterIndex];
		const bool bIsBareCarriageReturn = Character == '\r' && CharacterIndex + 1 < HeaderBytes.Num() && HeaderBytes[CharacterIndex + 1] != '\n';
		const bool bIsBareLineFeed = Character == '\n' && (CharacterIndex == 0 || HeaderBytes[CharacterIndex - 1] != '\r');
		if (bIsBareCarriageReturn || bIsBareLineFeed)
		{
			AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_HEADER, EHttpServerResponseCodes::BadRequest);
			return false;
		}
	}

	// Keep parsing.
	return true;
}

bool FHttpConnectionRequestReadContext::ParseBody(const uint8* ByteBuffer, int32 BufferLen, int32& OutBytesConsumed)
{
	OutBytesConsumed = 0;
	if (bChunkedRequestBody)
	{
		return ParseChunkedBody(ByteBuffer, BufferLen, OutBytesConsumed);
	}

	// Content-Length ends the body, so later bytes are the next request rather than an oversized body.
	const int32 BodyBytes = FMath::Min(BufferLen, IncomingRequestBodyBytesToRead);
	if (BodyBytes > 0)
	{
		Request->Body.Append(ByteBuffer, BodyBytes);
		IncomingRequestBodyBytesToRead -= BodyBytes;
	}
	OutBytesConsumed = BodyBytes;

	bParseBodyComplete = (0 == IncomingRequestBodyBytesToRead);
	return true;
}

bool FHttpConnectionRequestReadContext::ParseChunkedBody(const uint8* ByteBuffer, int32 BufferLen, int32& OutBytesConsumed)
{
	const auto FailChunkedBody = [this](EHttpServerResponseCodes InErrorCode = EHttpServerResponseCodes::BadRequest, const TCHAR* InErrorStr = UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_BODY)
	{
		AddError(InErrorStr, InErrorCode);
		return false;
	};

	int32 Index = 0;
	while (Index < BufferLen && ChunkedBodyState != EChunkedBodyState::Complete)
	{
		if (ChunkedBodyState == EChunkedBodyState::ChunkData)
		{
			const int32 DataBytes = static_cast<int32>(FMath::Min<int64>(ChunkBytesRemaining, BufferLen - Index));
			Request->Body.Append(ByteBuffer + Index, DataBytes);
			ChunkBytesRemaining -= DataBytes;
			Index += DataBytes;
			if (ChunkBytesRemaining == 0)
			{
				ChunkedBodyState = EChunkedBodyState::ChunkDataCarriageReturn;
			}
			continue;
		}

		const uint8 Character = ByteBuffer[Index++];
		switch (ChunkedBodyState)
		{
		case EChunkedBodyState::ChunkSize:
		case EChunkedBodyState::ChunkExtension:
		case EChunkedBodyState::ChunkSizeLineFeed:
			// RFC 9112 Section 7.1.1 asks servers to limit chunk extensions like other parts of a message.
			if (++ChunkLineBytes > HttpRequestChunkedUtils::MaxChunkLineBytes)
			{
				return FailChunkedBody();
			}
			break;

		case EChunkedBodyState::TrailerLineStart:
		case EChunkedBodyState::TrailerLine:
		case EChunkedBodyState::TrailerLineFeed:
		case EChunkedBodyState::FinalLineFeed:
			if (++TrailerSectionBytes > HttpRequestChunkedUtils::MaxTrailerSectionBytes)
			{
				return FailChunkedBody();
			}
			break;

		default:
			break;
		}

		switch (ChunkedBodyState)
		{
		case EChunkedBodyState::ChunkSize:
		{
			const int32 DigitValue = HttpRequestChunkedUtils::HexDigitValue(Character);
			if (DigitValue >= 0)
			{
				// Check the remaining int32 body capacity before multiplying or adding (RFC 9112 section 7.1).
				const int64 RemainingBodyCapacity = static_cast<int64>(MAX_int32) - Request->Body.Num();
				if (DigitValue > RemainingBodyCapacity || ChunkBytesRemaining > (RemainingBodyCapacity - DigitValue) / 16)
				{
					return FailChunkedBody(EHttpServerResponseCodes::RequestTooLarge, UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_SIZE);
				}
				ChunkBytesRemaining = ChunkBytesRemaining * 16 + DigitValue;
				++ChunkSizeDigits;
			}
			else if (ChunkSizeDigits == 0)
			{
				return FailChunkedBody();
			}
			else if (Character == ';' || Character == ' ' || Character == '\t')
			{
				ChunkExtensionBytes.Add(Character);
				ChunkedBodyState = EChunkedBodyState::ChunkExtension;
			}
			else if (Character == '\r')
			{
				ChunkedBodyState = EChunkedBodyState::ChunkSizeLineFeed;
			}
			else
			{
				return FailChunkedBody();
			}
			break;
		}

		case EChunkedBodyState::ChunkExtension:
			// chunk-ext = *( BWS ";" BWS chunk-ext-name [ BWS "=" BWS chunk-ext-val ] ). Unrecognized extensions are ignored.
			if (Character == '\r')
			{
				if (!HttpRequestChunkedUtils::AreChunkExtensionsValid(ChunkExtensionBytes))
				{
					return FailChunkedBody();
				}
				ChunkedBodyState = EChunkedBodyState::ChunkSizeLineFeed;
			}
			else if (HttpRequestChunkedUtils::IsControlCharacter(Character))
			{
				return FailChunkedBody();
			}
			else
			{
				ChunkExtensionBytes.Add(Character);
			}
			break;

		case EChunkedBodyState::ChunkSizeLineFeed:
			if (Character != '\n')
			{
				return FailChunkedBody();
			}
			if (ChunkBytesRemaining == 0)
			{
				// The last chunk; a trailer section and an empty line follow.
				ChunkedBodyState = EChunkedBodyState::TrailerLineStart;
			}
			else if (Request->Verb == EHttpServerRequestVerbs::VERB_GET)
			{
				// GET content is rejected the same way as a nonzero GET Content-Length; RFC 9110 Section 9.3.1 permits this.
				return FailChunkedBody();
			}
			else
			{
				ChunkedBodyState = EChunkedBodyState::ChunkData;
			}
			break;

		case EChunkedBodyState::ChunkDataCarriageReturn:
			if (Character != '\r')
			{
				return FailChunkedBody();
			}
			ChunkedBodyState = EChunkedBodyState::ChunkDataLineFeed;
			break;

		case EChunkedBodyState::ChunkDataLineFeed:
			if (Character != '\n')
			{
				return FailChunkedBody();
			}
			ChunkedBodyState = EChunkedBodyState::ChunkSize;
			ChunkBytesRemaining = 0;
			ChunkSizeDigits = 0;
			ChunkLineBytes = 0;
			ChunkExtensionBytes.Reset();
			break;

		case EChunkedBodyState::TrailerLineStart:
			if (Character == '\r')
			{
				ChunkedBodyState = EChunkedBodyState::FinalLineFeed;
				break;
			}
			if (Character == ' ' || Character == '\t')
			{
				// Obsolete line folding (RFC 9112 Section 5.2).
				return FailChunkedBody();
			}
			bTrailerFieldNameComplete = false;
			TrailerFieldNameBytes = 0;
			ChunkedBodyState = EChunkedBodyState::TrailerLine;
			// This byte starts the field name.
			[[fallthrough]];

		case EChunkedBodyState::TrailerLine:
			// RFC 9112 Section 7.1.2 lets a recipient discard trailer fields; they are checked as field lines and then discarded.
			if (Character == '\r')
			{
				if (!bTrailerFieldNameComplete)
				{
					return FailChunkedBody();
				}
				ChunkedBodyState = EChunkedBodyState::TrailerLineFeed;
			}
			else if (!bTrailerFieldNameComplete)
			{
				if (Character == ':' && TrailerFieldNameBytes > 0)
				{
					bTrailerFieldNameComplete = true;
				}
				else if (UE::HttpServer::FieldSyntax::IsTokenCharacter(Character))
				{
					++TrailerFieldNameBytes;
				}
				else
				{
					return FailChunkedBody();
				}
			}
			else if (HttpRequestChunkedUtils::IsControlCharacter(Character))
			{
				return FailChunkedBody();
			}
			break;

		case EChunkedBodyState::TrailerLineFeed:
			if (Character != '\n')
			{
				return FailChunkedBody();
			}
			ChunkedBodyState = EChunkedBodyState::TrailerLineStart;
			break;

		case EChunkedBodyState::FinalLineFeed:
			if (Character != '\n')
			{
				return FailChunkedBody();
			}
			ChunkedBodyState = EChunkedBodyState::Complete;
			break;

		default:
			checkNoEntry();
			return FailChunkedBody();
		}
	}

	OutBytesConsumed = Index;
	if (ChunkedBodyState == EChunkedBodyState::Complete)
	{
		CompleteChunkedBody();
		bParseBodyComplete = true;
	}
	return true;
}

void FHttpConnectionRequestReadContext::CompleteChunkedBody()
{
	// RFC 9112 Section 7.1.3: once decoded, the content length is known and chunked no longer applies.
	// Only chunked is accepted, so removing it removes the field, and the handler sees consistent framing metadata.
	Request->Headers.Remove(UE_HTTP_SERVER_HEADER_KEYS_TRANSFER_ENCODING);
	Request->Headers.Remove(TEXT("Trailer"));
	Request->Headers.Add(UE_HTTP_SERVER_HEADER_KEYS_CONTENT_LENGTH, { FString::FromInt(Request->Body.Num()) });
}

bool FHttpConnectionRequestReadContext::ParseTransferEncoding(const FHttpServerRequest& InRequest)
{
	bChunkedRequestBody = false;
	const TArray<FString>* TransferEncodingValues = InRequest.Headers.Find(UE_HTTP_SERVER_HEADER_KEYS_TRANSFER_ENCODING);
	if (!TransferEncodingValues)
	{
		return true;
	}

	// RFC 9112 Section 6.1: Transfer-Encoding in an HTTP/1.0 message makes its framing faulty, and the connection closes.
	if (InRequest.HttpVersion != HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1)
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_HEADER, EHttpServerResponseCodes::BadRequest);
		return false;
	}

	TArray<FString> TransferCodings;
	for (const FString& FieldLineValue : *TransferEncodingValues)
	{
		for (FString& Member : HttpRequestHeaderUtils::ParseCommaSeparatedMembers(FieldLineValue))
		{
			// A #list allows empty elements, which name no coding.
			if (!Member.IsEmpty())
			{
				TransferCodings.Add(MoveTemp(Member));
			}
		}
	}

	// RFC 9112 Section 6.3: without chunked as the final coding, a request's length cannot be determined; 400, then close.
	// Chunked takes no parameters, and RFC 9112 Section 7 says to treat any as an error.
	if (TransferCodings.IsEmpty() || !TransferCodings.Last().Equals(UE_HTTP_SERVER_HEADER_VALUES_CHUNKED, ESearchCase::IgnoreCase))
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_HEADER, EHttpServerResponseCodes::BadRequest);
		return false;
	}

	for (int32 CodingIndex = 0; CodingIndex + 1 < TransferCodings.Num(); ++CodingIndex)
	{
		// RFC 9112 Section 6.1 forbids applying chunked more than once.
		if (TransferCodings[CodingIndex].Equals(UE_HTTP_SERVER_HEADER_VALUES_CHUNKED, ESearchCase::IgnoreCase))
		{
			AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_HEADER, EHttpServerResponseCodes::BadRequest);
			return false;
		}
	}

	if (TransferCodings.Num() > 1)
	{
		// RFC 9112 Section 6.1: a transfer coding the server does not understand gets 501.
		AddError(UE_HTTP_SERVER_ERROR_STR_UNSUPPORTED_TRANSFER_CODING, EHttpServerResponseCodes::NotSupported);
		return false;
	}

	bChunkedRequestBody = true;
	return true;
}

bool FHttpConnectionRequestReadContext::IsRequestValid(const FHttpServerRequest& InRequest)
{
	if (!ValidateCommaSeparatedListFields(InRequest))
	{
		return false;
	}

	if (InRequest.Headers.Contains(UE_HTTP_SERVER_HEADER_KEYS_TRANSFER_ENCODING) && InRequest.Headers.Contains(UE_HTTP_SERVER_HEADER_KEYS_CONTENT_LENGTH))
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_HEADER, EHttpServerResponseCodes::BadRequest);
		return false;
	}

	if (!ParseTransferEncoding(InRequest))
	{
		return false;
	}

	int32 RequestContentLength = 0;
	const EContentLengthParseResult ContentLengthResult = ParseContentLength(InRequest, RequestContentLength);

	// RFC 9112 Section 6.3 makes an invalid Content-Length an unrecoverable framing error that takes a 400, whatever the verb.
	if (ContentLengthResult == EContentLengthParseResult::Invalid)
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_INVALID_CONTENT_LENGTH_HEADER, EHttpServerResponseCodes::BadRequest);
		return false;
	}

	if (InRequest.Verb == EHttpServerRequestVerbs::VERB_NONE)
	{
		// RFC 9110 section 9.1 recommends 501 for an unrecognized method. A 405 would need an Allow field (RFC 9110 section 15.5.6).
		AddError(UE_HTTP_SERVER_ERROR_STR_UNKNOWN_REQUEST_VERB, EHttpServerResponseCodes::NotSupported);
		return false;
	}

	switch (InRequest.Verb)
	{
	case EHttpServerRequestVerbs::VERB_GET:
		// Enforce content length missing or 0
		if (ContentLengthResult == EContentLengthParseResult::Valid && 0 != RequestContentLength)
		{
			AddError(UE_HTTP_SERVER_ERROR_STR_INVALID_CONTENT_LENGTH_HEADER, EHttpServerResponseCodes::BadRequest);
			return false;
		}
		break;

	case EHttpServerRequestVerbs::VERB_PUT:
	case EHttpServerRequestVerbs::VERB_POST:
		// Content length or chunked transfer coding must be set
		if (ContentLengthResult == EContentLengthParseResult::Missing && !bChunkedRequestBody)
		{
			AddError(UE_HTTP_SERVER_ERROR_STR_MISSING_CONTENT_LENGTH_HEADER, EHttpServerResponseCodes::LengthRequired);
			return false;
		}
		break;
	}

	return true;
}

FHttpConnectionRequestReadContext::EContentLengthParseResult FHttpConnectionRequestReadContext::ParseContentLength(const FHttpServerRequest& InRequest, int32& OutContentLength)
{
	const TArray<FString>* ContentLengthValues = InRequest.Headers.Find(UE_HTTP_SERVER_HEADER_KEYS_CONTENT_LENGTH);
	if (!ContentLengthValues || ContentLengthValues->IsEmpty())
	{
		return EContentLengthParseResult::Missing;
	}

	TOptional<int32> ParsedContentLength;
	for (const FString& FieldLineValue : *ContentLengthValues)
	{
		int32 MemberStart = 0;
		while (MemberStart < FieldLineValue.Len())
		{
			int32 CommaIndex = FieldLineValue.Find(TEXT(","), ESearchCase::CaseSensitive, ESearchDir::FromStart, MemberStart);
			const int32 MemberEnd = CommaIndex == INDEX_NONE ? FieldLineValue.Len() : CommaIndex;
			const FString Member = HttpRequestHeaderUtils::TrimHttpOptionalWhitespace(FieldLineValue.Mid(MemberStart, MemberEnd - MemberStart));
			if (!Member.IsEmpty())
			{
				int32 MemberContentLength = 0;
				if (!HttpRequestHeaderUtils::TryParseContentLengthValue(Member, MemberContentLength) || (ParsedContentLength.IsSet() && ParsedContentLength.GetValue() != MemberContentLength))
				{
					return EContentLengthParseResult::Invalid;
				}
				ParsedContentLength = MemberContentLength;
			}

			if (CommaIndex == INDEX_NONE)
			{
				break;
			}
			MemberStart = CommaIndex + 1;
		}
	}

	if (!ParsedContentLength.IsSet())
	{
		return EContentLengthParseResult::Invalid;
	}

	OutContentLength = ParsedContentLength.GetValue();
	return EContentLengthParseResult::Valid;
}

TSharedPtr<FHttpServerRequest> FHttpConnectionRequestReadContext::BuildRequest(const FString& RequestHeader)
{
	if (IsEngineExitRequested())
	{
		return nullptr;
	}

	// RFC 9112 Section 2.2 permits rejecting bare LF and requires rejecting or replacing bare CR; different line-ending interpretations can split a field line across a proxy.
	for (int32 CharacterIndex = 0; CharacterIndex < RequestHeader.Len(); ++CharacterIndex)
	{
		const TCHAR Character = RequestHeader[CharacterIndex];
		const bool bIsBareCarriageReturn = Character == TEXT('\r') && (CharacterIndex + 1 == RequestHeader.Len() || RequestHeader[CharacterIndex + 1] != TEXT('\n'));
		const bool bIsBareLineFeed = Character == TEXT('\n') && (CharacterIndex == 0 || RequestHeader[CharacterIndex - 1] != TEXT('\r'));
		const bool bIsInvalidControlCharacter = (Character < TEXT(' ') && Character != TEXT('\r') && Character != TEXT('\n') && Character != TEXT('\t')) || Character == TEXT('\x7f');
		if (bIsBareCarriageReturn || bIsBareLineFeed || bIsInvalidControlCharacter)
		{
			AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_HEADER, EHttpServerResponseCodes::BadRequest);
			return nullptr;
		}
	}

	TArray<FString> ParsedHeader;
	RequestHeader.ParseIntoArrayLines(ParsedHeader);

	if (0 == ParsedHeader.Num())
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_MISSING_REQUEST_HEADERS, EHttpServerResponseCodes::BadRequest);
		return nullptr;
	}

	// Split HTTP Method Line (Path/Verb/Version)
	// RFC 9112 Section 3: request-line = method SP request-target SP HTTP-version. Splitting on single SP octets keeps
	// whitespace out of the target (Section 3.2), so extra tokens and repeated separators are invalid request-lines.
	TArray<FString> HttpMethodTokens;
	const FString& HttpMethod = ParsedHeader[0];
	if (bStrictParsing)
	{
		HttpMethod.ParseIntoArray(HttpMethodTokens, TEXT(" "), false);
	}
	else
	{
		HttpMethod.ParseIntoArrayWS(HttpMethodTokens);
	}
	if (HttpMethodTokens.Num() != 3 || HttpMethodTokens.ContainsByPredicate([](const FString& Token) { return Token.IsEmpty(); }) || !Algo::AllOf(HttpMethodTokens[0], UE::HttpServer::FieldSyntax::IsTokenCharacter))
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_HEADER, EHttpServerResponseCodes::BadRequest);
		return nullptr;
	}

	const FString& RequestHttpVersion = HttpMethodTokens[2];
	if (!UE::HttpServer::FieldSyntax::HasValidHttpVersionSyntax(RequestHttpVersion))
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_HEADER, EHttpServerResponseCodes::BadRequest);
		return nullptr;
	}

	Request = MakeShared<FHttpServerRequest>();

	if (ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM))
	{
		TSharedRef<FInternetAddr> RemoteAddress = SocketSubsystem->CreateInternetAddr();
		if (Stream.GetPeerAddress(*RemoteAddress))
		{
			Request->PeerAddress = MoveTemp(RemoteAddress);
		}
	}
	Request->bIsSecure = Stream.IsSecure();

	// RFC 9110 Section 9.1 and RFC 9112 Section 3.1: the method token is case-sensitive, so "get" is not GET.
	if (!bStrictParsing)
	{
		HttpMethodTokens[0].ToUpperInline();
	}
	const FString& RequestVerb = HttpMethodTokens[0];
	if (0 == RequestVerb.Compare(TEXT("GET"),
		ESearchCase::CaseSensitive))
	{
		Request->Verb = EHttpServerRequestVerbs::VERB_GET;
	}
	else if (0 == RequestVerb.Compare(TEXT("POST"),
		ESearchCase::CaseSensitive))
	{
		Request->Verb = EHttpServerRequestVerbs::VERB_POST;
	}
	else if (0 == RequestVerb.Compare(TEXT("PUT"),
		ESearchCase::CaseSensitive))
	{
		Request->Verb = EHttpServerRequestVerbs::VERB_PUT;
	}
	else if (0 == RequestVerb.Compare(TEXT("DELETE"),
		ESearchCase::CaseSensitive))
	{
		Request->Verb = EHttpServerRequestVerbs::VERB_DELETE;
	}
	else if (0 == RequestVerb.Compare(TEXT("PATCH"),
		ESearchCase::CaseSensitive))
	{
		Request->Verb = EHttpServerRequestVerbs::VERB_PATCH;
	}
	else if (0 == RequestVerb.Compare(TEXT("OPTIONS"),
		ESearchCase::CaseSensitive))
	{
		Request->Verb = EHttpServerRequestVerbs::VERB_OPTIONS;
	}
	else if (0 == RequestVerb.Compare(TEXT("HEAD"),
		ESearchCase::CaseSensitive))
	{
		Request->Verb = EHttpServerRequestVerbs::VERB_HEAD;
	}
	else if (0 == RequestVerb.Compare(TEXT("TRACE"),
		ESearchCase::CaseSensitive))
	{
		Request->Verb = EHttpServerRequestVerbs::VERB_TRACE;
	}
	else if (0 == RequestVerb.Compare(TEXT("CONNECT"),
		ESearchCase::CaseSensitive))
	{
		Request->Verb = EHttpServerRequestVerbs::VERB_CONNECT;
	}

	// Parse/store path+query params
	FString RequestHttpPath = HttpMethodTokens[1];
	const int32 MaxRequestTargetBytes = FHttpServerConfig::GetConnectionConfig().MaxRequestTargetBytes;
	if (MaxRequestTargetBytes > 0 && RequestHttpPath.Len() > MaxRequestTargetBytes)
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_URI_TOO_LONG, EHttpServerResponseCodes::UriTooLong);
		return nullptr;
	}

	TOptional<FString> AbsoluteFormAuthority;
	bool bMisdirected = false;
	int32 FragmentIndex = INDEX_NONE;
	if (RequestHttpPath.Contains(TEXT("\t")) || RequestHttpPath.FindChar(TEXT('#'), FragmentIndex))
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_TARGET, EHttpServerResponseCodes::BadRequest);
		return nullptr;
	}
	if (Request->Verb == EHttpServerRequestVerbs::VERB_CONNECT)
	{
		if (!HttpRequestTargetUtils::IsValidConnectAuthority(RequestHttpPath))
		{
			AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_TARGET, EHttpServerResponseCodes::BadRequest);
			return nullptr;
		}
	}
	else if (!RequestHttpPath.StartsWith(TEXT("/")))
	{
		// RFC 9110 Section 7.1 reserves asterisk-form for OPTIONS; RFC 9112 Section 3.2.2 requires accepting absolute-form.
		const bool bIsAsteriskForm = RequestHttpPath == TEXT("*") && Request->Verb == EHttpServerRequestVerbs::VERB_OPTIONS;
		if (!bIsAsteriskForm)
		{
			FString OriginForm;
			FString Authority;
			if (!Algo::AllOf(RequestHttpPath, [](const TCHAR Character) { return Character > TEXT(' ') && Character < TEXT('\x7f'); }) || !HttpRequestTargetUtils::TryConvertAbsoluteFormTarget(RequestHttpPath, Request->Verb, Request->bIsSecure, OriginForm, Authority, bMisdirected))
			{
				AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_TARGET, EHttpServerResponseCodes::BadRequest);
				return nullptr;
			}
			RequestHttpPath = MoveTemp(OriginForm);
			AbsoluteFormAuthority = MoveTemp(Authority);
		}
	}

	// The first '?' starts the query, where RFC 3986 also permits literal '?'.
	int32 QueryParamsIndex = INDEX_NONE;
	const bool bHasQuery = RequestHttpPath.FindChar(TEXT('?'), QueryParamsIndex);
	const FStringView Path = FStringView(RequestHttpPath).Left(bHasQuery ? QueryParamsIndex : RequestHttpPath.Len());
	if (bStrictParsing && Path.StartsWith(TEXT("/")) && !HttpRequestTargetUtils::IsValidPercentEncodedComponent(Path, [](const TCHAR Character) { return HttpRequestTargetUtils::IsRegNameCharacter(Character) || Character == TEXT(':') || Character == TEXT('@') || Character == TEXT('/'); }))
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_TARGET, EHttpServerResponseCodes::BadRequest);
		return nullptr;
	}

	if (bHasQuery)
	{
		// Browsers leave more characters unescaped in queries than in paths (URL Standard, query percent-encode set).
		FString QueryParamsStr = RequestHttpPath.Mid(QueryParamsIndex + 1);
		if (bStrictParsing && !HttpRequestTargetUtils::IsValidPercentEncodedComponent(QueryParamsStr, [](const TCHAR Character) { return Character > TEXT(' ') && Character < TEXT('\x7f') && FCString::Strchr(TEXT("\"#<>"), Character) == nullptr; }))
		{
			AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_TARGET, EHttpServerResponseCodes::BadRequest);
			return nullptr;
		}
		RequestHttpPath.MidInline(0, QueryParamsIndex, EAllowShrinking::No);

		// Split query params
		TArray<FString> QueryParamPairs;
		QueryParamsStr.ParseIntoArray(QueryParamPairs, TEXT("&"), true);
		for (const FString& QueryParamPair : QueryParamPairs)
		{
			int32 Equalsindex = 0;
			if (QueryParamPair.FindChar(TCHAR('='), Equalsindex))
			{
				FString QueryParamKey = FGenericPlatformHttp::UrlDecode(HttpRequestHeaderUtils::DecodeElement(FStringView(QueryParamPair).Left(Equalsindex)));
				FString QueryParamValue = FGenericPlatformHttp::UrlDecode(HttpRequestHeaderUtils::DecodeElement(FStringView(QueryParamPair).Mid(Equalsindex + 1)));
				Request->QueryParams.Emplace(MoveTemp(QueryParamKey), MoveTemp(QueryParamValue));
			}
		}
	}
	RequestHttpPath = HttpRequestHeaderUtils::DecodeElement(RequestHttpPath);
	Request->RelativePath.SetPath(RequestHttpPath);
	Request->FullPath.SetPath(RequestHttpPath);

	// Parse/store http version
	if (!UE::HttpServer::FieldSyntax::TryParseHttpVersion(RequestHttpVersion, Request->HttpVersion))
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_UNSUPPORTED_HTTP_VERSION, EHttpServerResponseCodes::VersionNotSup);
		return nullptr;
	}

	// Parse/store headers
	for (int i = 1; i < ParsedHeader.Num(); ++i)
	{
		const FString& HeaderLine = ParsedHeader[i];
		int32 SplitIndex = 0;
		// A proxy can read a malformed field line differently. RFC 9112 Section 5.1 requires a 400 for whitespace before the colon, and Sections 2.2 and 5.2 permit one for the other malformed lines.
		if (!HeaderLine.FindChar(TCHAR(':'), SplitIndex) || SplitIndex == 0 || !Algo::AllOf(FStringView(HeaderLine).Left(SplitIndex), UE::HttpServer::FieldSyntax::IsTokenCharacter))
		{
			AddError(UE_HTTP_SERVER_ERROR_STR_MALFORMED_REQUEST_HEADER, EHttpServerResponseCodes::BadRequest);
			return nullptr;
		}

		const FString HeaderKey = HeaderLine.Left(SplitIndex).ToLower();
		const FString HeaderValue = HttpRequestHeaderUtils::DecodeElement(HttpRequestHeaderUtils::TrimHttpOptionalWhitespace(HeaderLine.Mid(SplitIndex + 1)));
		Request->Headers.FindOrAdd(HeaderKey).Add(HeaderValue);
	}

	// RFC 9112 Section 3.2: 400 for an HTTP/1.1 request without Host, and for any request with more than one Host field
	// line or an invalid Host value. This applies to every request-target form.
	const TArray<FString>* HostValues = Request->Headers.Find(UE_HTTP_SERVER_HEADER_KEYS_HOST);
	const bool bHostMissing = HostValues == nullptr && Request->HttpVersion == HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1;
	const bool bHostInvalid = HostValues != nullptr && (HostValues->Num() != 1 || !HttpRequestTargetUtils::IsValidHostFieldValue((*HostValues)[0]));
	if ((bStrictParsing && bHostMissing) || bHostInvalid)
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_INVALID_HOST_HEADER, EHttpServerResponseCodes::BadRequest);
		return nullptr;
	}

	// HTTP/1.0 clients can omit Host, so use the local endpoint as the default authority (RFC 9112 section 3.3).
	if (!HostValues && !AbsoluteFormAuthority.IsSet() && Request->Verb != EHttpServerRequestVerbs::VERB_CONNECT)
	{
		if (ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM))
		{
			TSharedRef<FInternetAddr> LocalAddress = SocketSubsystem->CreateInternetAddr();
			if (Stream.GetLocalAddress(*LocalAddress))
			{
				const FString Authority = LocalAddress->ToString(true);
				if (!Authority.IsEmpty() && HttpRequestTargetUtils::IsValidHostFieldValue(Authority))
				{
					HostValues = &Request->Headers.Add(UE_HTTP_SERVER_HEADER_KEYS_HOST, { Authority });
				}
			}
		}
	}
	if (bStrictParsing && !AbsoluteFormAuthority.IsSet() && Request->Verb != EHttpServerRequestVerbs::VERB_CONNECT && (!HostValues || (*HostValues)[0].IsEmpty()))
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_INVALID_HOST_HEADER, EHttpServerResponseCodes::BadRequest);
		return nullptr;
	}

	// This listener serves only the scheme of its transport (RFC 9110 section 7.4).
	if (bMisdirected)
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_MISDIRECTED_REQUEST, UE::HttpServer::Private::MisdirectedRequest);
		return nullptr;
	}

	// RFC 9112 Section 3.2.2: an origin server ignores the received Host for an absolute-form target and uses the
	// target's authority, so handlers that read Host see the same authority the request-target names.
	if (AbsoluteFormAuthority.IsSet())
	{
		Request->Headers.Add(UE_HTTP_SERVER_HEADER_KEYS_HOST, { AbsoluteFormAuthority.GetValue() });
	}

	return Request;
}

void FHttpConnectionRequestReadContext::QueueContinueResponse()
{
	check(Request);
	InterimResponseBytes.Empty();
	InterimResponseBytesSent = 0;

	// RFC 9110 Section 10.1.1: a server ignores 100-continue from HTTP/1.0, and may omit 100 (Continue) when content
	// already arrived or the framing indicates none. Otherwise it must not wait for the content before sending 100.
	// A final status that the header section alone determines was already chosen by request validation.
	const bool bContentFollows = bChunkedRequestBody || IncomingRequestBodyBytesToRead > 0;
	if (!bContentFollows || Request->HttpVersion != HttpVersion::EHttpServerHttpVersion::HTTP_VERSION_1_1)
	{
		return;
	}

	const TArray<FString>* ExpectValues = Request->Headers.Find(UE_HTTP_SERVER_HEADER_KEYS_EXPECT);
	if (!ExpectValues)
	{
		return;
	}

	bool bExpectsContinue = false;
	for (const FString& FieldLineValue : *ExpectValues)
	{
		HttpRequestHeaderUtils::VisitCommaSeparatedMembers(FieldLineValue, true,
			[&bExpectsContinue](FStringView Member)
			{
				// 100-continue defines no parameters.
				bExpectsContinue |= HttpRequestHeaderUtils::TrimMemberWhitespace(Member).Equals(TEXT("100-continue"), ESearchCase::IgnoreCase);
				return true;
			});
	}

	if (bExpectsContinue)
	{
		static const ANSICHAR ContinueResponse[] = "HTTP/1.1 100 Continue\r\n\r\n";
		InterimResponseBytes.Append(reinterpret_cast<const uint8*>(ContinueResponse), UE_ARRAY_COUNT(ContinueResponse) - 1);
	}
}

bool FHttpConnectionRequestReadContext::FlushInterimResponse()
{
	// The connection writes its final response only after this read completes, so these bytes cannot interleave with it.
	while (InterimResponseBytesSent < InterimResponseBytes.Num())
	{
		int32 BytesSent = 0;
		if (!Stream.Send(InterimResponseBytes.GetData() + InterimResponseBytesSent, InterimResponseBytes.Num() - InterimResponseBytesSent, BytesSent))
		{
			AddError(UE_HTTP_SERVER_ERROR_STR_SOCKET_SEND_FAILURE);
			return false;
		}
		if (BytesSent <= 0)
		{
			return true;
		}
		InterimResponseBytesSent += BytesSent;
	}
	if (!Stream.Flush())
	{
		AddError(UE_HTTP_SERVER_ERROR_STR_SOCKET_SEND_FAILURE);
		return false;
	}
	return true;
}
