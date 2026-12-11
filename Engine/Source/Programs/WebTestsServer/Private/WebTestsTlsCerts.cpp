// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WebTestsTlsCerts.h"
#include "HAL/FileManager.h"
#include "Misc/Base64.h"
#include "Misc/DateTime.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "SocketSubsystem.h"
#include "IPAddress.h"

THIRD_PARTY_INCLUDES_START
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/objects.h>
#include <openssl/x509v3.h>

#if PLATFORM_UNIX || PLATFORM_MAC
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
THIRD_PARTY_INCLUDES_END

DEFINE_LOG_CATEGORY_STATIC(LogWebTestsTlsCerts, Log, All);

// Every API used here exists in both OpenSSL 1.1.1 and 3.x. In particular keys are generated through
// EVP_PKEY_keygen rather than EVP_PKEY_Q_keygen, which only exists from 3.0.
static_assert(OPENSSL_VERSION_NUMBER >= 0x10101000L, "WebTestsTlsCerts requires OpenSSL 1.1.1 or later");

namespace UE::WebTestsServer::Private
{
	static const TCHAR* RootCertificateFileName = TEXT("root.pem");
	static const TCHAR* RootKeyFileName = TEXT("root.key");

	// A persisted root is replaced once less than this many days of validity remain.
	static constexpr int32 RootMinimumRemainingDays = 60;

	// The intermediates expire before the root can drop below RootMinimumRemainingDays, so no intermediate outlives
	// the root. (The not yet valid leaf may outlive its intermediate; it is rejected before its validity matters.)
	static constexpr int32 IntermediateValidityDays = RootMinimumRemainingDays - 1;

	struct FBioDeleter
	{
		void operator()(BIO* Bio) const
		{
			BIO_free(Bio);
		}
	};
	using FBioPtr = TUniquePtr<BIO, FBioDeleter>;

	/** What goes into one certificate. Day offsets are relative to the current time. */
	struct FCertificateSpec
	{
		const char* CommonName = "";
		int32 NotBeforeDays = 0;
		int32 NotAfterDays = 0;
		bool bIsCa = false;
		int32 PathLength = 0;
		/** subjectAltName in OpenSSL configuration syntax ("IP:1.2.3.4,DNS:localhost"). Empty adds no SAN. */
		FString SubjectAltNames;
	};

	static FWebTestsEvpPkeyPtr GenerateP256Key()
	{
		EVP_PKEY* Key = nullptr;
		EVP_PKEY_CTX* KeyContext = EVP_PKEY_CTX_new_id(EVP_PKEY_EC, nullptr);
		if (KeyContext != nullptr)
		{
			if (EVP_PKEY_keygen_init(KeyContext) <= 0
				|| EVP_PKEY_CTX_set_ec_paramgen_curve_nid(KeyContext, NID_X9_62_prime256v1) <= 0
				|| EVP_PKEY_keygen(KeyContext, &Key) <= 0)
			{
				EVP_PKEY_free(Key);
				Key = nullptr;
			}
			EVP_PKEY_CTX_free(KeyContext);
		}

		if (Key == nullptr)
		{
			UE_LOGF(LogWebTestsTlsCerts, Error, "Failed to generate an EC P-256 key: %ls", *ConsumeOpenSslErrors());
		}
		return FWebTestsEvpPkeyPtr(Key);
	}

	static bool AddExtension(X509* Certificate, X509V3_CTX* ExtensionContext, int32 Nid, const FString& Value)
	{
		const FTCHARToUTF8 ValueUtf8(*Value);
		X509_EXTENSION* Extension = X509V3_EXT_conf_nid(nullptr, ExtensionContext, Nid, ValueUtf8.Get());
		if (Extension == nullptr)
		{
			UE_LOGF(LogWebTestsTlsCerts, Error, "Failed to create the %hs extension '%ls': %ls", OBJ_nid2sn(Nid), *Value, *ConsumeOpenSslErrors());
			return false;
		}

		const bool bAdded = X509_add_ext(Certificate, Extension, -1) == 1;
		X509_EXTENSION_free(Extension);
		if (!bAdded)
		{
			UE_LOGF(LogWebTestsTlsCerts, Error, "Failed to add the %hs extension: %ls", OBJ_nid2sn(Nid), *ConsumeOpenSslErrors());
		}
		return bAdded;
	}

	static bool SetRandomSerialNumber(X509* Certificate)
	{
		BIGNUM* Serial = BN_new();
		if (Serial == nullptr)
		{
			return false;
		}

		// 127 random bits plus one keeps the serial positive and non-zero, and within the 20 octets RFC 5280 allows.
		const bool bSet = BN_rand(Serial, 127, BN_RAND_TOP_ANY, BN_RAND_BOTTOM_ANY) == 1
			&& BN_add_word(Serial, 1) == 1
			&& BN_to_ASN1_INTEGER(Serial, X509_get_serialNumber(Certificate)) != nullptr;
		BN_free(Serial);
		return bSet;
	}

	/**
	 * Creates a certificate for SubjectKey. A null Issuer makes it self-signed.
	 */
	static FWebTestsX509Ptr CreateCertificate(const FCertificateSpec& Spec, EVP_PKEY* SubjectKey, const FWebTestsTlsCredential* Issuer)
	{
		FWebTestsX509Ptr Certificate(X509_new());
		if (!Certificate.IsValid())
		{
			return nullptr;
		}
		X509* const Cert = Certificate.Get();
		X509* const IssuerCert = Issuer ? Issuer->Certificate.Get() : Cert;
		EVP_PKEY* const SigningKey = Issuer ? Issuer->PrivateKey.Get() : SubjectKey;

		X509_NAME* const SubjectName = X509_get_subject_name(Cert);
		const bool bBasicsSet = X509_set_version(Cert, 2) == 1
			&& SetRandomSerialNumber(Cert)
			&& X509_time_adj_ex(X509_getm_notBefore(Cert), Spec.NotBeforeDays, 0, nullptr) != nullptr
			&& X509_time_adj_ex(X509_getm_notAfter(Cert), Spec.NotAfterDays, 0, nullptr) != nullptr
			&& X509_set_pubkey(Cert, SubjectKey) == 1
			&& X509_NAME_add_entry_by_txt(SubjectName, "O", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("Epic Games WebTests"), -1, -1, 0) == 1
			&& X509_NAME_add_entry_by_txt(SubjectName, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>(Spec.CommonName), -1, -1, 0) == 1
			&& X509_set_issuer_name(Cert, X509_get_subject_name(IssuerCert)) == 1;
		if (!bBasicsSet)
		{
			UE_LOGF(LogWebTestsTlsCerts, Error, "Failed to fill in certificate '%hs': %ls", Spec.CommonName, *ConsumeOpenSslErrors());
			return nullptr;
		}

		X509V3_CTX ExtensionContext;
		FMemory::Memzero(ExtensionContext);
		X509V3_set_ctx_nodb(&ExtensionContext);
		X509V3_set_ctx(&ExtensionContext, IssuerCert, Cert, nullptr, nullptr, 0);

		bool bExtensionsAdded = true;
		if (Spec.bIsCa)
		{
			bExtensionsAdded &= AddExtension(Cert, &ExtensionContext, NID_basic_constraints, FString::Printf(TEXT("critical,CA:TRUE,pathlen:%d"), Spec.PathLength));
			bExtensionsAdded &= AddExtension(Cert, &ExtensionContext, NID_key_usage, TEXT("critical,keyCertSign,cRLSign"));
		}
		else
		{
			bExtensionsAdded &= AddExtension(Cert, &ExtensionContext, NID_basic_constraints, TEXT("critical,CA:FALSE"));
			bExtensionsAdded &= AddExtension(Cert, &ExtensionContext, NID_key_usage, TEXT("critical,digitalSignature"));
			bExtensionsAdded &= AddExtension(Cert, &ExtensionContext, NID_ext_key_usage, TEXT("serverAuth"));
		}
		bExtensionsAdded &= AddExtension(Cert, &ExtensionContext, NID_subject_key_identifier, TEXT("hash"));
		if (Issuer != nullptr)
		{
			// Requires the issuer's subjectKeyIdentifier, which every CA created here has. Self-signed
			// certificates leave it out, as RFC 5280 allows.
			bExtensionsAdded &= AddExtension(Cert, &ExtensionContext, NID_authority_key_identifier, TEXT("keyid:always"));
		}
		if (!Spec.SubjectAltNames.IsEmpty())
		{
			bExtensionsAdded &= AddExtension(Cert, &ExtensionContext, NID_subject_alt_name, Spec.SubjectAltNames);
		}
		if (!bExtensionsAdded)
		{
			return nullptr;
		}

		if (X509_sign(Cert, SigningKey, EVP_sha256()) <= 0)
		{
			UE_LOGF(LogWebTestsTlsCerts, Error, "Failed to sign certificate '%hs': %ls", Spec.CommonName, *ConsumeOpenSslErrors());
			return nullptr;
		}
		return Certificate;
	}

	static bool CreateCredential(const FCertificateSpec& Spec, const FWebTestsTlsCredential* Issuer, FWebTestsTlsCredential& OutCredential)
	{
		OutCredential.PrivateKey = GenerateP256Key();
		if (!OutCredential.PrivateKey.IsValid())
		{
			return false;
		}
		OutCredential.Certificate = CreateCertificate(Spec, OutCredential.PrivateKey.Get(), Issuer);
		return OutCredential.Certificate.IsValid();
	}

	static bool CreateRootCredential(const char* CommonName, FWebTestsTlsCredential& OutCredential)
	{
		FCertificateSpec Spec;
		Spec.CommonName = CommonName;
		// Starts in the past to tolerate devices whose clock runs behind.
		Spec.NotBeforeDays = -30;
		Spec.NotAfterDays = 5 * 365;
		Spec.bIsCa = true;
		Spec.PathLength = 1;
		return CreateCredential(Spec, nullptr, OutCredential);
	}

	static bool CreateIntermediateCredential(const char* CommonName, const FWebTestsTlsCredential& Issuer, FWebTestsTlsCredential& OutCredential)
	{
		FCertificateSpec Spec;
		Spec.CommonName = CommonName;
		Spec.NotBeforeDays = -30;
		Spec.NotAfterDays = IntermediateValidityDays;
		Spec.bIsCa = true;
		Spec.PathLength = 0;
		return CreateCredential(Spec, &Issuer, OutCredential);
	}

	static bool CreateLeafCredential(const char* CommonName, int32 NotBeforeDays, int32 NotAfterDays, const FString& SubjectAltNames,
		const FWebTestsTlsCredential* Issuer, FWebTestsTlsCredential& OutCredential)
	{
		FCertificateSpec Spec;
		Spec.CommonName = CommonName;
		Spec.NotBeforeDays = NotBeforeDays;
		Spec.NotAfterDays = NotAfterDays;
		Spec.SubjectAltNames = SubjectAltNames;
		return CreateCredential(Spec, Issuer, OutCredential);
	}

	static bool BioToBytes(BIO* Bio, TArray<uint8>& OutBytes)
	{
		char* Data = nullptr;
		const long Length = BIO_get_mem_data(Bio, &Data);
		if (Length <= 0 || Data == nullptr)
		{
			return false;
		}
		OutBytes.Reset();
		OutBytes.Append(reinterpret_cast<const uint8*>(Data), static_cast<int32>(Length));
		return true;
	}

	static bool CertificateToPem(X509* Certificate, TArray<uint8>& OutPem)
	{
		FBioPtr Bio(BIO_new(BIO_s_mem()));
		return Bio.IsValid() && PEM_write_bio_X509(Bio.Get(), Certificate) == 1 && BioToBytes(Bio.Get(), OutPem);
	}

	static bool PrivateKeyToPem(EVP_PKEY* Key, TArray<uint8>& OutPem)
	{
		FBioPtr Bio(BIO_new(BIO_s_mem()));
		return Bio.IsValid() && PEM_write_bio_PrivateKey(Bio.Get(), Key, nullptr, nullptr, 0, nullptr, nullptr) == 1 && BioToBytes(Bio.Get(), OutPem);
	}

	static FString PemBytesToString(const TArray<uint8>& Pem)
	{
		const FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Pem.GetData()), Pem.Num());
		return FString::ConstructFromPtrSize(Converted.Get(), Converted.Length());
	}

	/** Loads root.pem and root.key from Directory. Fails when either is missing, mismatched, not a CA, or about to expire. */
	static bool LoadPersistedRoot(const FString& Directory, FWebTestsTlsCredential& OutRoot)
	{
		const FString CertificatePath = FPaths::Combine(Directory, RootCertificateFileName);
		const FString KeyPath = FPaths::Combine(Directory, RootKeyFileName);

		TArray<uint8> CertificatePem;
		TArray<uint8> KeyPem;
		if (!FFileHelper::LoadFileToArray(CertificatePem, *CertificatePath, FILEREAD_Silent)
			|| !FFileHelper::LoadFileToArray(KeyPem, *KeyPath, FILEREAD_Silent)
			|| CertificatePem.IsEmpty()
			|| KeyPem.IsEmpty())
		{
			return false;
		}

		FBioPtr CertificateBio(BIO_new_mem_buf(CertificatePem.GetData(), CertificatePem.Num()));
		FBioPtr KeyBio(BIO_new_mem_buf(KeyPem.GetData(), KeyPem.Num()));
		if (!CertificateBio.IsValid() || !KeyBio.IsValid())
		{
			return false;
		}

		FWebTestsTlsCredential Loaded;
		Loaded.Certificate.Reset(PEM_read_bio_X509(CertificateBio.Get(), nullptr, nullptr, nullptr));
		Loaded.PrivateKey.Reset(PEM_read_bio_PrivateKey(KeyBio.Get(), nullptr, nullptr, nullptr));
		if (!Loaded.IsValid())
		{
			UE_LOGF(LogWebTestsTlsCerts, Warning, "Could not parse the persisted test root in %ls, generating a new one: %ls", *Directory, *ConsumeOpenSslErrors());
			return false;
		}

		if (X509_check_private_key(Loaded.Certificate.Get(), Loaded.PrivateKey.Get()) != 1 || X509_check_ca(Loaded.Certificate.Get()) < 1)
		{
			UE_LOGF(LogWebTestsTlsCerts, Warning, "The persisted test root in %ls is not a CA matching its key, generating a new one", *Directory);
			ConsumeOpenSslErrors();
			return false;
		}

		time_t ExpiryThreshold = static_cast<time_t>(FDateTime::UtcNow().ToUnixTimestamp() + int64(RootMinimumRemainingDays) * 24 * 60 * 60);
		if (X509_cmp_time(X509_get0_notAfter(Loaded.Certificate.Get()), &ExpiryThreshold) <= 0
			|| X509_cmp_time(X509_get0_notBefore(Loaded.Certificate.Get()), nullptr) >= 0)
		{
			UE_LOGF(LogWebTestsTlsCerts, Display, "The persisted test root in %ls expires within %d days or is not valid yet, generating a new one", *Directory, RootMinimumRemainingDays);
			return false;
		}

		OutRoot = MoveTemp(Loaded);
		return true;
	}

	/**
	 * Writes the root key. The root can sign a certificate for any name, and the README has it installed in OS trust
	 * stores, so where the file system has permissions only the owner may read the key: the file is created with them,
	 * under a temporary name, and gets its final name only once it has been written in full.
	 */
	static bool SaveRootKey(const TArray<uint8>& KeyPem, const FString& KeyPath)
	{
#if PLATFORM_UNIX || PLATFORM_MAC
		const FString AbsoluteKeyPath = IFileManager::Get().ConvertToAbsolutePathForExternalAppForWrite(*KeyPath);
		const FTCHARToUTF8 FinalPath(*AbsoluteKeyPath);
		const FTCHARToUTF8 TempPath(*(AbsoluteKeyPath + TEXT(".tmp")));

		unlink(TempPath.Get());
		const int File = open(TempPath.Get(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, S_IRUSR | S_IWUSR);
		if (File < 0)
		{
			return false;
		}

		int64 Written = 0;
		while (Written < KeyPem.Num())
		{
			const ssize_t Result = write(File, KeyPem.GetData() + Written, KeyPem.Num() - Written);
			if (Result <= 0)
			{
				break;
			}
			Written += Result;
		}

		const bool bClosed = close(File) == 0;
		if (Written != KeyPem.Num() || !bClosed || rename(TempPath.Get(), FinalPath.Get()) != 0)
		{
			unlink(TempPath.Get());
			return false;
		}
		return true;
#else
		return FFileHelper::SaveArrayToFile(KeyPem, *KeyPath);
#endif
	}

	static void SavePersistedRoot(const FString& Directory, const FWebTestsTlsCredential& Root)
	{
		TArray<uint8> CertificatePem;
		TArray<uint8> KeyPem;
		if (!CertificateToPem(Root.Certificate.Get(), CertificatePem) || !PrivateKeyToPem(Root.PrivateKey.Get(), KeyPem))
		{
			UE_LOGF(LogWebTestsTlsCerts, Warning, "Failed to encode the test root: %ls", *ConsumeOpenSslErrors());
			return;
		}

		IFileManager::Get().MakeDirectory(*Directory, true);
		const FString CertificatePath = FPaths::Combine(Directory, RootCertificateFileName);
		const FString KeyPath = FPaths::Combine(Directory, RootKeyFileName);
		if (!SaveRootKey(KeyPem, KeyPath) || !FFileHelper::SaveArrayToFile(CertificatePem, *CertificatePath))
		{
			// Not fatal: the root stays usable for this run, it just changes on the next one.
			UE_LOGF(LogWebTestsTlsCerts, Warning, "Failed to write the test root to %ls; it will be regenerated on the next run", *Directory);
		}
	}

	/** Base64 SHA-256 of DER-encoded SubjectPublicKeyInfo, as FSslCertificateManager computes it when checking pins. */
	static FString ComputePublicKeyPin(X509_PUBKEY* PublicKey)
	{
		const int Length = i2d_X509_PUBKEY(PublicKey, nullptr);
		if (Length <= 0)
		{
			return FString();
		}

		TArray<uint8> Der;
		Der.SetNumUninitialized(Length);
		unsigned char* DerCursor = Der.GetData();
		i2d_X509_PUBKEY(PublicKey, &DerCursor);

		uint8 Digest[EVP_MAX_MD_SIZE];
		unsigned int DigestLength = 0;
		if (EVP_Digest(Der.GetData(), Der.Num(), Digest, &DigestLength, EVP_sha256(), nullptr) != 1)
		{
			return FString();
		}
		return FBase64::Encode(Digest, DigestLength);
	}

	static FString ComputeCertificatePin(X509* Certificate)
	{
		return ComputePublicKeyPin(X509_get_X509_PUBKEY(Certificate));
	}

	static FString ComputeKeyPin(EVP_PKEY* Key)
	{
		X509_PUBKEY* PublicKey = nullptr;
		if (X509_PUBKEY_set(&PublicKey, Key) != 1)
		{
			return FString();
		}
		FString Pin = ComputePublicKeyPin(PublicKey);
		X509_PUBKEY_free(PublicKey);
		return Pin;
	}

	static bool IsIpAddress(const FString& Value)
	{
		const FTCHARToUTF8 ValueUtf8(*Value);
		ASN1_OCTET_STRING* Parsed = a2i_IPADDRESS(ValueUtf8.Get());
		if (Parsed == nullptr)
		{
			ERR_clear_error();
			return false;
		}
		ASN1_OCTET_STRING_free(Parsed);
		return true;
	}

	static bool IsIpv4Address(const FString& Value)
	{
		int32 ColonIndex = INDEX_NONE;
		return IsIpAddress(Value) && !Value.FindChar(TCHAR(':'), ColonIndex);
	}

	static bool IsDnsName(const FString& Value)
	{
		if (Value.IsEmpty() || Value.Len() > 253)
		{
			return false;
		}
		for (const TCHAR Char : Value)
		{
			if (!FChar::IsAlnum(Char) && Char != TCHAR('-') && Char != TCHAR('.') && Char != TCHAR('*'))
			{
				return false;
			}
		}
		return true;
	}

	/** Collects the IP addresses and DNS names the valid leaf is issued for. */
	static void CollectHostNames(const TArray<FString>& ExtraSubjectAltNames, TArray<FString>& OutIpAddresses, TArray<FString>& OutDnsNames)
	{
		OutIpAddresses.AddUnique(TEXT("127.0.0.1"));
		OutIpAddresses.AddUnique(TEXT("::1"));
		OutDnsNames.AddUnique(TEXT("localhost"));

		if (ISocketSubsystem* SocketSubsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM))
		{
			TArray<TSharedPtr<FInternetAddr>> AdapterAddresses;
			SocketSubsystem->GetLocalAdapterAddresses(AdapterAddresses);
			for (const TSharedPtr<FInternetAddr>& Address : AdapterAddresses)
			{
				if (!Address.IsValid())
				{
					continue;
				}

				FString AddressString = Address->ToString(false);
				// IPv4 addresses reported through an IPv6 socket API arrive in their mapped form.
				if (AddressString.StartsWith(TEXT("::ffff:"), ESearchCase::IgnoreCase) && AddressString.Contains(TEXT(".")))
				{
					AddressString.RightChopInline(7);
				}

				// Scoped (link-local) addresses cannot be written into a certificate and are not used by the tests.
				if (IsIpAddress(AddressString) && AddressString != TEXT("0.0.0.0") && AddressString != TEXT("::"))
				{
					OutIpAddresses.AddUnique(AddressString);
				}
			}
		}

		for (const FString& Extra : ExtraSubjectAltNames)
		{
			const FString Trimmed = Extra.TrimStartAndEnd();
			if (Trimmed.IsEmpty())
			{
				continue;
			}

			if (IsIpAddress(Trimmed))
			{
				OutIpAddresses.AddUnique(Trimmed);
			}
			else if (IsDnsName(Trimmed))
			{
				OutDnsNames.AddUnique(Trimmed);
			}
			else
			{
				UE_LOGF(LogWebTestsTlsCerts, Warning, "Ignoring -ssl_san entry '%ls': it is neither an IP address nor a DNS name", *Trimmed);
			}
		}
	}

	/**
	 * Builds the subjectAltName value of the leaves that match this host.
	 *
	 * Each IPv4 address is listed both as an iPAddress and as a dNSName. libcurl and the OS TLS stacks match
	 * IP-literal hosts against iPAddress entries, while a client that only performs DNS hostname matching
	 * needs the dNSName form. IPv6 addresses only get the iPAddress form, as colons are not valid in a dNSName.
	 */
	static FString BuildHostSubjectAltNames(const TArray<FString>& IpAddresses, const TArray<FString>& DnsNames)
	{
		TArray<FString> Entries;
		for (const FString& IpAddress : IpAddresses)
		{
			Entries.Add(FString::Printf(TEXT("IP:%s"), *IpAddress));
			if (IsIpv4Address(IpAddress))
			{
				Entries.AddUnique(FString::Printf(TEXT("DNS:%s"), *IpAddress));
			}
		}
		for (const FString& DnsName : DnsNames)
		{
			Entries.AddUnique(FString::Printf(TEXT("DNS:%s"), *DnsName));
		}
		return FString::Join(Entries, TEXT(","));
	}
}

FString ConsumeOpenSslErrors()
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
		Errors += UTF8_TO_TCHAR(Buffer);
	}
	return Errors.IsEmpty() ? FString(TEXT("no OpenSSL error reported")) : Errors;
}

bool WebTestsTlsCredentialToPem(const FWebTestsTlsCredential& Leaf, const FWebTestsTlsCredential* ChainCa, TArray<uint8>& OutCertificateChainPem, TArray<uint8>& OutPrivateKeyPem)
{
	using namespace UE::WebTestsServer::Private;

	TArray<uint8> ChainCaPem;
	if (!CertificateToPem(Leaf.Certificate.Get(), OutCertificateChainPem)
		|| !PrivateKeyToPem(Leaf.PrivateKey.Get(), OutPrivateKeyPem)
		|| (ChainCa != nullptr && !CertificateToPem(ChainCa->Certificate.Get(), ChainCaPem)))
	{
		return false;
	}
	OutCertificateChainPem.Append(ChainCaPem);
	return true;
}

bool CreateWebTestsTlsPki(const FString& CaDirectory, const TArray<FString>& ExtraSubjectAltNames, FWebTestsTlsPki& OutPki)
{
	using namespace UE::WebTestsServer::Private;

	ERR_clear_error();
	OutPki = FWebTestsTlsPki();
	OutPki.RootDirectory = FPaths::ConvertRelativePathToFull(CaDirectory);

	const FString RootCertificatePath = FPaths::Combine(OutPki.RootDirectory, RootCertificateFileName);
	if (LoadPersistedRoot(OutPki.RootDirectory, OutPki.Root))
	{
		UE_LOGF(LogWebTestsTlsCerts, Display, "Using the persisted test root %ls", *RootCertificatePath);
	}
	else
	{
		if (!CreateRootCredential("UE WebTests Root CA (TEST ONLY)", OutPki.Root))
		{
			return false;
		}
		SavePersistedRoot(OutPki.RootDirectory, OutPki.Root);
		UE_LOGF(LogWebTestsTlsCerts, Display, "Generated a new test root %ls", *RootCertificatePath);
	}

	TArray<FString> IpAddresses;
	TArray<FString> DnsNames;
	CollectHostNames(ExtraSubjectAltNames, IpAddresses, DnsNames);
	const FString HostSubjectAltNames = BuildHostSubjectAltNames(IpAddresses, DnsNames);
	OutPki.SubjectAltNames = IpAddresses;
	OutPki.SubjectAltNames.Append(DnsNames);
	UE_LOGF(LogWebTestsTlsCerts, Display, "Test leaf certificates are issued for: %ls", *HostSubjectAltNames);

	// 192.0.2.1 is in TEST-NET-1 (RFC 5737) and .invalid is reserved (RFC 2606), so neither can be this host.
	const FString WrongHostSubjectAltNames = TEXT("DNS:wrong.webtests.invalid,IP:192.0.2.1");

	FWebTestsTlsCredential UntrustedRoot;
	FWebTestsTlsCredential UnsentIntermediate;
	const bool bCreated =
		CreateIntermediateCredential("UE WebTests Intermediate CA (TEST ONLY)", OutPki.Root, OutPki.Intermediate)
		&& CreateLeafCredential("webtests-valid", -2, 30, HostSubjectAltNames, &OutPki.Intermediate, OutPki.ValidLeaf)
		&& CreateLeafCredential("webtests-wrong-host", -2, 30, WrongHostSubjectAltNames, &OutPki.Intermediate, OutPki.WrongHostLeaf)
		&& CreateLeafCredential("webtests-expired", -60, -30, HostSubjectAltNames, &OutPki.Intermediate, OutPki.ExpiredLeaf)
		&& CreateLeafCredential("webtests-not-yet-valid", 30, 60, HostSubjectAltNames, &OutPki.Intermediate, OutPki.NotYetValidLeaf)
		&& CreateLeafCredential("webtests-self-signed", -2, 30, HostSubjectAltNames, nullptr, OutPki.SelfSignedLeaf)
		&& CreateRootCredential("UE WebTests Untrusted Root CA (TEST ONLY)", UntrustedRoot)
		&& CreateIntermediateCredential("UE WebTests Untrusted Intermediate CA (TEST ONLY)", UntrustedRoot, OutPki.UntrustedIntermediate)
		&& CreateLeafCredential("webtests-untrusted-ca", -2, 30, HostSubjectAltNames, &OutPki.UntrustedIntermediate, OutPki.UntrustedLeaf)
		&& CreateIntermediateCredential("UE WebTests Unsent Intermediate CA (TEST ONLY)", OutPki.Root, UnsentIntermediate)
		&& CreateLeafCredential("webtests-missing-intermediate", -2, 30, HostSubjectAltNames, &UnsentIntermediate, OutPki.MissingIntermediateLeaf);
	if (!bCreated)
	{
		return false;
	}

	TArray<uint8> RootPem;
	if (!CertificateToPem(OutPki.Root.Certificate.Get(), RootPem))
	{
		UE_LOGF(LogWebTestsTlsCerts, Error, "Failed to encode the test root as PEM: %ls", *ConsumeOpenSslErrors());
		return false;
	}
	OutPki.RootPem = PemBytesToString(RootPem);

	const FWebTestsEvpPkeyPtr BogusKey = GenerateP256Key();
	if (!BogusKey.IsValid())
	{
		return false;
	}
	OutPki.RootPin = ComputeCertificatePin(OutPki.Root.Certificate.Get());
	OutPki.IntermediatePin = ComputeCertificatePin(OutPki.Intermediate.Certificate.Get());
	OutPki.LeafPin = ComputeCertificatePin(OutPki.ValidLeaf.Certificate.Get());
	OutPki.BogusPin = ComputeKeyPin(BogusKey.Get());
	if (OutPki.RootPin.IsEmpty() || OutPki.IntermediatePin.IsEmpty() || OutPki.LeafPin.IsEmpty() || OutPki.BogusPin.IsEmpty())
	{
		UE_LOGF(LogWebTestsTlsCerts, Error, "Failed to compute the public key pins: %ls", *ConsumeOpenSslErrors());
		return false;
	}

	return true;
}
