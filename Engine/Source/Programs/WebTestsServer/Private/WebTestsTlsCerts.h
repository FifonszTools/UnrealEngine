// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "CoreMinimal.h"
#include "SslIncludes.h"

struct FWebTestsX509Deleter
{
	void operator()(X509* Certificate) const
	{
		X509_free(Certificate);
	}
};

struct FWebTestsEvpPkeyDeleter
{
	void operator()(EVP_PKEY* Key) const
	{
		EVP_PKEY_free(Key);
	}
};

using FWebTestsX509Ptr = TUniquePtr<X509, FWebTestsX509Deleter>;
using FWebTestsEvpPkeyPtr = TUniquePtr<EVP_PKEY, FWebTestsEvpPkeyDeleter>;

/** A certificate together with the private key matching its public key. */
struct FWebTestsTlsCredential
{
	FWebTestsX509Ptr Certificate;
	FWebTestsEvpPkeyPtr PrivateKey;

	bool IsValid() const
	{
		return Certificate.IsValid() && PrivateKey.IsValid();
	}
};

/**
 * Every certificate the TLS test ports serve.
 *
 * The test root is the only trust anchor clients are given. It is loaded from (or written to) the CA directory
 * so that it stays the same across server runs and can be installed once in an OS trust store. Everything
 * else is generated in memory on every run and never written to disk.
 */
struct FWebTestsTlsPki
{
	/** Test root CA. Clients are expected to trust it. */
	FWebTestsTlsCredential Root;

	/** Intermediate CA signed by the root. Sent along with the leaf certificates issued by it. */
	FWebTestsTlsCredential Intermediate;

	/** Leaf issued by Intermediate, with the SANs of this host. */
	FWebTestsTlsCredential ValidLeaf;

	/** Leaf issued by Intermediate whose SANs never match this host. */
	FWebTestsTlsCredential WrongHostLeaf;

	/** Leaf issued by Intermediate whose validity period ended in the past. */
	FWebTestsTlsCredential ExpiredLeaf;

	/** Leaf issued by Intermediate whose validity period starts in the future. */
	FWebTestsTlsCredential NotYetValidLeaf;

	/** Leaf with the SANs of this host, signed with its own key. */
	FWebTestsTlsCredential SelfSignedLeaf;

	/** Intermediate CA under a second root that is discarded after signing, so no client can ever trust it. */
	FWebTestsTlsCredential UntrustedIntermediate;

	/** Leaf issued by UntrustedIntermediate, with the SANs of this host. */
	FWebTestsTlsCredential UntrustedLeaf;

	/**
	 * Leaf with the SANs of this host, issued by a second intermediate under the trusted root. That
	 * intermediate is never sent by any port, so a client cannot complete the chain from an earlier connection.
	 */
	FWebTestsTlsCredential MissingIntermediateLeaf;

	/** The root certificate in PEM form. */
	FString RootPem;

	/** Base64 SHA-256 digests of the DER SubjectPublicKeyInfo, the format ISslCertificateManager pins. */
	FString RootPin;
	FString IntermediatePin;
	FString LeafPin;

	/** Pin of a key that no served certificate uses. */
	FString BogusPin;

	/** The hosts (IP addresses and DNS names) the valid leaf is issued for. */
	TArray<FString> SubjectAltNames;

	/** Absolute path of the directory holding the persisted root. */
	FString RootDirectory;
};

/**
 * Creates every certificate in OutPki.
 *
 * @param CaDirectory The directory holding root.pem and root.key. An existing root is reused while it has at
 *                    least 60 days of validity left, otherwise a new one is generated and written there.
 * @param ExtraSubjectAltNames IP addresses or DNS names added to the SANs of the valid leaf, on top of the
 *                    local adapter addresses, loopback and localhost.
 * @return false if any certificate could not be created.
 */
bool CreateWebTestsTlsPki(const FString& CaDirectory, const TArray<FString>& ExtraSubjectAltNames, FWebTestsTlsPki& OutPki);

/**
 * Writes a credential as the PEM data ISslServerContext::Create takes.
 *
 * @param Leaf The certificate a port serves, and its private key.
 * @param ChainCa The certificate sent after the leaf, or nullptr to send the leaf alone.
 * @return false if the PEM data could not be written.
 */
bool WebTestsTlsCredentialToPem(const FWebTestsTlsCredential& Leaf, const FWebTestsTlsCredential* ChainCa, TArray<uint8>& OutCertificateChainPem, TArray<uint8>& OutPrivateKeyPem);

/** Returns the OpenSSL error queue of the calling thread as one string, and clears it. */
FString ConsumeOpenSslErrors();
