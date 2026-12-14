// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SslServer.h"

#include "SslServerChannel.h"
#include "Containers/StringConv.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"

#if WITH_SSL

#define UI UI_ST
#include "SslIncludes.h"
#undef UI

namespace UE::Ssl::Private
{
	struct FSslCtxDeleter
	{
		void operator()(SSL_CTX* Context) const
		{
			SSL_CTX_free(Context);
		}
	};

	struct FBioDeleter
	{
		void operator()(BIO* Bio) const
		{
			BIO_free(Bio);
		}
	};

	struct FX509Deleter
	{
		void operator()(X509* Certificate) const
		{
			X509_free(Certificate);
		}
	};

	struct FEvpPkeyDeleter
	{
		void operator()(EVP_PKEY* Key) const
		{
			EVP_PKEY_free(Key);
		}
	};

	using FSslCtxPtr = TUniquePtr<SSL_CTX, FSslCtxDeleter>;
	using FBioPtr = TUniquePtr<BIO, FBioDeleter>;
	using FX509Ptr = TUniquePtr<X509, FX509Deleter>;
	using FEvpPkeyPtr = TUniquePtr<EVP_PKEY, FEvpPkeyDeleter>;

	/** Returns the OpenSSL error queue of the calling thread as one string, and clears it. */
	static FString ConsumeErrorQueue()
	{
		FString Errors;
		while (const unsigned long Error = ERR_get_error())
		{
			char Buffer[256];
			ERR_error_string_n(Error, Buffer, sizeof(Buffer));
			if (!Errors.IsEmpty())
			{
				Errors += TEXT("; ");
			}
			Errors += ANSI_TO_TCHAR(Buffer);
		}
		return Errors.IsEmpty() ? FString(TEXT("no OpenSSL error reported")) : Errors;
	}

	static int ToOpenSslVersion(ESslServerProtocol Protocol)
	{
		switch (Protocol)
		{
		case ESslServerProtocol::TLSv1:
			return TLS1_VERSION;
		case ESslServerProtocol::TLSv1_1:
			return TLS1_1_VERSION;
		case ESslServerProtocol::TLSv1_2:
			return TLS1_2_VERSION;
		default:
			return TLS1_3_VERSION;
		}
	}

	/** Without a callback OpenSSL asks for the passphrase of an encrypted key on the terminal, which blocks a server forever. */
	static int RefusePassphrasePrompt(char* Buffer, int Size, int ReadWriteFlag, void* UserData)
	{
		return -1;
	}

	/**
	 * RFC 7301 section 3.2: the server picks its most preferred protocol the client also offers, and fails the
	 * handshake with no_application_protocol when there is none.
	 */
	static int SelectAlpnProtocol(SSL* Ssl, const unsigned char** OutProtocol, unsigned char* OutProtocolLength, const unsigned char* ClientProtocols, unsigned int ClientProtocolsLength, void* UserData)
	{
		const TArray<uint8>& ServerProtocols = *static_cast<const TArray<uint8>*>(UserData);
		unsigned char* Selected = nullptr;
		if (SSL_select_next_proto(&Selected, OutProtocolLength, ServerProtocols.GetData(), static_cast<unsigned int>(ServerProtocols.Num()), ClientProtocols, ClientProtocolsLength) != OPENSSL_NPN_NEGOTIATED)
		{
			return SSL_TLSEXT_ERR_ALERT_FATAL;
		}
		*OutProtocol = Selected;
		return SSL_TLSEXT_ERR_OK;
	}

	class FOpenSslServerContext final : public ISslServerContext, public TSharedFromThis<FOpenSslServerContext>
	{
	public:
		bool Init(const FSslServerContextOptions& Options, TConstArrayView<uint8> CertificateChainPem, TConstArrayView<uint8> PrivateKeyPem, FString& OutError);

		virtual TUniquePtr<ISslServerChannel> CreateChannel() const override;
		virtual bool ConfigureNativeServerContext(void* NativeContext, FString& OutError) const override;

	private:
		/** The settings every TLS context of this server shares, whoever drives its sessions. */
		static bool ApplyProtocolSettings(SSL_CTX* Ctx, const FSslServerContextOptions& Options, FString& OutError);

		bool EncodeAlpnProtocols(const TArray<FString>& Protocols, FString& OutError);
		bool LoadCertificateChain(TConstArrayView<uint8> CertificateChainPem, FString& OutError);
		bool LoadPrivateKey(TConstArrayView<uint8> PrivateKeyPem, FString& OutError);
		bool HasUsableCipherSuite() const;

		FSslCtxPtr Context;

		FSslServerContextOptions ContextOptions;

		/** The accepted application protocols in the ALPN wire format. The select callback of Context points at it. */
		TArray<uint8> AlpnWireProtocols;
	};

	class FOpenSslServerChannel final : public ISslServerChannel
	{
	public:
		FOpenSslServerChannel(const TSharedRef<const FOpenSslServerContext>& InContext, SSL* InSsl, BIO* InNetworkIn, BIO* InNetworkOut)
			: Context(InContext)
			, Ssl(InSsl)
			, NetworkIn(InNetworkIn)
			, NetworkOut(InNetworkOut)
		{
		}

		virtual ~FOpenSslServerChannel() override
		{
			// Also frees NetworkIn and NetworkOut, which SSL_set_bio handed over to Ssl.
			SSL_free(Ssl);
		}

		FOpenSslServerChannel(const FOpenSslServerChannel&) = delete;
		FOpenSslServerChannel& operator=(const FOpenSslServerChannel&) = delete;

		virtual void ReceiveCiphertext(TConstArrayView<uint8> Ciphertext) override
		{
			if (bFailed || Ciphertext.IsEmpty())
			{
				return;
			}

			ERR_clear_error();
			if (BIO_write(NetworkIn, Ciphertext.GetData(), Ciphertext.Num()) != Ciphertext.Num())
			{
				Fail(FString::Printf(TEXT("failed to buffer received data: %s"), *ConsumeErrorQueue()));
			}
		}

		virtual int32 GetBufferedInboundSize() const override
		{
			return static_cast<int32>(BIO_ctrl_pending(NetworkIn));
		}

		virtual TConstArrayView<uint8> GetOutboundCiphertext() const override
		{
			char* Data = nullptr;
			const long Size = BIO_get_mem_data(NetworkOut, &Data);
			if (Data == nullptr || Size <= 0)
			{
				return TConstArrayView<uint8>();
			}
			return MakeConstArrayView(reinterpret_cast<const uint8*>(Data), static_cast<int32>(Size));
		}

		virtual void ConsumeOutboundCiphertext(int32 Count) override
		{
			// A memory BIO only advances its read position by reading.
			uint8 Discarded[4 * 1024];
			while (Count > 0)
			{
				const int BytesRead = BIO_read(NetworkOut, Discarded, FMath::Min(Count, static_cast<int32>(sizeof(Discarded))));
				if (!ensure(BytesRead > 0))
				{
					return;
				}
				Count -= BytesRead;
			}
		}

		virtual ESslChannelResult Handshake() override
		{
			if (bFailed)
			{
				return ESslChannelResult::Error;
			}
			if (IsHandshakeComplete())
			{
				return ESslChannelResult::Ok;
			}

			ERR_clear_error();
			return TranslateResult(SSL_accept(Ssl), TEXT("handshake"));
		}

		virtual bool IsHandshakeComplete() const override
		{
			return SSL_is_init_finished(Ssl) == 1;
		}

		virtual ESslChannelResult Poll() override
		{
			if (bFailed)
			{
				return ESslChannelResult::Error;
			}

			uint8 PeekedByte = 0;
			ERR_clear_error();
			return TranslateResult(SSL_peek(Ssl, &PeekedByte, 1), TEXT("read"));
		}

		virtual ESslChannelResult ReadPlaintext(TArrayView<uint8> Buffer, int32& OutBytesRead) override
		{
			OutBytesRead = 0;
			if (bFailed)
			{
				return ESslChannelResult::Error;
			}
			if (Buffer.IsEmpty())
			{
				return ESslChannelResult::Ok;
			}

			ERR_clear_error();
			const int Result = SSL_read(Ssl, Buffer.GetData(), Buffer.Num());
			if (Result > 0)
			{
				OutBytesRead = Result;
				return ESslChannelResult::Ok;
			}
			return TranslateResult(Result, TEXT("read"));
		}

		virtual ESslChannelResult WritePlaintext(TConstArrayView<uint8> Plaintext, int32& OutBytesWritten) override
		{
			OutBytesWritten = 0;
			const ESslChannelResult HandshakeResult = Handshake();
			if (HandshakeResult != ESslChannelResult::Ok || Plaintext.IsEmpty())
			{
				return HandshakeResult;
			}

			ERR_clear_error();
			const int Result = SSL_write(Ssl, Plaintext.GetData(), Plaintext.Num());
			if (Result > 0)
			{
				OutBytesWritten = Result;
				return ESslChannelResult::Ok;
			}

			const ESslChannelResult WriteResult = TranslateResult(Result, TEXT("write"));
			// Only a read reports the close_notify of the peer. For a write it means the session cannot continue.
			return WriteResult == ESslChannelResult::Closed ? ESslChannelResult::Error : WriteResult;
		}

		virtual void Shutdown() override
		{
			// OpenSSL forbids SSL_shutdown during the handshake and after a fatal error.
			if (bFailed || bShutdownSent || !IsHandshakeComplete())
			{
				return;
			}

			bShutdownSent = true;
			ERR_clear_error();
			SSL_shutdown(Ssl);
			ERR_clear_error();
		}

		virtual const FString& GetErrorString() const override
		{
			return ErrorString;
		}

		virtual FString GetProtocolName() const override
		{
			return FString(ANSI_TO_TCHAR(SSL_get_version(Ssl)));
		}

		virtual FString GetCipherName() const override
		{
			return FString(ANSI_TO_TCHAR(SSL_get_cipher_name(Ssl)));
		}

		virtual FString GetAlpnProtocol() const override
		{
			const unsigned char* Protocol = nullptr;
			unsigned int ProtocolLength = 0;
			SSL_get0_alpn_selected(Ssl, &Protocol, &ProtocolLength);
			if (Protocol == nullptr || ProtocolLength == 0)
			{
				return FString();
			}
			return FString::ConstructFromPtrSize(reinterpret_cast<const ANSICHAR*>(Protocol), static_cast<int32>(ProtocolLength));
		}

	private:
		ESslChannelResult TranslateResult(int Result, const TCHAR* Operation)
		{
			if (Result > 0)
			{
				return ESslChannelResult::Ok;
			}

			const int Error = SSL_get_error(Ssl, Result);
			switch (Error)
			{
			case SSL_ERROR_WANT_READ:
			case SSL_ERROR_WANT_WRITE:
				return ESslChannelResult::WouldBlock;

			case SSL_ERROR_ZERO_RETURN:
				return ESslChannelResult::Closed;

			default:
				Fail(FString::Printf(TEXT("TLS %s failed (SSL error %d): %s"), Operation, Error, *ConsumeErrorQueue()));
				return ESslChannelResult::Error;
			}
		}

		void Fail(FString&& Reason)
		{
			if (!bFailed)
			{
				bFailed = true;
				ErrorString = MoveTemp(Reason);
			}
		}

		/** Keeps the settings Ssl points at alive, which the reference Ssl holds on the SSL_CTX alone does not. */
		TSharedRef<const FOpenSslServerContext> Context;

		SSL* Ssl;
		/** Ciphertext from the peer, read by OpenSSL. Owned by Ssl. */
		BIO* NetworkIn;
		/** Ciphertext produced by OpenSSL for the peer. Owned by Ssl. */
		BIO* NetworkOut;

		FString ErrorString;
		bool bFailed = false;
		bool bShutdownSent = false;
	};

	bool FOpenSslServerContext::Init(const FSslServerContextOptions& Options, TConstArrayView<uint8> CertificateChainPem, TConstArrayView<uint8> PrivateKeyPem, FString& OutError)
	{
		if (Options.MinimumProtocol > Options.MaximumProtocol)
		{
			OutError = TEXT("the minimum protocol version is above the maximum protocol version");
			return false;
		}
		if (!EncodeAlpnProtocols(Options.AlpnProtocols, OutError))
		{
			return false;
		}

		ERR_clear_error();
		Context.Reset(SSL_CTX_new(TLS_server_method()));
		if (!Context.IsValid())
		{
			OutError = FString::Printf(TEXT("failed to create the TLS context: %s"), *ConsumeErrorQueue());
			return false;
		}
		SSL_CTX* const Ctx = Context.Get();
		ContextOptions = Options;

		// NO_AUTO_CHAIN: only the configured chain is sent, never one OpenSSL builds by itself.
		// The write modes let a caller retry WritePlaintext from a buffer that moved since the last attempt.
		// RELEASE_BUFFERS: an idle keep-alive session does not hold its record buffers.
		SSL_CTX_set_mode(Ctx, SSL_MODE_NO_AUTO_CHAIN | SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER | SSL_MODE_RELEASE_BUFFERS);
		SSL_CTX_set_verify(Ctx, SSL_VERIFY_NONE, nullptr);

		if (!ApplyProtocolSettings(Ctx, Options, OutError))
		{
			return false;
		}

		if (!LoadCertificateChain(CertificateChainPem, OutError) || !LoadPrivateKey(PrivateKeyPem, OutError))
		{
			return false;
		}

		if (!AlpnWireProtocols.IsEmpty())
		{
			SSL_CTX_set_alpn_select_cb(Ctx, &SelectAlpnProtocol, &AlpnWireProtocols);
		}

		// A library built without some protocol versions accepts the version range above but has no cipher suite
		// left to negotiate with, and would fail every handshake.
		if (!HasUsableCipherSuite())
		{
			OutError = TEXT("no cipher suite is available for the configured protocol versions");
			return false;
		}
		return true;
	}

	bool FOpenSslServerContext::ApplyProtocolSettings(SSL_CTX* Ctx, const FSslServerContextOptions& Options, FString& OutError)
	{
		// RFC 9325 sections 3.5 and 3.6: no renegotiation, no compression.
		SSL_CTX_set_options(Ctx, SSL_OP_NO_COMPRESSION | SSL_OP_NO_RENEGOTIATION | SSL_OP_CIPHER_SERVER_PREFERENCE);

		if (Options.bAllowSessionResumption)
		{
			static const unsigned char SessionIdContext[] = "UE.SslServer";
			SSL_CTX_set_session_id_context(Ctx, SessionIdContext, sizeof(SessionIdContext) - 1);
		}
		else
		{
			SSL_CTX_set_options(Ctx, SSL_OP_NO_TICKET);
			SSL_CTX_set_session_cache_mode(Ctx, SSL_SESS_CACHE_OFF);
			SSL_CTX_set_num_tickets(Ctx, 0);
		}

		if (Options.MinimumProtocol < ESslServerProtocol::TLSv1_2)
		{
			// OpenSSL 3 refuses TLS 1.0 and 1.1 at security level 1 and above.
			SSL_CTX_set_security_level(Ctx, 0);
			if (SSL_CTX_set_cipher_list(Ctx, "DEFAULT:@SECLEVEL=0") != 1)
			{
				OutError = FString::Printf(TEXT("legacy cipher suites are not available: %s"), *ConsumeErrorQueue());
				return false;
			}
		}
		// RFC 9325 section 4: for TLS 1.2 only forward-secret key exchange with AEAD encryption. Every TLS 1.3 suite qualifies.
		else if (SSL_CTX_set_cipher_list(Ctx, "ECDHE+AESGCM:ECDHE+CHACHA20") != 1)
		{
			OutError = FString::Printf(TEXT("the recommended cipher suites are not available: %s"), *ConsumeErrorQueue());
			return false;
		}

		if (SSL_CTX_set_min_proto_version(Ctx, ToOpenSslVersion(Options.MinimumProtocol)) != 1
			|| SSL_CTX_set_max_proto_version(Ctx, ToOpenSslVersion(Options.MaximumProtocol)) != 1)
		{
			OutError = FString::Printf(TEXT("the protocol versions are not available: %s"), *ConsumeErrorQueue());
			return false;
		}
		return true;
	}

	bool FOpenSslServerContext::ConfigureNativeServerContext(void* NativeContext, FString& OutError) const
	{
		SSL_CTX* const Target = static_cast<SSL_CTX*>(NativeContext);
		if (Target == nullptr)
		{
			OutError = TEXT("there is no TLS context to configure");
			return false;
		}

		ERR_clear_error();
		if (!ApplyProtocolSettings(Target, ContextOptions, OutError))
		{
			return false;
		}
		// The write modes are left to the library, which does its own writes.
		SSL_CTX_set_mode(Target, SSL_MODE_NO_AUTO_CHAIN);

		// The certificates and the key are reference counted, so Target shares them with Context.
		X509* const ServerCertificate = SSL_CTX_get0_certificate(Context.Get());
		EVP_PKEY* const PrivateKey = SSL_CTX_get0_privatekey(Context.Get());
		if (ServerCertificate == nullptr || PrivateKey == nullptr
			|| SSL_CTX_use_certificate(Target, ServerCertificate) != 1
			|| SSL_CTX_use_PrivateKey(Target, PrivateKey) != 1
			|| SSL_CTX_check_private_key(Target) != 1)
		{
			OutError = FString::Printf(TEXT("failed to set the server certificate and private key: %s"), *ConsumeErrorQueue());
			return false;
		}

		STACK_OF(X509)* ChainCertificates = nullptr;
		if (SSL_CTX_get0_chain_certs(Context.Get(), &ChainCertificates) != 1)
		{
			OutError = FString::Printf(TEXT("failed to read the certificate chain: %s"), *ConsumeErrorQueue());
			return false;
		}
		SSL_CTX_clear_chain_certs(Target);
		for (int ChainIndex = 0; ChainIndex < sk_X509_num(ChainCertificates); ++ChainIndex)
		{
			if (SSL_CTX_add1_chain_cert(Target, sk_X509_value(ChainCertificates, ChainIndex)) != 1)
			{
				OutError = FString::Printf(TEXT("failed to add a certificate to the chain: %s"), *ConsumeErrorQueue());
				return false;
			}
		}
		return true;
	}

	bool FOpenSslServerContext::EncodeAlpnProtocols(const TArray<FString>& Protocols, FString& OutError)
	{
		for (const FString& Protocol : Protocols)
		{
			const FTCHARToUTF8 ProtocolUtf8(*Protocol);
			if (ProtocolUtf8.Length() < 1 || ProtocolUtf8.Length() > 255)
			{
				OutError = FString::Printf(TEXT("ALPN protocol name '%s' must be 1 to 255 bytes long"), *Protocol);
				return false;
			}
			AlpnWireProtocols.Add(static_cast<uint8>(ProtocolUtf8.Length()));
			AlpnWireProtocols.Append(reinterpret_cast<const uint8*>(ProtocolUtf8.Get()), ProtocolUtf8.Length());
		}
		return true;
	}

	bool FOpenSslServerContext::LoadCertificateChain(TConstArrayView<uint8> CertificateChainPem, FString& OutError)
	{
		ERR_clear_error();
		const FBioPtr Bio(BIO_new_mem_buf(CertificateChainPem.GetData(), CertificateChainPem.Num()));
		const FX509Ptr ServerCertificate(Bio.IsValid() ? PEM_read_bio_X509_AUX(Bio.Get(), nullptr, &RefusePassphrasePrompt, nullptr) : nullptr);
		if (!ServerCertificate.IsValid() || SSL_CTX_use_certificate(Context.Get(), ServerCertificate.Get()) != 1)
		{
			OutError = FString::Printf(TEXT("failed to load the server certificate: %s"), *ConsumeErrorQueue());
			return false;
		}

		while (true)
		{
			const FX509Ptr ChainCertificate(PEM_read_bio_X509(Bio.Get(), nullptr, &RefusePassphrasePrompt, nullptr));
			if (!ChainCertificate.IsValid())
			{
				break;
			}
			if (SSL_CTX_add1_chain_cert(Context.Get(), ChainCertificate.Get()) != 1)
			{
				OutError = FString::Printf(TEXT("failed to add a certificate to the chain: %s"), *ConsumeErrorQueue());
				return false;
			}
		}

		// Running out of PEM blocks is how the chain ends. Anything else is a block that could not be parsed.
		const unsigned long LastError = ERR_peek_last_error();
		if (ERR_GET_LIB(LastError) != ERR_LIB_PEM || ERR_GET_REASON(LastError) != PEM_R_NO_START_LINE)
		{
			OutError = FString::Printf(TEXT("failed to parse the certificate chain: %s"), *ConsumeErrorQueue());
			return false;
		}
		ERR_clear_error();
		return true;
	}

	bool FOpenSslServerContext::LoadPrivateKey(TConstArrayView<uint8> PrivateKeyPem, FString& OutError)
	{
		ERR_clear_error();
		const FBioPtr Bio(BIO_new_mem_buf(PrivateKeyPem.GetData(), PrivateKeyPem.Num()));
		const FEvpPkeyPtr PrivateKey(Bio.IsValid() ? PEM_read_bio_PrivateKey(Bio.Get(), nullptr, &RefusePassphrasePrompt, nullptr) : nullptr);
		if (!PrivateKey.IsValid())
		{
			OutError = FString::Printf(TEXT("failed to load the private key (passphrase-protected keys are not supported): %s"), *ConsumeErrorQueue());
			return false;
		}
		if (SSL_CTX_use_PrivateKey(Context.Get(), PrivateKey.Get()) != 1 || SSL_CTX_check_private_key(Context.Get()) != 1)
		{
			OutError = FString::Printf(TEXT("the private key does not match the server certificate: %s"), *ConsumeErrorQueue());
			return false;
		}
		return true;
	}

	bool FOpenSslServerContext::HasUsableCipherSuite() const
	{
		SSL* const Probe = SSL_new(Context.Get());
		STACK_OF(SSL_CIPHER)* const SupportedCiphers = Probe ? SSL_get1_supported_ciphers(Probe) : nullptr;
		const bool bHasCiphers = SupportedCiphers != nullptr && sk_SSL_CIPHER_num(SupportedCiphers) > 0;
		sk_SSL_CIPHER_free(SupportedCiphers);
		SSL_free(Probe);
		ERR_clear_error();
		return bHasCiphers;
	}

	TUniquePtr<ISslServerChannel> FOpenSslServerContext::CreateChannel() const
	{
		ERR_clear_error();
		SSL* const Ssl = SSL_new(Context.Get());
		BIO* const NetworkIn = BIO_new(BIO_s_mem());
		BIO* const NetworkOut = BIO_new(BIO_s_mem());
		if (Ssl == nullptr || NetworkIn == nullptr || NetworkOut == nullptr)
		{
			SSL_free(Ssl);
			BIO_free(NetworkIn);
			BIO_free(NetworkOut);
			ERR_clear_error();
			return nullptr;
		}

		// An empty BIO means "no data yet" (retry), not end of stream.
		BIO_set_mem_eof_return(NetworkIn, -1);
		BIO_set_mem_eof_return(NetworkOut, -1);
		SSL_set_bio(Ssl, NetworkIn, NetworkOut);
		SSL_set_accept_state(Ssl);
		return MakeUnique<FOpenSslServerChannel>(AsShared(), Ssl, NetworkIn, NetworkOut);
	}
}

#endif // WITH_SSL

TSharedPtr<ISslServerContext> ISslServerContext::Create(const FSslServerContextOptions& Options, TConstArrayView<uint8> CertificateChainPem, TConstArrayView<uint8> PrivateKeyPem, FString& OutError)
{
#if WITH_SSL
	TSharedRef<UE::Ssl::Private::FOpenSslServerContext> Context = MakeShared<UE::Ssl::Private::FOpenSslServerContext>();
	if (!Context->Init(Options, CertificateChainPem, PrivateKeyPem, OutError))
	{
		return nullptr;
	}
	return Context;
#else
	OutError = TEXT("TLS servers are not supported on this platform");
	return nullptr;
#endif
}

TSharedPtr<ISslServerContext> ISslServerContext::CreateFromFiles(const FSslServerContextOptions& Options, const FString& CertificateChainFile, const FString& PrivateKeyFile, FString& OutError)
{
	TArray<uint8> CertificateChainPem;
	if (!FFileHelper::LoadFileToArray(CertificateChainPem, *CertificateChainFile, FILEREAD_Silent))
	{
		OutError = FString::Printf(TEXT("failed to read the certificate chain file '%s'"), *CertificateChainFile);
		return nullptr;
	}

	TArray<uint8> PrivateKeyPem;
	ON_SCOPE_EXIT
	{
		// The context keeps its own parsed copy of the key.
		FMemory::Memzero(PrivateKeyPem.GetData(), PrivateKeyPem.Num());
	};
	if (!FFileHelper::LoadFileToArray(PrivateKeyPem, *PrivateKeyFile, FILEREAD_Silent))
	{
		OutError = FString::Printf(TEXT("failed to read the private key file '%s'"), *PrivateKeyFile);
		return nullptr;
	}

	return Create(Options, CertificateChainPem, PrivateKeyPem, OutError);
}
