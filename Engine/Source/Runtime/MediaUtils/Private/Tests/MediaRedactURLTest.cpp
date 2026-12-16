// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Algo/AnyOf.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "HAL/PlatformTime.h"
#include "Templates/Function.h"

// Everything MediaHelpers.cpp includes, so that none of it is first included inside the namespace below.
#include "HAL/PlatformProperties.h"
#include "IMediaControls.h"
#include "IMediaEventSink.h"
#include "IMediaModule.h"
#include "IMediaPlayerFactory.h"
#include "IMediaTracks.h"
#include "Math/UnrealMathUtility.h"
#include "MediaHelpers.h"
#include "UObject/NameTypes.h"

/**
 * Only the Shipping branch of MediaHelpers.cpp redacts, and this Development build compiles the other one. So the product
 * file itself is compiled a second time here, with UE_BUILD_SHIPPING set to 1, into a namespace of this test: unlike a copy
 * of the Shipping code, it cannot keep passing after the product code changes. The namespace is not under UE:: so that the
 * product code looks names up as it does in MediaHelpers.cpp. A new include in MediaHelpers.cpp must be added above.
 */
#pragma push_macro("UE_BUILD_SHIPPING")
#undef UE_BUILD_SHIPPING
#define UE_BUILD_SHIPPING 1
PRAGMA_DISABLE_SHADOW_VARIABLE_WARNINGS
namespace MediaRedactURLTestShippingBuild
{
	namespace MediaUtils
	{
		// The rest of MediaHelpers.cpp, compiled along, uses the types MediaHelpers.h declares.
		using namespace ::MediaUtils;
	}

#include "../MediaHelpers.cpp"
}
PRAGMA_ENABLE_SHADOW_VARIABLE_WARNINGS
#pragma pop_macro("UE_BUILD_SHIPPING")


BEGIN_DEFINE_SPEC(FMediaRedactURLContractSpec, "Media.Resolve.Contract", EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext | EAutomationTestFlags::EngineFilter)

	struct FRedactionCase
	{
		const TCHAR* Input;
		const TCHAR* Expected;
	};

	/** Expects the exact output of each case, letter case included. */
	void TestRedactions(const TCHAR* FunctionName, TFunctionRef<FString(const FString&)> RedactFunction, TConstArrayView<FRedactionCase> Cases);

	/** Fails for each fragment the redacted string still contains, in any letter case. */
	void TestNoSecretSurvives(const FString& Input, const FString& Redacted, TConstArrayView<const TCHAR*> SecretFragments);

END_DEFINE_SPEC(FMediaRedactURLContractSpec)


void FMediaRedactURLContractSpec::TestRedactions(const TCHAR* FunctionName, TFunctionRef<FString(const FString&)> RedactFunction, TConstArrayView<FRedactionCase> Cases)
{
	for (const FRedactionCase& Case : Cases)
	{
		TestEqualSensitive(*FString::Printf(TEXT("%s('%s')"), FunctionName, Case.Input), RedactFunction(Case.Input), FString(Case.Expected));
	}
}


void FMediaRedactURLContractSpec::TestNoSecretSurvives(const FString& Input, const FString& Redacted, TConstArrayView<const TCHAR*> SecretFragments)
{
	for (const TCHAR* SecretFragment : SecretFragments)
	{
		if (Redacted.Contains(SecretFragment, ESearchCase::IgnoreCase))
		{
			AddError(FString::Printf(TEXT("Secret '%s' of '%s' reaches the log: '%s'"), SecretFragment, *Input.Left(160), *Redacted.Left(160)));
		}
	}
}


void FMediaRedactURLContractSpec::Define()
{
	namespace ShippingMediaUtils = MediaRedactURLTestShippingBuild::MediaUtils;

#if !UE_BUILD_SHIPPING
	// Development and Test logs keep every value whole: they are where playback failures are diagnosed.
	Describe(TEXT("RedactNonShipping"), [this]()
	{
		It(TEXT("RedactURLReturnsUrlUnchanged"), [this]()
		{
			const TCHAR* const Urls[] =
			{
				TEXT("https://alice:hunter2@cdn.example.net:8443/vod/7f3a9c/stream1.m3u8?token=eyJhbGciOiJIUzI1NiJ9&Expires=1767225600#t=42"),
				TEXT("data:application/x-mpegURL;base64,I0VYVE0zVQ=="),
				TEXT("C:\\Users\\JaneDoe\\Videos\\Unreleased Trailer.mp4"),
				TEXT(""),
			};
			for (const TCHAR* Url : Urls)
			{
				TestEqualSensitive(*FString::Printf(TEXT("RedactURL('%s')"), Url), ::MediaUtils::RedactURL(Url), FString(Url));
			}
		});

		It(TEXT("RedactURLSubstringsReturnsTextUnchanged"), [this]()
		{
			const FString Text = TEXT("Open failed for https://alice:hunter2@cdn.example.net:8443/stream1.m3u8?token=eyJhbGciOiJIUzI1NiJ9 and \"data:text/plain,abc\", then rtmp://ingest.example.net/live/key\tretry (code 404)");
			TestEqualSensitive(TEXT("RedactURLSubstrings of a message with several URLs"), ::MediaUtils::RedactURLSubstrings(Text), Text);
		});

		It(TEXT("RedactWithDashesReturnsInputUnchanged"), [this]()
		{
			TestEqualSensitive(TEXT("Redact of a VUID"), ::MediaUtils::Redact(TEXT("{8A2C1E0F-3B4D-4E5F-8A9B-0C1D2E3F4A5B}")), FString(TEXT("{8A2C1E0F-3B4D-4E5F-8A9B-0C1D2E3F4A5B}")));
			TestEqualSensitive(TEXT("Redact of a CDN host"), ::MediaUtils::Redact(TEXT("cdn-a.example.net")), FString(TEXT("cdn-a.example.net")));
		});

		It(TEXT("RedactWithReplacementReturnsInputUnchanged"), [this]()
		{
			TestEqualSensitive(TEXT("Redact of an OS label"), ::MediaUtils::Redact(TEXT("Windows 11 Pro 23H2"), TEXT("<OS>")), FString(TEXT("Windows 11 Pro 23H2")));
			TestEqualSensitive(TEXT("Redact of an empty value"), ::MediaUtils::Redact(TEXT(""), TEXT("<ERR>")), FString());
		});
	});
#endif

	Describe(TEXT("RedactShipping"), [this]()
	{
		It(TEXT("RedactURLHidesLocalFilePath"), [this]()
		{
			const FRedactionCase Cases[] =
			{
				{ TEXT("C:\\Users\\JaneDoe\\Videos\\Unreleased Trailer.mp4"), TEXT("...") },
				{ TEXT("/Users/janedoe/Movies/unreleased-trailer.mov"), TEXT("...") },
				{ TEXT("\\\\fileserver\\janedoe\\unreleased.mp4"), TEXT("...") },
				{ TEXT("../../../MyProject/Content/Movies/Unreleased.mp4"), TEXT("...") },
			};
			TestRedactions(TEXT("Shipping RedactURL"), &ShippingMediaUtils::RedactURL, Cases);
		});

		It(TEXT("RedactURLHidesUnknownScheme"), [this]()
		{
			// Only a documented scheme gets a label: a near miss, or a known scheme inside another one, is hidden whole.
			const FRedactionCase Cases[] =
			{
				{ TEXT("x-epic-private://cdn-secret.example.net/vod/stream1.m3u8?token=eyJhbGciOiJIUzI1NiJ9"), TEXT("...") },
				{ TEXT("httpsx://cdn-secret.example.net/stream1.m3u8"), TEXT("...") },
				{ TEXT("htt://cdn-secret.example.net/stream1.m3u8"), TEXT("...") },
				{ TEXT("blob:https://cdn-secret.example.net/0b1c2d3e-4f5a"), TEXT("...") },
			};
			TestRedactions(TEXT("Shipping RedactURL"), &ShippingMediaUtils::RedactURL, Cases);
		});

		It(TEXT("RedactURLHidesWholeTextAroundUrl"), [this]()
		{
			// RedactURL is for a string that is only a URL: text around it is not kept, unlike RedactURLSubstrings.
			const FRedactionCase Cases[] =
			{
				{ TEXT("Open failed for https://cdn-secret.example.net/stream1.m3u8?token=abc after 3 tries"), TEXT("...") },
				{ TEXT("https://cdn-secret.example.net/stream1.m3u8?token=abc after 3 tries"), TEXT("https://...") },
				{ TEXT(" https://cdn-secret.example.net/stream1.m3u8"), TEXT("...") },
				{ TEXT("Manifest data:application/x-mpegURL;base64,I0VYVE0zVQ=="), TEXT("...") },
			};
			TestRedactions(TEXT("Shipping RedactURL"), &ShippingMediaUtils::RedactURL, Cases);
		});

		It(TEXT("RedactURLKeepsEmptyUrlEmpty"), [this]()
		{
			// An empty result tells the reader of the log that there was no URL; any other input is replaced.
			const FRedactionCase Cases[] =
			{
				{ TEXT(""), TEXT("") },
				{ TEXT(" "), TEXT("...") },
			};
			TestRedactions(TEXT("Shipping RedactURL"), &ShippingMediaUtils::RedactURL, Cases);
		});

		It(TEXT("RedactURLKeepsOnlyDataLabel"), [this]()
		{
			const FRedactionCase Cases[] =
			{
				{ TEXT("data:video/mp4;base64,AAAAIGZ0eXBpc29tAAACAGlzb21pc28y"), TEXT("data:...") },
				{ TEXT("DATA:text/plain;charset=utf-8,unreleased%20title"), TEXT("data:...") },
				{ TEXT("data:application/x-mpegURL,%23EXTM3U%0Ahttps://cdn-secret.example.net/seg.ts"), TEXT("data:...") },
				{ TEXT("data:"), TEXT("data:...") },
			};
			TestRedactions(TEXT("Shipping RedactURL"), &ShippingMediaUtils::RedactURL, Cases);
		});

		It(TEXT("RedactURLKeepsOnlyKnownSchemeLabel"), [this]()
		{
			const TCHAR* const KnownSchemes[] = { TEXT("https"), TEXT("http"), TEXT("file"), TEXT("rtsp"), TEXT("rtmp"), TEXT("srt"), TEXT("udp"), TEXT("ftp") };
			for (const TCHAR* Scheme : KnownSchemes)
			{
				const FString Url = FString::Printf(TEXT("%s://alice:hunter2@cdn-secret.example.net:8443/vod/stream1.m3u8?token=eyJhbGciOiJIUzI1NiJ9#t=42"), Scheme);
				TestEqualSensitive(*FString::Printf(TEXT("Shipping RedactURL('%s')"), *Url), ShippingMediaUtils::RedactURL(Url), FString::Printf(TEXT("%s://..."), Scheme));
			}

			// The label is the documented one, not the letters of the input.
			const FRedactionCase Cases[] =
			{
				{ TEXT("HTTPS://CDN-SECRET.EXAMPLE.NET/STREAM1.M3U8"), TEXT("https://...") },
				{ TEXT("RtMp://ingest-secret.example.net/live/streamkey"), TEXT("rtmp://...") },
				{ TEXT("file:///C:/Users/JaneDoe/Videos/Unreleased.mp4"), TEXT("file://...") },
			};
			TestRedactions(TEXT("Shipping RedactURL"), &ShippingMediaUtils::RedactURL, Cases);
		});

		It(TEXT("RedactURLLeaksNothingOfAdversarialInput"), [this]()
		{
			const FString Urls[] =
			{
				TEXT("https://alice:hunter2@cdn-secret.example.net:8443/vod/7f3a9c/stream1.m3u8?token=eyJhbGciOiJIUzI1NiJ9&Expires=1767225600#t=42"),
				TEXT("HTTPS://ALICE:HUNTER2@CDN-SECRET.EXAMPLE.NET/7F3A9C?SIG=ZM9VYMFY"),
				TEXT("http://[2001:db8::5ec:7e7]:8443/live/streamkey-9f8e7d"),
				TEXT("https://cdn-secret.example.net/stream1.m3u8?Policy=eyJTdGF0ZW1lbnQiOl0&Signature=Zm9vYmFy~&Key-Pair-Id=APKAEIBAERJR2EXAMPLE"),
				TEXT("https://cdn-secret.example.net/stream1.m3u8\r\n[2026.11.21-00.00.00:000][  0]LogFake: Display: token=eyJhbGciOiJIUzI1NiJ9"),
				TEXT("data:application/x-mpegURL;base64,I0VYVE0zVQpzZWNyZXQ="),
				TEXT("file:///C:/Users/JaneDoe/Videos/Unreleased.mp4"),
				TEXT("C:\\Users\\JaneDoe\\AppData\\Local\\Unreleased.mp4"),
				TEXT("://cdn-secret.example.net/stream1.m3u8?token=eyJhbGciOiJIUzI1NiJ9"),
				TEXT("x-tenant-4711://cdn-secret.example.net/stream1.m3u8"),
				TEXT("%68ttps://cdn-secret.example.net/stream1.m3u8"),
				TEXT("https://cdn-secret.example.net/stream1.m3u8 \"hunter2\" token=eyJhbGciOiJIUzI1NiJ9"),
				FString(TEXT("https://cdn-secret.example.net/")) + FString::ChrN(65536, TEXT('f')) + TEXT("?token=eyJhbGciOiJIUzI1NiJ9"),
			};
			const TCHAR* const SecretFragments[] =
			{
				TEXT("alice"), TEXT("hunter2"), TEXT("cdn-secret"), TEXT("8443"), TEXT("7f3a9c"), TEXT("stream1.m3u8"), TEXT("eyJhbGciOiJIUzI1NiJ9"),
				TEXT("1767225600"), TEXT("Zm9vYmFy"), TEXT("2001:db8"), TEXT("streamkey"), TEXT("eyJTdGF0ZW1lbnQiOl0"), TEXT("APKAEIBAERJR2EXAMPLE"),
				TEXT("LogFake"), TEXT("I0VYVE0zVQ"), TEXT("JaneDoe"), TEXT("Unreleased"), TEXT("tenant-4711"), TEXT("%68"), TEXT("ffffffff"), TEXT("token"),
			};
			const TCHAR* const FixedLabels[] =
			{
				TEXT("https://..."), TEXT("http://..."), TEXT("file://..."), TEXT("rtsp://..."), TEXT("rtmp://..."), TEXT("srt://..."), TEXT("udp://..."),
				TEXT("ftp://..."), TEXT("data:..."), TEXT("..."),
			};
			for (const FString& Url : Urls)
			{
				const FString Redacted = ShippingMediaUtils::RedactURL(Url);
				const bool bIsFixedLabel = Algo::AnyOf(FixedLabels, [&Redacted](const TCHAR* Label)
				{
					return Redacted.Equals(Label, ESearchCase::CaseSensitive);
				});
				TestTrue(FString::Printf(TEXT("Shipping RedactURL('%s') returns a fixed label, not '%s'"), *Url.Left(160), *Redacted.Left(160)), bIsFixedLabel);
				TestNoSecretSurvives(Url, Redacted, SecretFragments);
			}
		});

		It(TEXT("RedactURLSubstringsEndsUrlAtQuote"), [this]()
		{
			const FRedactionCase Cases[] =
			{
				{ TEXT("Open failed: \"https://cdn-secret.example.net/stream1.m3u8?token=abc\" (code 404)"), TEXT("Open failed: \"https://...\" (code 404)") },
				{ TEXT("{\"url\":\"https://cdn-secret.example.net/stream1.m3u8?sig=abc\",\"code\":404}"), TEXT("{\"url\":\"https://...\",\"code\":404}") },
			};
			TestRedactions(TEXT("Shipping RedactURLSubstrings"), &ShippingMediaUtils::RedactURLSubstrings, Cases);
		});

		It(TEXT("RedactURLSubstringsFindsUppercaseDataUrl"), [this]()
		{
			const FRedactionCase Cases[] =
			{
				{ TEXT("Open failed for DATA:application/x-mpegURL;base64,I0VYVE0zVQ== (code 3)"), TEXT("Open failed for DATA:... (code 3)") },
				{ TEXT("Manifest Data:text/plain,unreleased rejected"), TEXT("Manifest Data:... rejected") },
			};
			TestRedactions(TEXT("Shipping RedactURLSubstrings"), &ShippingMediaUtils::RedactURLSubstrings, Cases);
		});

		It(TEXT("RedactURLSubstringsIgnoresDataInsideWord"), [this]()
		{
			const FRedactionCase Cases[] =
			{
				{ TEXT("Missing metadata: duration"), TEXT("Missing metadata: duration") },
				{ TEXT("Invalid userdata:payload"), TEXT("Invalid userdata:payload") },
				{ TEXT("Header x-data: 5, field stream.data:7, tag id3data:2"), TEXT("Header x-data: 5, field stream.data:7, tag id3data:2") },
				{ TEXT("metadata: data:text/plain,abc"), TEXT("metadata: data:...") },
			};
			TestRedactions(TEXT("Shipping RedactURLSubstrings"), &ShippingMediaUtils::RedactURLSubstrings, Cases);
		});

		It(TEXT("RedactURLSubstringsKeepsMessageAroundEachUrl"), [this]()
		{
			const FRedactionCase Cases[] =
			{
				{
					TEXT("https://cdn-a.example.net/stream1.m3u8?token=one failed, fallback data:application/x-mpegURL;base64,I0VYVE0zVQ== failed, then rtmp://ingest.example.net/live/key=two failed after 3 tries"),
					TEXT("https://... failed, fallback data:... failed, then rtmp://... failed after 3 tries")
				},
			};
			TestRedactions(TEXT("Shipping RedactURLSubstrings"), &ShippingMediaUtils::RedactURLSubstrings, Cases);
		});

		It(TEXT("RedactURLSubstringsKeepsTextWithoutUrl"), [this]()
		{
			const FRedactionCase Cases[] =
			{
				{ TEXT("Media open failed: no player for this source (Code=-3, Type: Error, Ratio 16:9, Path a/b)"), TEXT("Media open failed: no player for this source (Code=-3, Type: Error, Ratio 16:9, Path a/b)") },
				{ TEXT("No data received; data rate 0 kbps: check the CDN"), TEXT("No data received; data rate 0 kbps: check the CDN") },
				{ TEXT("Truncated separator at the end:/"), TEXT("Truncated separator at the end:/") },
				{ TEXT(""), TEXT("") },
			};
			TestRedactions(TEXT("Shipping RedactURLSubstrings"), &ShippingMediaUtils::RedactURLSubstrings, Cases);
		});

		It(TEXT("RedactURLSubstringsLeaksNothingOfAdversarialUrls"), [this]()
		{
			// Valid URLs, so a space or a quote in them is percent-encoded: the host, path, query, user information and fragment must be hidden.
			const FString Texts[] =
			{
				TEXT("Open failed for https://alice:hunter2@cdn-secret.example.net:8443/vod/7f3a9c/stream1%20copy%22.m3u8?token=eyJhbGciOiJIUzI1NiJ9#t=42 (code 404)"),
				TEXT("Segments https://cdn-secret.example.net/seg1.ts?sig=Zm9vYmFy and HTTPS://CDN-SECRET.EXAMPLE.NET/SEG2.TS?SIG=APKAEIBAERJR2EXAMPLE failed"),
				TEXT("Redirect https://cdn-secret.example.net/r?to=https://origin-secret.example.net/stream1.m3u8&token=eyJhbGciOiJIUzI1NiJ9 refused"),
				TEXT("Back to back https://cdn-secret.example.net/a?token=eyJhbGciOiJIUzI1NiJ9;https://origin-secret.example.net/b?token=eyJhbGciOiJIUzI1NiJ9 end"),
				TEXT("IPv6 http://[2001:db8::5ec:7e7]:8443/live/streamkey-9f8e7d dropped"),
				TEXT("Manifest data:application/x-mpegURL;base64,I0VYVE0zVQpzZWNyZXQ= rejected"),
				TEXT("Json {\"url\":\"https://cdn-secret.example.net/stream1.m3u8?Policy=eyJTdGF0ZW1lbnQiOl0&Signature=Zm9vYmFy~&Key-Pair-Id=APKAEIBAERJR2EXAMPLE\"}"),
				TEXT("Local file:///C:/Users/JaneDoe/Videos/My\tUnreleased.mp4 missing"),
				TEXT("No scheme ://cdn-secret.example.net/stream1.m3u8?token=eyJhbGciOiJIUzI1NiJ9 end"),
				TEXT("src=DaTa:text/plain,unreleased-title-77 end"),
				TEXT("(https://cdn-secret.example.net/paren?token=eyJhbGciOiJIUzI1NiJ9)"),
				TEXT("'https://cdn-secret.example.net/quoted?token=eyJhbGciOiJIUzI1NiJ9'"),
				TEXT("Custom x-tenant://cdn-secret.example.net/stream1.m3u8?key=APKAEIBAERJR2EXAMPLE end"),
				TEXT("Line https://cdn-secret.example.net/stream1.m3u8?token=eyJhbGciOiJIUzI1NiJ9\r\nnext"),
				FString(TEXT("Long https://cdn-secret.example.net/")) + FString::ChrN(65536, TEXT('f')) + TEXT("?token=eyJhbGciOiJIUzI1NiJ9 end"),
			};
			const TCHAR* const SecretFragments[] =
			{
				TEXT("alice"), TEXT("hunter2"), TEXT("cdn-secret"), TEXT("origin-secret"), TEXT("8443"), TEXT("7f3a9c"), TEXT("stream1"), TEXT("copy"),
				TEXT("eyJhbGciOiJIUzI1NiJ9"), TEXT("Zm9vYmFy"), TEXT("APKAEIBAERJR2EXAMPLE"), TEXT("token"), TEXT("sig="), TEXT("seg1"), TEXT("seg2"),
				TEXT("2001:db8"), TEXT("streamkey"), TEXT("I0VYVE0zVQ"), TEXT("eyJTdGF0ZW1lbnQiOl0"), TEXT("Signature"), TEXT("Policy"), TEXT("JaneDoe"),
				TEXT("Unreleased"), TEXT("paren"), TEXT("quoted"), TEXT("ffffffff"), TEXT("#t=42"),
			};
			for (const FString& Text : Texts)
			{
				TestNoSecretSurvives(Text, ShippingMediaUtils::RedactURLSubstrings(Text), SecretFragments);
			}
		});

		It(TEXT("RedactURLSubstringsRedactsUrlEndingText"), [this]()
		{
			const FRedactionCase Cases[] =
			{
				{ TEXT("Request failed: https://cdn-secret.example.net/stream1.m3u8?token=abc"), TEXT("Request failed: https://...") },
				{ TEXT("https://cdn-secret.example.net/stream1.m3u8"), TEXT("https://...") },
				{ TEXT("Bad URL http://"), TEXT("Bad URL http://...") },
				{ TEXT("Bad payload data:"), TEXT("Bad payload data:...") },
			};
			TestRedactions(TEXT("Shipping RedactURLSubstrings"), &ShippingMediaUtils::RedactURLSubstrings, Cases);
		});

		It(TEXT("RedactURLSubstringsTabDoesNotEndUrl"), [this]()
		{
			// A local file path can contain a tab: ending the URL there would log the rest of the path.
			const FRedactionCase Cases[] =
			{
				{ TEXT("Open failed: file:///C:/Users/JaneDoe/Videos/Unreleased\tCut.mp4 (code 2)"), TEXT("Open failed: file://... (code 2)") },
				{ TEXT("Open failed: https://cdn-secret.example.net/a\tb.m3u8?token=abc (code 404)"), TEXT("Open failed: https://... (code 404)") },
			};
			TestRedactions(TEXT("Shipping RedactURLSubstrings"), &ShippingMediaUtils::RedactURLSubstrings, Cases);
		});

		It(TEXT("RedactWithDashesKeepsOnlyLength"), [this]()
		{
			const TCHAR* const Inputs[] =
			{
				TEXT("{8A2C1E0F-3B4D-4E5F-8A9B-0C1D2E3F4A5B}"),
				TEXT("cdn-secret.example.net"),
				TEXT(""),
			};
			for (const TCHAR* Input : Inputs)
			{
				TestEqualSensitive(*FString::Printf(TEXT("Shipping Redact('%s')"), Input), ShippingMediaUtils::Redact(Input), FString::ChrN(FCString::Strlen(Input), TEXT('-')));
			}
		});

		It(TEXT("RedactWithReplacementReturnsOnlyReplacement"), [this]()
		{
			TestEqualSensitive(TEXT("Shipping Redact of an OS label"), ShippingMediaUtils::Redact(TEXT("Windows 11 Pro 23H2"), TEXT("<OS>")), FString(TEXT("<OS>")));
			TestEqualSensitive(TEXT("Shipping Redact of a value that already contains the replacement"), ShippingMediaUtils::Redact(TEXT("iPhone15,2 <DEV>"), TEXT("<DEV>")), FString(TEXT("<DEV>")));
			TestEqualSensitive(TEXT("Shipping Redact of an empty value"), ShippingMediaUtils::Redact(TEXT(""), TEXT("<ERR>")), FString(TEXT("<ERR>")));
			TestEqualSensitive(TEXT("Shipping Redact with an empty replacement"), ShippingMediaUtils::Redact(TEXT("Http 403 for https://cdn-secret.example.net/stream1.m3u8?token=abc"), TEXT("")), FString());
		});

		Describe(TEXT("Stress"), [this]()
		{
			It(TEXT("RedactURLSubstringsManyUrls"), [this]()
			{
				// A player message can list every segment of a playlist. The time limit is large, so that only a cost that grows much faster than the text length fails.
				constexpr int32 NumSegments = 20000;
				FString Text;
				FString Expected;
				for (int32 Segment = 0; Segment < NumSegments; ++Segment)
				{
					Text.Appendf(TEXT("Segment %d failed: https://cdn-secret.example.net/vod/seg%d.ts?token=%d, key \"data:application/octet-stream;base64,QUJD%d\" from rtmp://ingest-secret.example.net/live/key%d "),
						Segment, Segment, Segment * 7919, Segment, Segment);
					Expected.Appendf(TEXT("Segment %d failed: https://... key \"data:...\" from rtmp://... "), Segment);
				}

				const double StartSeconds = FPlatformTime::Seconds();
				const FString Redacted = ShippingMediaUtils::RedactURLSubstrings(Text);
				const double ElapsedSeconds = FPlatformTime::Seconds() - StartSeconds;

				TestTrue(FString::Printf(TEXT("Redacting %d URLs in %d characters takes less than 30 s (took %.3f s)"), 3 * NumSegments, Text.Len(), ElapsedSeconds), ElapsedSeconds < 30.0);
				if (!Redacted.Equals(Expected, ESearchCase::CaseSensitive))
				{
					const int32 CommonLen = FMath::Min(Redacted.Len(), Expected.Len());
					int32 DiffIndex = 0;
					while (DiffIndex < CommonLen && Redacted[DiffIndex] == Expected[DiffIndex])
					{
						++DiffIndex;
					}
					AddError(FString::Printf(TEXT("Each of the %d URLs keeps only its scheme and the text around it: first difference at character %d, expected '%s', got '%s'"),
						3 * NumSegments, DiffIndex, *Expected.Mid(DiffIndex, 80), *Redacted.Mid(DiffIndex, 80)));
				}
			});
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
