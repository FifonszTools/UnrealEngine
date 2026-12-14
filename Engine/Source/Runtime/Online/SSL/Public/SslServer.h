// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/CoreMiscDefines.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

class ISslServerChannel;

/** TLS protocol versions a server can offer. */
enum class ESslServerProtocol : uint8
{
	/** Deprecated by RFC 8996. Only for testing how a client treats a legacy server. */
	TLSv1,
	/** Deprecated by RFC 8996. Only for testing how a client treats a legacy server. */
	TLSv1_1,
	TLSv1_2,
	TLSv1_3,
};

/**
 * Options for ISslServerContext::Create.
 *
 * The defaults follow RFC 9325: TLS 1.2 and 1.3 only, forward-secret AEAD cipher suites only, no compression and no
 * renegotiation.
 */
struct FSslServerContextOptions
{
	/** Oldest protocol version to accept. A version below TLS 1.2 also enables the weak cipher suites those versions need. */
	ESslServerProtocol MinimumProtocol = ESslServerProtocol::TLSv1_2;

	/** Newest protocol version to accept. */
	ESslServerProtocol MaximumProtocol = ESslServerProtocol::TLSv1_3;

	/**
	 * Application protocols to accept through ALPN (RFC 7301), most preferred first, such as "http/1.1".
	 * A client that offers ALPN without any of these fails the handshake. A client that does not use ALPN is accepted.
	 * Empty ignores ALPN.
	 */
	TArray<FString> AlpnProtocols;

	/**
	 * Whether clients may resume an earlier session instead of performing a full handshake. Resumption is cheaper,
	 * but a client that resumes does not verify the certificate again.
	 */
	bool bAllowSessionResumption = true;
};

/**
 * The certificate, private key and protocol settings shared by every TLS session of one server endpoint.
 *
 * A context is created here and handed to a server of the engine, such as FHttpServerModule::SetListenerTlsContext.
 *
 * To replace a certificate, create a new context and use it for new sessions. Sessions created from the old
 * context keep it alive and are not affected.
 */
class ISslServerContext
{
public:
	virtual ~ISslServerContext() = default;

	/**
	 * Creates the server side of a new TLS session. Can be called from any thread. Returns nullptr on failure.
	 * For the servers of the engine: the session interface is in SslServerChannel.h, which is not public.
	 */
	UE_INTERNAL virtual TUniquePtr<ISslServerChannel> CreateChannel() const = 0;

	/**
	 * Gives the certificate chain, private key and protocol settings of this context to the TLS context of a server
	 * library which performs TLS itself. For the servers of the engine built on such a library.
	 * The application protocols (ALPN) of the options are not applied: the library negotiates its own.
	 *
	 * @param NativeContext The TLS context of the library, an SSL_CTX of the OpenSSL this module is built with.
	 * @param OutError      Set to the reason when false is returned.
	 * @return false on failure. NativeContext can then be partly configured and must not serve connections.
	 */
	UE_INTERNAL virtual bool ConfigureNativeServerContext(void* NativeContext, FString& OutError) const = 0;

	/**
	 * Creates a context from PEM data.
	 *
	 * @param Options             Protocol settings.
	 * @param CertificateChainPem The server certificate, followed by each intermediate certificate that certifies the
	 *                            one before it (RFC 8446 section 4.4.2). Exactly these certificates are sent to clients.
	 * @param PrivateKeyPem       The private key of the server certificate. Passphrase-protected keys are not supported.
	 * @param OutError            Set to the reason when nullptr is returned.
	 * @return The context, or nullptr on failure, which includes platforms without TLS support.
	 */
	SSL_API static TSharedPtr<ISslServerContext> Create(const FSslServerContextOptions& Options, TConstArrayView<uint8> CertificateChainPem, TConstArrayView<uint8> PrivateKeyPem, FString& OutError);

	/** Creates a context from two PEM files. See Create. */
	SSL_API static TSharedPtr<ISslServerContext> CreateFromFiles(const FSslServerContextOptions& Options, const FString& CertificateChainFile, const FString& PrivateKeyFile, FString& OutError);
};
