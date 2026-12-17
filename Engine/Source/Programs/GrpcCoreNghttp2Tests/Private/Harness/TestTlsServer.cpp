// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Harness/TestTlsServer.h"

#include "IPAddress.h"
#include "SocketSubsystem.h"
#include "Sockets.h"

#define UI UI_ST
#include "SslIncludes.h" // include instead of <openssl/...>; see the header
#undef UI

namespace UE::Grpc::Nghttp2::Test
{

namespace
{
	FString DescribeOpenSslErrors()
	{
		FString Out;
		unsigned long Code = 0;
		while ((Code = ERR_get_error()) != 0)
		{
			char Buffer[256];
			ERR_error_string_n(Code, Buffer, sizeof(Buffer));
			Out += FString::Printf(TEXT("%s%hs"), Out.IsEmpty() ? TEXT("") : TEXT("; "), Buffer);
		}
		return Out.IsEmpty() ? FString(TEXT("(no OpenSSL error)")) : Out;
	}
}

FTestTlsServer::FTestTlsServer()
{
	Pipe = MakeShared<FInMemoryBytePipe>();
	GrpcServer = FTestGrpcServer::Create(Pipe.ToSharedRef());
}

FTestTlsServer::~FTestTlsServer()
{
	CloseConnection();
	if (Listener != nullptr)
	{
		Listener->Close();
		Subsystem->DestroySocket(Listener);
		Listener = nullptr;
	}
	if (Context != nullptr)
	{
		SSL_CTX_free(Context);
		Context = nullptr;
	}
}

bool FTestTlsServer::Start(const FTestTlsServerConfig& InConfig)
{
	Config = InConfig;
	ERR_clear_error();

	Context = SSL_CTX_new(TLS_server_method());
	if (Context == nullptr)
	{
		Error = TEXT("SSL_CTX_new failed: ") + DescribeOpenSslErrors();
		return false;
	}
	if (Config.bTls11Only)
	{
		// OpenSSL refuses TLS 1.1 above security level 0.
		SSL_CTX_set_security_level(Context, 0);
		if (SSL_CTX_set_min_proto_version(Context, TLS1_1_VERSION) != 1 || SSL_CTX_set_max_proto_version(Context, TLS1_1_VERSION) != 1)
		{
			Error = TEXT("cannot restrict the test server to TLS 1.1: ") + DescribeOpenSslErrors();
			return false;
		}
	}
	else if (SSL_CTX_set_min_proto_version(Context, TLS1_2_VERSION) != 1)
	{
		Error = TEXT("SSL_CTX_set_min_proto_version failed: ") + DescribeOpenSslErrors();
		return false;
	}

	// Certificate chain (leaf first) and key.
	{
		BIO* ChainBio = BIO_new_mem_buf(Config.CertificateChainPem, -1);
		X509* Leaf = ChainBio != nullptr ? PEM_read_bio_X509(ChainBio, nullptr, nullptr, nullptr) : nullptr;
		const bool bLeafOk = Leaf != nullptr && SSL_CTX_use_certificate(Context, Leaf) == 1;
		if (Leaf != nullptr)
		{
			X509_free(Leaf);
		}
		bool bChainOk = bLeafOk;
		while (bChainOk)
		{
			X509* Extra = PEM_read_bio_X509(ChainBio, nullptr, nullptr, nullptr);
			if (Extra == nullptr)
			{
				ERR_clear_error(); // end of the PEM data
				break;
			}
			bChainOk = SSL_CTX_add_extra_chain_cert(Context, Extra) == 1; // takes ownership on success
			if (!bChainOk)
			{
				X509_free(Extra);
			}
		}
		if (ChainBio != nullptr)
		{
			BIO_free(ChainBio);
		}
		if (!bChainOk)
		{
			Error = TEXT("cannot load the test certificate chain: ") + DescribeOpenSslErrors();
			return false;
		}
	}
	{
		BIO* KeyBio = BIO_new_mem_buf(Config.PrivateKeyPem, -1);
		EVP_PKEY* Key = KeyBio != nullptr ? PEM_read_bio_PrivateKey(KeyBio, nullptr, nullptr, nullptr) : nullptr;
		const bool bKeyOk = Key != nullptr && SSL_CTX_use_PrivateKey(Context, Key) == 1 && SSL_CTX_check_private_key(Context) == 1;
		if (Key != nullptr)
		{
			EVP_PKEY_free(Key);
		}
		if (KeyBio != nullptr)
		{
			BIO_free(KeyBio);
		}
		if (!bKeyOk)
		{
			Error = TEXT("cannot load the test private key: ") + DescribeOpenSslErrors();
			return false;
		}
	}
	SSL_CTX_set_alpn_select_cb(Context, &FTestTlsServer::SelectAlpn, this);

	Subsystem = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM);
	if (Subsystem == nullptr)
	{
		Error = TEXT("no socket subsystem");
		return false;
	}
	Listener = Subsystem->CreateSocket(NAME_Stream, TEXT("GrpcTlsTestListener"), false);
	if (Listener == nullptr)
	{
		Error = TEXT("cannot create the listener socket");
		return false;
	}
	TSharedRef<FInternetAddr> Address = Subsystem->CreateInternetAddr();
	Address->SetIp(0x7f000001); // 127.0.0.1
	Address->SetPort(0);
	if (!Listener->Bind(*Address) || !Listener->Listen(4) || !Listener->SetNonBlocking(true))
	{
		Error = TEXT("cannot bind or listen on 127.0.0.1");
		return false;
	}
	Port = uint16(Listener->GetPortNo());
	return Port != 0;
}

int FTestTlsServer::SelectAlpn(ssl_st* /*Ssl*/, const unsigned char** Out, unsigned char* OutLen, const unsigned char* In, unsigned int InLen, void* Arg)
{
	const FTestTlsServer* Self = static_cast<const FTestTlsServer*>(Arg);
	if (Self == nullptr || !Self->Config.bSelectH2)
	{
		return SSL_TLSEXT_ERR_NOACK; // no ALPN: the handshake completes without a selected protocol
	}
	static const unsigned char H2[] = { 0x02, 'h', '2' };
	unsigned char* Selected = nullptr;
	if (SSL_select_next_proto(&Selected, OutLen, H2, sizeof(H2), In, InLen) != OPENSSL_NPN_NEGOTIATED)
	{
		return SSL_TLSEXT_ERR_NOACK;
	}
	*Out = Selected;
	return SSL_TLSEXT_ERR_OK;
}

void FTestTlsServer::Step()
{
	if (Listener == nullptr)
	{
		return;
	}
	AcceptIfPending();
	if (Connection == nullptr)
	{
		return;
	}
	ReadSocket();
	AdvanceTls();
	FlushToSocket();
}

void FTestTlsServer::AcceptIfPending()
{
	if (Connection != nullptr)
	{
		return;
	}
	bool bPending = false;
	if (!Listener->HasPendingConnection(bPending) || !bPending)
	{
		return;
	}
	Connection = Listener->Accept(TEXT("GrpcTlsTestConnection"));
	if (Connection == nullptr)
	{
		return;
	}
	Connection->SetNonBlocking(true);
	++AcceptedCount;

	Ssl = SSL_new(Context);
	NetworkIn = BIO_new(BIO_s_mem());
	NetworkOut = BIO_new(BIO_s_mem());
	SSL_set_bio(Ssl, NetworkIn, NetworkOut); // Ssl owns both
	SSL_set_accept_state(Ssl);
}

void FTestTlsServer::ReadSocket()
{
	uint8 Buffer[16 * 1024];
	for (;;)
	{
		int32 Read = 0;
		if (!Connection->Recv(Buffer, sizeof(Buffer), Read, ESocketReceiveFlags::None) || Read <= 0)
		{
			break;
		}
		BIO_write(NetworkIn, Buffer, Read);
	}
}

void FTestTlsServer::AdvanceTls()
{
	if (bHandshakeFailed)
	{
		return;
	}
	if (!bHandshakeComplete)
	{
		const int Result = SSL_do_handshake(Ssl);
		if (Result == 1)
		{
			bHandshakeComplete = true;
			NegotiatedVersion = SSL_version(Ssl);
		}
		else
		{
			const int SslError = SSL_get_error(Ssl, Result);
			if (SslError != SSL_ERROR_WANT_READ && SslError != SSL_ERROR_WANT_WRITE)
			{
				bHandshakeFailed = true; // the alert (if any) is still flushed to the client
				Error = FString::Printf(TEXT("handshake failed (SSL_get_error %d): "), SslError) + DescribeOpenSslErrors();
			}
			return;
		}
	}

	// Decrypted request bytes -> the gRPC server; its output -> encrypted.
	uint8 Buffer[16 * 1024];
	for (;;)
	{
		const int Read = SSL_read(Ssl, Buffer, sizeof(Buffer));
		if (Read <= 0)
		{
			ERR_clear_error(); // WANT_READ, or the client's close_notify
			break;
		}
		Pipe->ClientToServer.Write(MakeArrayView(Buffer, Read));
	}
	GrpcServer->Pump();
	for (;;)
	{
		const int32 Out = Pipe->ServerToClient.Read(MakeArrayView(Buffer, (int32)sizeof(Buffer)));
		if (Out <= 0)
		{
			break;
		}
		SSL_write(Ssl, Buffer, Out); // a memory BIO takes everything
	}
}

void FTestTlsServer::FlushToSocket()
{
	uint8 Buffer[16 * 1024];
	for (;;)
	{
		const int Read = BIO_read(NetworkOut, Buffer, sizeof(Buffer));
		if (Read <= 0)
		{
			break;
		}
		SendPending.Append(Buffer, Read);
	}
	while (SendPending.Num() > 0)
	{
		int32 Sent = 0;
		if (!Connection->Send(SendPending.GetData(), SendPending.Num(), Sent) || Sent <= 0)
		{
			break; // would block (or the client closed): retry on the next Step
		}
		SendPending.RemoveAt(0, Sent, EAllowShrinking::No);
	}
}

void FTestTlsServer::CloseConnection()
{
	if (Ssl != nullptr)
	{
		SSL_free(Ssl); // frees both memory BIOs
		Ssl = nullptr;
		NetworkIn = nullptr;
		NetworkOut = nullptr;
	}
	if (Connection != nullptr)
	{
		Connection->Close();
		Subsystem->DestroySocket(Connection);
		Connection = nullptr;
	}
}

} // namespace UE::Grpc::Nghttp2::Test
