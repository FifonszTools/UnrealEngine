// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_TESTS

#include "AESGCMHandlerComponent.h"
#include "PlatformCryptoTypes.h"
#include "Containers/Array.h"
#include "Containers/StaticArray.h"
#include "Tests/TestHarnessAdapter.h"

static const uint8 TestKey[FAESGCMHandlerComponent::KeySizeInBytes] =
{
	0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x00, 0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80, 0x90, 0xA0, 0xB0, 0xC0, 0xD0, 0xE0, 0xF0,
};

static const uint8 TestIV[FAESGCMHandlerComponent::IVSizeInBytes] =
{
	0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA, 0x99, 0x88, 0x77, 0x66, 0x55, 0x44,
};

// Data in TestPlainText is prepared for testing max possible payload size: 1024-16-12 = 996 bytes
// If MAX_PACKET_SIZE value changes, then array sizes will need to be adjusted.

// These bytes are randomly generated. For example, run these two commands in Linux or WSL:
// dd if=/dev/urandom bs=996 count=1 of=input.bin
// hexdump -v  -e '31/1 "0x%02X, " 1/1  " 0x%02X,\n"' input.bin
static const uint8 TestPlainText[MAX_PACKET_SIZE - FAESGCMHandlerComponent::AuthTagSizeInBytes - FAESGCMHandlerComponent::IVSizeInBytes] =
{
	0xC7, 0xE6, 0x8A, 0xA6, 0x05, 0xA6, 0x4B, 0x6C, 0x85, 0x73, 0x37, 0x7B, 0xE7, 0xA6, 0xE0, 0x7F, 0xF2, 0xAC, 0x86, 0x39, 0x65, 0xA2, 0x1C, 0x08, 0x64, 0x2B, 0x97, 0xBB, 0xF3, 0xD0, 0x83, 0xA6,
	0xC7, 0x07, 0x03, 0x5B, 0x0D, 0x82, 0xE3, 0x8B, 0x5E, 0x70, 0xEA, 0x24, 0x33, 0xD9, 0xF1, 0x6D, 0x77, 0xCA, 0xCE, 0x88, 0xB1, 0x38, 0xA5, 0x7B, 0xD8, 0x6C, 0xFA, 0x2F, 0x01, 0xD4, 0xE1, 0xB1,
	0x47, 0x37, 0x2F, 0x70, 0x3D, 0xE0, 0x66, 0x3D, 0x56, 0x2B, 0x9E, 0x40, 0xEA, 0x0A, 0x92, 0x9E, 0x2C, 0xFA, 0x7E, 0xC9, 0x51, 0xD6, 0x59, 0x84, 0x1A, 0x97, 0x1C, 0x97, 0x8E, 0xFA, 0x01, 0xD9,
	0x8A, 0x4A, 0x0C, 0x5E, 0xCC, 0x36, 0x5B, 0x8F, 0x8E, 0xC0, 0x15, 0xDE, 0xB5, 0x0B, 0x38, 0x1C, 0xDD, 0x10, 0x0F, 0xD6, 0xA7, 0xC0, 0x64, 0xEB, 0x82, 0xF5, 0xD0, 0xA3, 0xD2, 0x94, 0xB6, 0x51,
	0x17, 0x7C, 0x7D, 0xF3, 0xD7, 0x2E, 0xF9, 0xE6, 0xAF, 0x52, 0x50, 0x75, 0x84, 0xBC, 0x91, 0x01, 0xA2, 0x6A, 0xC7, 0xB3, 0xD1, 0x88, 0x77, 0x84, 0x8C, 0x99, 0xEC, 0x04, 0x58, 0x99, 0xFE, 0xCF,
	0x1A, 0x09, 0x10, 0xC2, 0xC9, 0xDB, 0x80, 0xA7, 0xE8, 0x40, 0x5D, 0x62, 0x5D, 0x53, 0x11, 0x45, 0xA1, 0xF0, 0x5D, 0x68, 0x69, 0xC1, 0xF2, 0x65, 0xAF, 0xB4, 0x0B, 0xE0, 0xE1, 0x14, 0x67, 0x87,
	0xB4, 0x88, 0x26, 0x0F, 0xC6, 0xDF, 0xED, 0x6B, 0x22, 0x4C, 0xE2, 0xDE, 0xBA, 0x21, 0x19, 0x5C, 0x86, 0xCA, 0x2A, 0x92, 0x90, 0x85, 0xC2, 0xBC, 0x37, 0x4A, 0x3B, 0x8C, 0xA9, 0x39, 0x65, 0x6A,
	0xC0, 0x01, 0x34, 0xEF, 0x32, 0xD7, 0x73, 0xAD, 0x40, 0xCE, 0x6D, 0x44, 0x31, 0x59, 0x89, 0x05, 0xB1, 0x47, 0x58, 0xE8, 0xB7, 0x48, 0xF8, 0x76, 0xBE, 0xFA, 0xD8, 0x3D, 0xF3, 0x98, 0xC8, 0x8A,
	0x46, 0xDA, 0x8E, 0xB1, 0x7B, 0x33, 0xC0, 0xE3, 0x5B, 0x73, 0xB4, 0x9F, 0x81, 0xF9, 0x6D, 0x31, 0x48, 0xC2, 0x9A, 0xE5, 0x56, 0x96, 0x5F, 0x5D, 0xFD, 0x0D, 0x55, 0x6D, 0x67, 0xB0, 0xA2, 0x37,
	0xBD, 0x11, 0x7C, 0x33, 0x70, 0x11, 0x20, 0x96, 0xED, 0x79, 0x58, 0x79, 0x3F, 0x05, 0x37, 0x5F, 0x0E, 0x72, 0xFE, 0x25, 0x78, 0x36, 0xE4, 0x22, 0x3C, 0xE9, 0x34, 0x73, 0x1F, 0xC2, 0x82, 0x60,
	0xE3, 0xB3, 0x20, 0x28, 0xB1, 0x36, 0xF0, 0x26, 0x07, 0x82, 0x22, 0x9D, 0x94, 0xC1, 0x8B, 0xFF, 0xA8, 0x0A, 0xC8, 0xC3, 0x33, 0x68, 0xFB, 0x3E, 0x14, 0x7D, 0x84, 0xB1, 0x43, 0xF7, 0x44, 0x39,
	0x95, 0x71, 0x78, 0x7B, 0xE5, 0x5D, 0x70, 0x27, 0x46, 0xDB, 0x1F, 0xDD, 0x51, 0x60, 0x86, 0x81, 0x03, 0x1E, 0x9D, 0xAB, 0x33, 0xE4, 0x2B, 0x5A, 0xC3, 0x59, 0x2A, 0xB3, 0x12, 0x26, 0x2B, 0x16,
	0xAF, 0x57, 0xA6, 0x5B, 0x17, 0xB0, 0x1D, 0xB4, 0xCF, 0x6A, 0x55, 0xA8, 0xE1, 0xC6, 0x3A, 0xC9, 0x16, 0xBC, 0xE6, 0x1D, 0x1F, 0x55, 0x6A, 0x1F, 0x22, 0xEC, 0x65, 0x69, 0xC6, 0x68, 0x75, 0x54,
	0xDA, 0x49, 0x40, 0xC0, 0x85, 0xAB, 0x9C, 0x5F, 0xF7, 0x60, 0x26, 0x7F, 0x26, 0x42, 0xCB, 0x70, 0xC2, 0x0F, 0x9A, 0x6B, 0x3E, 0x32, 0xF1, 0x8E, 0x5E, 0xAA, 0x12, 0x39, 0x57, 0x70, 0x61, 0x5C,
	0x60, 0x59, 0x1D, 0x14, 0xBB, 0xB1, 0x01, 0xB0, 0x00, 0xA1, 0xDD, 0xD9, 0x5A, 0x8B, 0x86, 0xB1, 0xA5, 0x7E, 0x5D, 0xFD, 0xC6, 0xC5, 0x45, 0x67, 0x34, 0x58, 0x4F, 0x19, 0x09, 0x17, 0x9B, 0xFF,
	0x51, 0xC3, 0x43, 0xD8, 0xD5, 0x73, 0x45, 0x04, 0x10, 0x22, 0xED, 0x0E, 0x0B, 0x34, 0x83, 0x61, 0xA4, 0xD5, 0x30, 0x6B, 0xC0, 0x56, 0xDD, 0x53, 0xAC, 0xB6, 0xBB, 0x52, 0x4F, 0x8F, 0x15, 0x17,
	0x63, 0x0B, 0x66, 0x9F, 0x14, 0x78, 0xBF, 0xDB, 0xEA, 0x35, 0x5B, 0x40, 0xA7, 0x95, 0xCC, 0x30, 0x96, 0x44, 0x8E, 0x31, 0x9D, 0x30, 0x31, 0xD5, 0xC4, 0x72, 0x3B, 0x5C, 0xE1, 0xA6, 0x9E, 0x43,
	0xA8, 0x1B, 0x99, 0x57, 0xF9, 0xFA, 0xA9, 0xF3, 0x10, 0xD7, 0xBD, 0x60, 0x9C, 0x92, 0xAA, 0x06, 0x29, 0x07, 0x40, 0x2F, 0x8E, 0x67, 0x6D, 0xF2, 0xA1, 0x39, 0x73, 0x35, 0x24, 0x00, 0x00, 0xB7,
	0xD4, 0xCB, 0xA2, 0x67, 0x15, 0xA3, 0x70, 0xA5, 0x13, 0x47, 0xA2, 0xD9, 0x40, 0xB3, 0x69, 0xFD, 0x38, 0x2F, 0xC6, 0x15, 0x72, 0x07, 0x1E, 0x5F, 0xE6, 0x48, 0x80, 0xDD, 0x40, 0x16, 0x40, 0xED,
	0x57, 0x3E, 0x73, 0xFB, 0xA6, 0xFD, 0x53, 0xEA, 0x02, 0x72, 0x51, 0xAE, 0x3E, 0x06, 0x5F, 0xD2, 0x03, 0x4C, 0x5C, 0x1E, 0x00, 0x80, 0x21, 0x57, 0xEE, 0x10, 0xD1, 0x41, 0xD4, 0x36, 0x54, 0xB4,
	0x67, 0x58, 0xE2, 0x09, 0xFB, 0xC3, 0x6B, 0x96, 0xD6, 0x01, 0xB1, 0xCA, 0x4B, 0x83, 0x38, 0x15, 0x83, 0x2B, 0xA0, 0x33, 0xAE, 0x2A, 0xD8, 0x99, 0xAE, 0x36, 0x44, 0x61, 0xE3, 0x1A, 0xBE, 0x3B,
	0xB1, 0xFE, 0x26, 0x71, 0x9E, 0xF9, 0xA2, 0x65, 0x29, 0xD3, 0x4E, 0x90, 0xA8, 0x2A, 0x02, 0x6E, 0x2D, 0x88, 0x93, 0x8A, 0xC4, 0x40, 0x97, 0x2B, 0xCB, 0x55, 0x56, 0xC9, 0x52, 0x1E, 0x58, 0x13,
	0x57, 0xAD, 0xE2, 0x20, 0xA3, 0xF2, 0xCA, 0xEA, 0xD9, 0x26, 0x75, 0x11, 0x75, 0xB3, 0xF5, 0xC2, 0x53, 0x24, 0xAE, 0xB5, 0x05, 0xFD, 0xA9, 0xBD, 0xFC, 0x50, 0x7C, 0x68, 0x0E, 0xE7, 0x01, 0x90,
	0x50, 0x37, 0x81, 0x8E, 0x47, 0xFB, 0x4F, 0x88, 0x00, 0xA3, 0xBF, 0xB0, 0xE2, 0x42, 0x85, 0xDF, 0x5E, 0x76, 0xAC, 0x0C, 0xA0, 0x52, 0x49, 0xD1, 0x0D, 0x4B, 0x6E, 0xED, 0x15, 0x21, 0xEE, 0x88,
	0x42, 0x3C, 0x50, 0x9B, 0x34, 0x24, 0xFC, 0xCE, 0xC5, 0xEB, 0x4A, 0xB6, 0x9F, 0xC9, 0xFE, 0x55, 0x7F, 0x06, 0x90, 0x70, 0x1A, 0xB8, 0x2C, 0x0B, 0xB5, 0xD2, 0x9E, 0x11, 0x5D, 0x33, 0x7E, 0x73,
	0xDA, 0x40, 0xD6, 0x81, 0x0B, 0xAC, 0x33, 0xCD, 0xA2, 0xB0, 0x89, 0x04, 0x63, 0xE8, 0x77, 0x51, 0x32, 0x00, 0xC9, 0xEE, 0xCD, 0xB9, 0x29, 0x17, 0xF6, 0x13, 0xD1, 0xED, 0x28, 0xA3, 0x30, 0x63,
	0x13, 0xD6, 0xFC, 0xFB, 0xA5, 0x86, 0x30, 0x3F, 0x4F, 0xBA, 0xEA, 0x0F, 0xB1, 0xA5, 0x59, 0x67, 0x47, 0x2B, 0x2C, 0x54, 0xE5, 0xE8, 0x77, 0xC3, 0xEF, 0x53, 0x6A, 0x01, 0x1F, 0xE7, 0xAA, 0x72,
	0xA2, 0x7B, 0xC3, 0x90, 0xE0, 0x63, 0xE1, 0xB8, 0xCB, 0x7C, 0x94, 0xE3, 0xA4, 0x3D, 0x07, 0xAF, 0x1B, 0xF4, 0x53, 0xC0, 0x84, 0x82, 0x32, 0x60, 0x1E, 0xEB, 0x6E, 0x8B, 0x6E, 0xAE, 0xCD, 0x27,
	0x00, 0xE9, 0x29, 0x45, 0x77, 0xE8, 0xD3, 0x1F, 0x3C, 0xB8, 0x77, 0x2D, 0x10, 0xD3, 0x66, 0xC8, 0x4F, 0x92, 0x0D, 0xA3, 0x0D, 0xED, 0x67, 0x6C, 0x57, 0xAD, 0x67, 0x1B, 0x9E, 0xB7, 0x9A, 0x6B,
	0x01, 0x01, 0x73, 0xB1, 0x1F, 0x8C, 0xC3, 0xB3, 0x20, 0xE2, 0xDC, 0x25, 0x30, 0x29, 0x46, 0x92, 0x7B, 0x1A, 0xEF, 0xE7, 0x1A, 0x72, 0x84, 0x0F, 0x42, 0x57, 0x9E, 0x6D, 0x36, 0x22, 0x7A, 0x9C,
	0x7B, 0x2D, 0x62, 0x7A, 0xDA, 0x6C, 0x88, 0xE2, 0x4F, 0xBF, 0xA0, 0xDD, 0xD3, 0x7F, 0x05, 0xEF, 0xDC, 0x55, 0x01, 0xEF, 0x9F, 0xA9, 0x07, 0x41, 0x8F, 0x18, 0x36, 0x62, 0xB8, 0xF6, 0xD4, 0xF2,
	0x8E, 0xFC, 0x7C, 0xC7,
};

// TestCipherText and TestAuthTag arrays are generated with following program that uses OpenSSL
#if 0

#include <assert.h>
#include <openssl/evp.h>

typedef unsigned char uint8;

// ... put TestKey, TestIV, TestPlainText arrays here

int main()
{
	EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
	int ok = EVP_EncryptInit_ex(ctx, EVP_aes_256_gcm(), NULL, TestKey, TestIV);
	assert(ok);

	uint8 ciphertext[996];
	int nciphertext = sizeof(ciphertext);

	ok = EVP_EncryptUpdate(ctx, ciphertext, &nciphertext, TestPlainText, sizeof(TestPlainText));
	assert(ok);
	assert(nciphertext == sizeof(ciphertext));

	int nfinalize;
	ok = EVP_EncryptFinal_ex(ctx, ciphertext + nciphertext, &nfinalize);
	assert(ok);
	assert(nfinalize == 0);

	printf("static const uint8 TestCipherText[sizeof(TestPlainText)] =\n{\n");
	for (int i = 0; i < sizeof(ciphertext); i++)
	{
		printf("%s", i % 32 ? "" : "\t");
		printf("0x%02hhX,", ciphertext[i]);
		printf("%s", (i + 1) % 32 ? " " : "\n");
	}
	printf("\n};\n");

	uint8 auth[16];
	ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, sizeof(auth), auth);
	assert(ok);

	printf("const uint8 TestAuthTag[FAESGCMHandlerComponent::AuthTagSizeInBytes] =\n{\n\t");
	for (int i = 0; i < sizeof(auth); i++)
	{
		printf("0x%02hhX,", auth[i]);
		printf("%s", i == 15 ? "\n" : " ");
	}

	printf("};\n");
}

#endif

static const uint8 TestCipherText[sizeof(TestPlainText)] =
{
	0x9A, 0x8B, 0xC3, 0xC1, 0xCD, 0xDA, 0xE9, 0xCF, 0xD2, 0xFA, 0xA7, 0x9A, 0xCF, 0x6B, 0x57, 0x4F, 0x40, 0x01, 0xDB, 0x8C, 0x19, 0x16, 0xC1, 0x4B, 0x7D, 0x95, 0xE6, 0x3C, 0x2D, 0x6A, 0x21, 0x22,
	0x80, 0x6F, 0x60, 0x84, 0x2B, 0x71, 0x74, 0x9C, 0x58, 0x12, 0xCA, 0xB9, 0x99, 0xB4, 0xAA, 0x57, 0xAE, 0xD2, 0xC9, 0x70, 0xA7, 0xC7, 0xDF, 0x3B, 0x95, 0x00, 0x72, 0x31, 0xD0, 0x84, 0xAC, 0xF4,
	0xC2, 0xC1, 0x14, 0x98, 0x69, 0x6F, 0xAC, 0xF7, 0x42, 0x7C, 0xF1, 0xD3, 0xC7, 0xF2, 0xFC, 0x0A, 0x0B, 0x3C, 0x32, 0x1D, 0x3F, 0xC8, 0xEF, 0x64, 0x22, 0xEB, 0x62, 0x40, 0xFB, 0x45, 0xBE, 0xFD,
	0xAE, 0x50, 0x5C, 0xF8, 0xE5, 0xE3, 0xB4, 0x8E, 0x6F, 0x35, 0xE7, 0x73, 0x47, 0x95, 0xAA, 0xBB, 0xE5, 0x7D, 0x44, 0xC9, 0xD1, 0xFD, 0x14, 0x30, 0x6F, 0x8F, 0xA7, 0x4F, 0x64, 0xB3, 0xBF, 0xDA,
	0xEC, 0x0E, 0xF6, 0x2D, 0x5F, 0x4A, 0x13, 0x61, 0x95, 0xD8, 0x63, 0x8E, 0xC0, 0x81, 0xD0, 0x33, 0x01, 0xD3, 0x91, 0xCB, 0x3A, 0x05, 0x5A, 0x04, 0xF0, 0xA3, 0x69, 0x5B, 0xD9, 0x54, 0x99, 0x36,
	0x9B, 0x86, 0x34, 0xDD, 0x24, 0x92, 0xB8, 0xDE, 0x59, 0x98, 0x39, 0x38, 0x16, 0xE4, 0xC8, 0x6B, 0xF4, 0xBD, 0x9F, 0x7E, 0xC7, 0x52, 0xBF, 0x2E, 0x6A, 0x0C, 0x99, 0xC4, 0xB7, 0xE0, 0x9A, 0x95,
	0xF8, 0x32, 0x39, 0xC0, 0x5D, 0x1A, 0x62, 0xD9, 0xA3, 0x6D, 0x40, 0xA6, 0x9C, 0x03, 0xB7, 0x94, 0x31, 0x3E, 0x9C, 0x33, 0x6A, 0x58, 0xAF, 0x6D, 0x03, 0x6C, 0x26, 0xAC, 0x83, 0x51, 0x6B, 0x31,
	0xC1, 0x82, 0x97, 0x96, 0x4D, 0x1B, 0x4E, 0x75, 0xCD, 0x48, 0x75, 0x82, 0x7F, 0x2F, 0xA0, 0xCD, 0xCF, 0x88, 0x6F, 0x2C, 0x13, 0xC2, 0xA7, 0x94, 0x19, 0xB4, 0xA8, 0x2B, 0x07, 0xF8, 0x8A, 0xF4,
	0x26, 0x3F, 0xA4, 0xBE, 0x2A, 0xC6, 0xDA, 0x2D, 0xB5, 0x8F, 0xA1, 0x52, 0xF9, 0x57, 0x3A, 0xAE, 0xE4, 0x0E, 0x22, 0x41, 0x48, 0x2F, 0x17, 0xD3, 0x97, 0xAA, 0xB2, 0x49, 0xC8, 0x38, 0xD8, 0x60,
	0x19, 0x40, 0x55, 0xF5, 0x62, 0x96, 0xC8, 0x58, 0x3D, 0x99, 0x8E, 0x23, 0xCE, 0x85, 0xFD, 0x97, 0x9A, 0x2B, 0x63, 0xFC, 0xAE, 0x68, 0xC4, 0x98, 0x41, 0x2C, 0xED, 0xC0, 0x24, 0x5F, 0xA9, 0x74,
	0x88, 0xCC, 0xE2, 0xC4, 0x56, 0x28, 0xE0, 0x98, 0xB4, 0x48, 0xB1, 0x61, 0x07, 0x39, 0xBD, 0x26, 0xC6, 0x3A, 0x97, 0xE8, 0x26, 0x55, 0x16, 0xF2, 0x55, 0xAF, 0xBB, 0x9D, 0x7C, 0xE0, 0x5C, 0x03,
	0x83, 0xC7, 0x0C, 0xC8, 0x29, 0x38, 0xF0, 0xB9, 0xC6, 0xC0, 0x6B, 0x6D, 0x31, 0x4C, 0xAE, 0xA5, 0x66, 0xF4, 0x6F, 0xCB, 0x77, 0x4A, 0xF0, 0xDE, 0x9C, 0xEB, 0xB9, 0xDA, 0xDC, 0x04, 0x81, 0xF4,
	0x84, 0xAA, 0x40, 0xE1, 0x64, 0x90, 0x6C, 0x85, 0x81, 0xBD, 0xAE, 0x49, 0x73, 0x17, 0x0B, 0x1A, 0x8C, 0x4E, 0x42, 0xB6, 0x11, 0x1A, 0x5A, 0x55, 0x4F, 0xFB, 0x2A, 0x3C, 0x26, 0x7D, 0x7F, 0x6F,
	0xD1, 0x1E, 0x75, 0x98, 0xBB, 0xD9, 0xD4, 0x41, 0xC2, 0xB9, 0x01, 0x9E, 0x6A, 0xD7, 0xE7, 0x51, 0x1F, 0x6D, 0xD5, 0x55, 0x1B, 0x5F, 0x3C, 0x13, 0xEA, 0xB3, 0xC4, 0xAE, 0x20, 0xC8, 0x50, 0xBF,
	0x86, 0x3F, 0xF8, 0x1D, 0x39, 0x4D, 0x67, 0x99, 0x12, 0x62, 0x96, 0xBB, 0x8A, 0x05, 0x04, 0x43, 0x5C, 0x56, 0xF5, 0xCF, 0x39, 0x81, 0xDB, 0xA6, 0x9B, 0x2F, 0x93, 0x0F, 0xFA, 0x31, 0x31, 0x7D,
	0x6C, 0xC8, 0x8D, 0xA0, 0x22, 0xD4, 0x94, 0x26, 0x80, 0x98, 0xB0, 0xD9, 0xAA, 0xDB, 0x76, 0xB5, 0xED, 0x5C, 0x79, 0x7C, 0x35, 0xE5, 0x9A, 0xD3, 0x02, 0xD0, 0x6C, 0x53, 0x62, 0x6E, 0xEC, 0xDE,
	0x1F, 0x93, 0x66, 0x3E, 0xD1, 0x82, 0xD9, 0x21, 0x39, 0x99, 0x93, 0x55, 0xE7, 0x0C, 0x1C, 0x8A, 0x46, 0x58, 0x38, 0x13, 0x71, 0x68, 0x14, 0x7C, 0xD0, 0x07, 0xBC, 0x11, 0x87, 0x90, 0x86, 0x08,
	0x33, 0x22, 0xB3, 0x2A, 0x7C, 0x04, 0xEE, 0x25, 0xF5, 0x83, 0x60, 0x13, 0xE5, 0xC2, 0x64, 0x48, 0x90, 0x2F, 0x4A, 0xD4, 0x8D, 0x3B, 0x99, 0x12, 0xBA, 0x3A, 0x74, 0x83, 0xED, 0x69, 0x27, 0xA8,
	0x48, 0x45, 0x94, 0xB3, 0xE0, 0x2A, 0x18, 0x12, 0xDD, 0x4C, 0xF5, 0x25, 0xD7, 0x28, 0x4E, 0x07, 0xEA, 0x99, 0x1E, 0x51, 0xD9, 0x3E, 0x6E, 0x28, 0x77, 0x47, 0x84, 0x81, 0x30, 0x0E, 0xF9, 0xF8,
	0xF2, 0x79, 0xBA, 0xDA, 0xB0, 0x09, 0xDA, 0x38, 0xE5, 0x4C, 0xB0, 0xB9, 0x27, 0x76, 0x6E, 0x61, 0x75, 0x3E, 0x78, 0xCD, 0x70, 0x1C, 0x1D, 0xFD, 0x5E, 0x14, 0x38, 0x4A, 0x8B, 0x6A, 0xC8, 0x51,
	0xD2, 0xDB, 0x76, 0x6C, 0xA3, 0x30, 0xB0, 0xDA, 0xFC, 0x16, 0xF8, 0xEC, 0x65, 0xD5, 0x68, 0xAB, 0xF9, 0x29, 0x97, 0x09, 0x4A, 0x51, 0x27, 0xC5, 0x43, 0x6E, 0xF3, 0x20, 0x7B, 0xA7, 0x91, 0xDC,
	0xBA, 0x4D, 0x81, 0x5D, 0xE7, 0xFD, 0xD3, 0xBD, 0xB3, 0x45, 0xC2, 0x72, 0x16, 0x54, 0x72, 0x4C, 0x82, 0xEA, 0x7E, 0xE0, 0xED, 0x07, 0xFF, 0x24, 0xC6, 0x26, 0x43, 0x29, 0xCB, 0x23, 0x28, 0x58,
	0xDD, 0x67, 0x68, 0x70, 0xAA, 0xA2, 0xB5, 0xA3, 0xC9, 0x93, 0xFB, 0x57, 0x1B, 0x03, 0x73, 0x74, 0x05, 0x62, 0xCE, 0x5C, 0x7D, 0x60, 0xB0, 0xD6, 0x63, 0xBB, 0x26, 0xD6, 0x39, 0x23, 0xA7, 0xAB,
	0xB8, 0xE5, 0xF2, 0x9F, 0x96, 0x39, 0xBF, 0xFA, 0xA6, 0x04, 0xF9, 0xDE, 0x05, 0x1C, 0x16, 0x2F, 0x3D, 0x85, 0xC7, 0x99, 0xA1, 0x2A, 0xFA, 0x1C, 0x55, 0x9D, 0x7B, 0x86, 0xDB, 0x6E, 0x58, 0xB1,
	0x85, 0xD1, 0x33, 0x17, 0x9D, 0x8A, 0x7C, 0x4F, 0xFA, 0x79, 0x83, 0x19, 0x73, 0x68, 0x5F, 0xB6, 0x64, 0x4C, 0xA3, 0x6F, 0x37, 0xB2, 0x75, 0x6E, 0xB6, 0x88, 0x14, 0x2E, 0x8A, 0x76, 0xAD, 0x37,
	0xFD, 0x16, 0xEE, 0x85, 0x83, 0xD6, 0x91, 0x25, 0x99, 0x36, 0xA7, 0x68, 0x51, 0x16, 0x02, 0x8A, 0x42, 0xA5, 0x3D, 0xE9, 0xBA, 0xE2, 0xAA, 0xFA, 0x1F, 0x42, 0xEA, 0x7D, 0x72, 0x85, 0xDA, 0xBF,
	0xEB, 0x49, 0x33, 0xFA, 0x75, 0x1E, 0x4F, 0xDA, 0xB6, 0x2B, 0x4D, 0xB8, 0x7A, 0xC3, 0x43, 0x6B, 0x4D, 0x79, 0xF3, 0x02, 0x4B, 0x37, 0xBE, 0x79, 0x36, 0x28, 0xB6, 0x1F, 0xA7, 0xAC, 0x5D, 0x27,
	0x2F, 0x68, 0xA4, 0xDA, 0x6B, 0xDF, 0x93, 0x01, 0x10, 0x88, 0x42, 0xB2, 0x6A, 0x1B, 0xFD, 0xFE, 0x52, 0x83, 0x9E, 0x6E, 0xEF, 0xD5, 0x62, 0xB8, 0x10, 0xFF, 0x7B, 0x16, 0xB4, 0xBC, 0x6C, 0x72,
	0x92, 0x6E, 0x80, 0x29, 0xA0, 0x57, 0xA4, 0x52, 0x38, 0x64, 0x50, 0xF8, 0x66, 0x67, 0xD4, 0x4F, 0x48, 0xD7, 0x82, 0x92, 0xFC, 0xCF, 0x2A, 0xCD, 0x2C, 0xFA, 0x8B, 0xF5, 0x87, 0x5C, 0x85, 0xC3,
	0x15, 0xD8, 0xA0, 0x46, 0x21, 0x01, 0x25, 0x45, 0xB3, 0x6A, 0xF4, 0x61, 0x71, 0x61, 0x93, 0x6B, 0xB5, 0xBC, 0x5A, 0x9B, 0xFA, 0xD8, 0x05, 0x0D, 0xFD, 0x6D, 0xC8, 0x69, 0xA8, 0x98, 0xA4, 0x98,
	0xC3, 0x3D, 0x72, 0x2E, 0x04, 0x48, 0xEB, 0x88, 0xB3, 0x61, 0x22, 0x9C, 0xD4, 0x6D, 0x0B, 0x2F, 0x45, 0x68, 0xA4, 0xC3, 0x11, 0x3B, 0xB0, 0x28, 0xD0, 0x5C, 0xD1, 0xDE, 0x44, 0x3B, 0xFA, 0x9E,
	0x97, 0x8A, 0xB6, 0x79,
};

static const uint8 TestAuthTag[FAESGCMHandlerComponent::AuthTagSizeInBytes] =
{
	0xC8, 0xE1, 0x84, 0xCC, 0xC5, 0xDA, 0x7F, 0xBA, 0x17, 0x14, 0x8B, 0xFB, 0x22, 0x5D, 0x79, 0x35,
};

// This class is here so it can be marked as "friend" in FAESGCMHandlerComponent class, so we can access OutIV/Encrypt/Decrypt private members
class FAESGCMHandlerComponentTests
{
public:
	FAESGCMHandlerComponent Component;

	static void SetLayout(FAESGCMHandlerComponent& Target, int32 CounterBits, int32 TagBytes)
	{
		Target.CompactCounterBits = CounterBits;
		Target.AuthTagBytes = TagBytes;
	}

	FAESGCMHandlerComponentTests()
	{
		SetLayout(Component, 0, FAESGCMHandlerComponent::AuthTagSizeInBytes);

		// Make sure max packet plaintext size + overhead (IV + AuthTag) fits into exactly MAX_PACKET_SIZE
		REQUIRE(Component.GetReservedPacketBits() == 8 * (sizeof(TestIV) + sizeof(TestAuthTag)));
		REQUIRE(sizeof(TestIV) + sizeof(TestAuthTag) + sizeof(TestCipherText) == MAX_PACKET_SIZE);

		// Key Setup
		{
			TArray<uint8> Key{ TestKey, sizeof(TestKey) };
			FEncryptionData EncryptionData = { Key };

			Component.SetEncryptionData(EncryptionData);
			Component.EnableEncryption();
		}
	}

	// call Encrypt method directly, it should support exactly N->N byte encryption
	void EncryptTest()
	{
		uint8 CipherText[sizeof(TestCipherText)] = { 0 };
		uint8 AuthTag[sizeof(TestAuthTag)] = { 0 };

		EPlatformCryptoResult Result = Component.Encrypt(CipherText, TestPlainText, TestIV, AuthTag);

		REQUIRE(Result == EPlatformCryptoResult::Success);
		REQUIRE(FMemory::Memcmp(CipherText, TestCipherText, sizeof(TestCipherText)) == 0);
		REQUIRE(FMemory::Memcmp(AuthTag, TestAuthTag, sizeof(TestAuthTag)) == 0);
	}

	// Call Decrypt method directly, it should support exactly N->N byte decryption
	void DecryptTest()
	{
		uint8 PlainText[sizeof(TestPlainText)] = { 0 };

		EPlatformCryptoResult Result = Component.Decrypt(PlainText, TestCipherText, TestIV, TestAuthTag);

		REQUIRE(Result == EPlatformCryptoResult::Success);
		REQUIRE(FMemory::Memcmp(PlainText, TestPlainText, sizeof(TestPlainText)) == 0);
	}

	// Decryption for incoming packets
	void IncomingTest()
	{
		TStaticArray<uint8, MAX_PACKET_SIZE> Bytes;

		// Prepare encrypted packet payload = IV || Auth || CipherText
		{
			uint8_t* DataPtr = Bytes.GetData();

			FMemory::Memcpy(DataPtr, TestIV, sizeof(TestIV));
			DataPtr += sizeof(TestIV);

			FMemory::Memcpy(DataPtr, TestAuthTag, sizeof(TestAuthTag));
			DataPtr += sizeof(TestAuthTag);

			FMemory::Memcpy(DataPtr, TestCipherText, sizeof(TestCipherText));
			DataPtr += sizeof(TestCipherText);

			// Encrypted packet uses max possible packet size
			REQUIRE(DataPtr - Bytes.GetData() == MAX_PACKET_SIZE);
		}

		FBitReader Packet{ Bytes.GetData(), 8 * Bytes.Num() };

		// Pass packet to decryption
		{
			TSharedPtr<const FInternetAddr> Address;
			FInPacketTraits Traits;
			FIncomingPacketRef PacketRef = { Packet, Address, Traits };

			Component.Incoming(PacketRef);
		}

		// Verify that decrypted packet matches TestPlainText array
		REQUIRE(Packet.GetPosBits() == 0);
		REQUIRE(Packet.GetNumBytes() == sizeof(TestPlainText));
		REQUIRE(FMemory::Memcmp(Packet.GetData(), TestPlainText, sizeof(TestPlainText)) == 0);
	}

	// Encryption for outgoing packets
	void OutgoingTest()
	{
		// Set IV to known value (otherwise random IV will be used)
		FMemory::Memcpy(Component.OutIV.GetData(), TestIV, sizeof(TestIV));
		Component.OutIV[1] -= 1; // Outgoing method will do +1 on this byte to increment IV

		FBitWriter Packet { 8 * MAX_PACKET_SIZE, false };

		// Input data is just TestPlainText array
		FMemory::Memcpy(Packet.GetData(), TestPlainText, sizeof(TestPlainText));
		Packet.SetNumBits(8 * sizeof(TestPlainText));
		
		// Pass packet to encryption
		{
			FOutPacketTraits Traits;
			Component.Outgoing(Packet, Traits);
		}

		// Verify that encrypted packet fits exactly into MAX_PACKET_SIZE
		REQUIRE(Packet.GetNumBits() == 8 * MAX_PACKET_SIZE);

		// Verify encrypted packet payload = IV || Auth || CipherText

		const uint8* OutIV = Packet.GetData();
		const uint8* OutAuthTag = OutIV + sizeof(TestIV);
		const uint8* OutCipherText = OutAuthTag + sizeof(TestAuthTag);

		REQUIRE(FMemory::Memcmp(OutIV, TestIV, sizeof(TestIV)) == 0);
		REQUIRE(FMemory::Memcmp(OutAuthTag, TestAuthTag, sizeof(TestAuthTag)) == 0);
		REQUIRE(FMemory::Memcmp(OutCipherText, TestCipherText, sizeof(TestCipherText)) == 0);
	}

	// Compact layout: a sender and a receiver component with the same key
	struct FCompactPair
	{
		TUniquePtr<FAESGCMHandlerComponent> Sender;
		TUniquePtr<FAESGCMHandlerComponent> Receiver;

		FCompactPair(int32 CounterBits, bool bExpireInitialTimeWindow = true, int32 SenderTagBytes = FAESGCMHandlerComponent::AuthTagSizeInBytes, int32 ReceiverTagBytes = -1)
		{
			const int32 EffectiveReceiverTagBytes = ReceiverTagBytes >= 0 ? ReceiverTagBytes : SenderTagBytes;
			Sender = MakeUnique<FAESGCMHandlerComponent>();
			Receiver = MakeUnique<FAESGCMHandlerComponent>();
			Sender->CompactCounterBits = CounterBits;
			Receiver->CompactCounterBits = CounterBits;
			Sender->AuthTagBytes = SenderTagBytes;
			Receiver->AuthTagBytes = EffectiveReceiverTagBytes;

			REQUIRE(Sender->GetReservedPacketBits() == 7 + 2 + 8 * (sizeof(TestIV) + SenderTagBytes));

			TArray<uint8> Key{ TestKey, sizeof(TestKey) };
			FEncryptionData EncryptionData = { Key };
			Sender->SetEncryptionData(EncryptionData);
			Receiver->SetEncryptionData(EncryptionData);
			if (bExpireInitialTimeWindow)
			{
				Sender->KeySetTimeSeconds = 0.0;
				Receiver->KeySetTimeSeconds = 0.0;
			}
			Sender->EnableEncryption();
			Receiver->EnableEncryption();
		}

		// Packet number Index sends PayloadBytes bytes of TestPlainText. Payloads stay at most 300 bytes.
		static const uint8* Payload(int32 Index)
		{
			return TestPlainText + Index % (static_cast<int32>(sizeof(TestPlainText)) - 300);
		}

		FBitWriter Send(int32 Index, int32 PayloadBytes)
		{
			FBitWriter Packet{ 8 * MAX_PACKET_SIZE, false };
			FMemory::Memcpy(Packet.GetData(), Payload(Index), PayloadBytes);
			Packet.SetNumBits(8 * PayloadBytes);

			FOutPacketTraits Traits;
			Sender->Outgoing(Packet, Traits);
			CHECK(!Packet.IsError());
			return Packet;
		}

		// Returns true if the packet decrypted to the expected payload, false if it was ignored or wrong. Errors also fail the test.
		// Uses CHECK, because REQUIRE can only be used in functions without a return value.
		bool Receive(const FBitWriter& Packet, int32 Index, int32 PayloadBytes)
		{
			TArray<uint8> Bytes(Packet.GetData(), static_cast<int32>(Packet.GetNumBytes()));
			FBitReader Reader{ Bytes.GetData(), Packet.GetNumBits() };
			TSharedPtr<const FInternetAddr> Address;
			FInPacketTraits Traits;
			FIncomingPacketRef PacketRef = { Reader, Address, Traits };

			Receiver->Incoming(PacketRef);

			CHECK(!Reader.IsError());
			if (Reader.IsError() || Reader.GetNumBits() == 0)
			{
				return false;
			}

			const bool bMatches = Reader.GetPosBits() == 0 && Reader.GetNumBytes() == PayloadBytes
				&& FMemory::Memcmp(Reader.GetData(), Payload(Index), PayloadBytes) == 0;
			CHECK(bMatches);
			return bMatches;
		}
	};

	static int32 PayloadSize(int32 Index)
	{
		return 1 + (Index * 37) % 300;
	}

	static int64 ExpectedBits(int32 CounterBits, bool bFullIV, int32 PayloadBytes, int32 TagBytes = sizeof(TestAuthTag))
	{
		return 2 + (bFullIV ? 8 * sizeof(TestIV) : CounterBits) + 8 * TagBytes + 8 * PayloadBytes;
	}

	// In order delivery: the first packets carry the full IV, then only the counter bits, plus a full IV every quarter window
	static void CompactRoundTripTest(int32 CounterBits, int32 TagBytes = sizeof(TestAuthTag))
	{
		FCompactPair Pair(CounterBits, true, TagBytes);
		const int32 FullIVInterval = 1 << (CounterBits - 2);

		for (int32 i = 0; i < 3 * FullIVInterval; i++)
		{
			const int32 Size = PayloadSize(i);
			const int32 PacketNumber = i + 1;
			const bool bFullIV = PacketNumber <= 32 || PacketNumber % FullIVInterval == 0;

			FBitWriter Packet = Pair.Send(i, Size);
			REQUIRE(Packet.GetNumBits() == ExpectedBits(CounterBits, bFullIV, Size, TagBytes));
			REQUIRE(Pair.Receive(Packet, i, Size));
		}
	}

	// Losing all initial full IVs: compact packets are ignored until the next periodic full IV
	static void CompactLostFullIVTest()
	{
		const int32 CounterBits = 10;
		FCompactPair Pair(CounterBits);
		const int32 FullIVInterval = 1 << (CounterBits - 2);

		for (int32 i = 0; i < 3 * FullIVInterval; i++)
		{
			const int32 Size = PayloadSize(i);
			FBitWriter Packet = Pair.Send(i, Size);
			const int32 PacketNumber = i + 1;

			if (PacketNumber <= 32)
			{
				continue;
			}

			const bool bReceived = Pair.Receive(Packet, i, Size);
			REQUIRE(bReceived == (PacketNumber >= FullIVInterval));
		}
	}

	// Reordering within half a window, and gaps of more than half a window
	static void CompactReorderAndGapTest()
	{
		const int32 CounterBits = 10;
		FCompactPair Pair(CounterBits);
		const int32 HalfWindow = 1 << (CounterBits - 1);

		// Deliver the first full IV packets in order
		int32 Index = 0;
		for (; Index < 32; Index++)
		{
			REQUIRE(Pair.Receive(Pair.Send(Index, PayloadSize(Index)), Index, PayloadSize(Index)));
		}

		// Blocks of 20 packets delivered in reverse order
		for (int32 Block = 0; Block < 4; Block++)
		{
			TArray<FBitWriter> Packets;
			for (int32 i = 0; i < 20; i++)
			{
				Packets.Add(Pair.Send(Index + i, PayloadSize(Index + i)));
			}
			for (int32 i = 19; i >= 0; i--)
			{
				REQUIRE(Pair.Receive(Packets[i], Index + i, PayloadSize(Index + i)));
			}
			Index += 20;
		}

		// Lose more than half a window of packets in a row, avoiding the periodic full IVs
		while ((Index + 1) % HalfWindow != 1)
		{
			REQUIRE(Pair.Receive(Pair.Send(Index, PayloadSize(Index)), Index, PayloadSize(Index)));
			Index++;
		}
		// The periodic full IV in this gap is lost too, so the next compact packet depends on the neighboring window retry
		for (int32 i = 0; i < HalfWindow + HalfWindow / 2; i++)
		{
			Pair.Send(Index, PayloadSize(Index));
			Index++;
		}
		const int32 Size = PayloadSize(Index);
		FBitWriter AfterGap = Pair.Send(Index, Size);
		REQUIRE(AfterGap.GetNumBits() == ExpectedBits(CounterBits, false, Size));
		REQUIRE(Pair.Receive(AfterGap, Index, Size));
	}

	// The counter wraps from 2^64-1 to 0
	static void CompactCounterWrapTest()
	{
		const int32 CounterBits = 11;
		FCompactPair Pair(CounterBits);

		// Next packet uses counter 2^64 - 40, so the counter wraps after the initial full IV packets
		FPlatformMemory::WriteUnaligned(Pair.Sender->OutIV.GetData() + 1, INTEL_ORDER64(~uint64(0) - 40));

		for (int32 i = 0; i < 100; i++)
		{
			REQUIRE(Pair.Receive(Pair.Send(i, PayloadSize(i)), i, PayloadSize(i)));
		}
	}

	// A modified compact packet fails authentication and does not change the receiver state
	static void CompactTamperTest()
	{
		const int32 CounterBits = 11;
		FCompactPair Pair(CounterBits);

		int32 Index = 0;
		for (; Index < 40; Index++)
		{
			REQUIRE(Pair.Receive(Pair.Send(Index, PayloadSize(Index)), Index, PayloadSize(Index)));
		}

		const uint64 CounterBefore = Pair.Receiver->InCounter;
		FBitWriter Packet = Pair.Send(Index, 100);
		Packet.GetData()[Packet.GetNumBytes() - 1] ^= 0x01;

		TArray<uint8> Bytes(Packet.GetData(), static_cast<int32>(Packet.GetNumBytes()));
		FBitReader Reader{ Bytes.GetData(), Packet.GetNumBits() };
		TSharedPtr<const FInternetAddr> Address;
		FInPacketTraits Traits;
		FIncomingPacketRef PacketRef = { Reader, Address, Traits };
		Pair.Receiver->Incoming(PacketRef);

		REQUIRE(Reader.IsError());
		REQUIRE(Traits.ExtendedError.IsValid());
		REQUIRE(Traits.ExtendedError->HasChainResult(EAESGCMNetResult::AESDecryptionFailed));
		REQUIRE(Pair.Receiver->InCounter == CounterBefore);

		Index++;
		REQUIRE(Pair.Receive(Pair.Send(Index, PayloadSize(Index)), Index, PayloadSize(Index)));
	}

	// A packet that uses the whole budget left by GetReservedPacketBits, with a bit count that is not a whole number of bytes,
	// still fits into MAX_PACKET_SIZE after the plaintext is padded to whole bytes, also when it carries the full IV
	static void CompactNearLimitTest(int32 TagBytes = sizeof(TestAuthTag))
	{
		FCompactPair Pair(11, true, TagBytes);
		const int64 PlainTextBits = 8 * MAX_PACKET_SIZE - Pair.Sender->GetReservedPacketBits();
		REQUIRE(PlainTextBits % 8 != 0);

		for (int32 i = 0; i < 40; i++)
		{
			FBitWriter Packet{ 8 * MAX_PACKET_SIZE, false };
			FMemory::Memcpy(Packet.GetData(), TestPlainText, sizeof(TestPlainText));
			Packet.SetNumBits(PlainTextBits);

			FOutPacketTraits Traits;
			Pair.Sender->Outgoing(Packet, Traits);
			REQUIRE(!Packet.IsError());
			REQUIRE(Packet.GetNumBits() <= 8 * MAX_PACKET_SIZE);
		}
	}

	// Unencrypted packets carry a single flag bit before the payload bits
	static void CompactUnencryptedTest()
	{
		FCompactPair Pair(11);
		Pair.Sender->DisableEncryption();
		Pair.Receiver->DisableEncryption();

		FBitWriter Packet{ 8 * MAX_PACKET_SIZE, false };
		FMemory::Memcpy(Packet.GetData(), TestPlainText, 4);
		Packet.SetNumBits(29);

		FOutPacketTraits OutTraits;
		Pair.Sender->Outgoing(Packet, OutTraits);
		REQUIRE(Packet.GetNumBits() == 30);

		TArray<uint8> Bytes(Packet.GetData(), static_cast<int32>(Packet.GetNumBytes()));
		FBitReader Reader{ Bytes.GetData(), Packet.GetNumBits() };
		TSharedPtr<const FInternetAddr> Address;
		FInPacketTraits Traits;
		FIncomingPacketRef PacketRef = { Reader, Address, Traits };
		Pair.Receiver->Incoming(PacketRef);

		REQUIRE(!Reader.IsError());
		REQUIRE(Reader.GetPosBits() == 1);
		uint8 Payload[4] = { 0 };
		Reader.SerializeBits(Payload, 29);
		REQUIRE(FMemory::Memcmp(Payload, TestPlainText, 3) == 0);
		REQUIRE((Payload[3] & 0x1F) == (TestPlainText[3] & 0x1F));
	}

	static void FeedAndExpectError(FAESGCMHandlerComponent& Target, const FBitWriter& Packet, EAESGCMNetResult ExpectedError)
	{
		TArray<uint8> Bytes(Packet.GetData(), static_cast<int32>(Packet.GetNumBytes()));
		FBitReader Reader{ Bytes.GetData(), Packet.GetNumBits() };
		TSharedPtr<const FInternetAddr> Address;
		FInPacketTraits Traits;
		FIncomingPacketRef PacketRef = { Reader, Address, Traits };
		Target.Incoming(PacketRef);

		REQUIRE(Reader.IsError());
		REQUIRE(Traits.ExtendedError.IsValid());
		REQUIRE(Traits.ExtendedError->HasChainResult(ExpectedError));
	}

	// Reflected full-IV packet from this side must not poison the receiver base before or after the peer establishes its base
	static void CompactReflectionAttackTest()
	{
		FCompactPair Pair(11);

		// Capture Sender's own first full-IV packet and reflect it back into Sender BEFORE Sender receives anything from Receiver
		FBitWriter ReflectedBefore = Pair.Send(0, 64);
		FeedAndExpectError(*Pair.Sender, ReflectedBefore, EAESGCMNetResult::AESDecryptionFailed);
		REQUIRE(!Pair.Sender->bHasInIV);

		// Receiver sends genuine packets to Sender (establishing Receiver's base on Sender)
		auto SendFromReceiver = [&Pair](int32 Index, int32 Size)
		{
			FBitWriter Packet{ 8 * MAX_PACKET_SIZE, false };
			FMemory::Memcpy(Packet.GetData(), FCompactPair::Payload(Index), Size);
			Packet.SetNumBits(8 * Size);
			FOutPacketTraits Traits;
			Pair.Receiver->Outgoing(Packet, Traits);
			CHECK(!Packet.IsError());
			return Packet;
		};
		auto ReceiveOnSender = [&Pair](const FBitWriter& Packet, int32 Index, int32 Size)
		{
			TArray<uint8> Bytes(Packet.GetData(), static_cast<int32>(Packet.GetNumBytes()));
			FBitReader Reader{ Bytes.GetData(), Packet.GetNumBits() };
			TSharedPtr<const FInternetAddr> Address;
			FInPacketTraits Traits;
			FIncomingPacketRef PacketRef = { Reader, Address, Traits };
			Pair.Sender->Incoming(PacketRef);
			CHECK(!Reader.IsError());
			return !Reader.IsError() && Reader.GetNumBytes() == Size && FMemory::Memcmp(Reader.GetData(), FCompactPair::Payload(Index), Size) == 0;
		};

		for (int32 i = 0; i < 40; ++i)
		{
			REQUIRE(ReceiveOnSender(SendFromReceiver(i, PayloadSize(i)), i, PayloadSize(i)));
		}
		REQUIRE(Pair.Sender->bHasInIV);
		const TStaticArray<uint8, FAESGCMHandlerComponent::IVSizeInBytes> LockedIV = Pair.Sender->InIV;
		const uint64 LockedCounter = Pair.Sender->InCounter;

		// Reflect both a full-IV packet and a compact-IV packet from Sender back into Sender AFTER Receiver's base is locked
		FBitWriter ReflectedFullAfter = Pair.Send(1, 64);
		FeedAndExpectError(*Pair.Sender, ReflectedFullAfter, EAESGCMNetResult::AESDecryptionFailed);
		for (int32 i = 2; i < 34; ++i)
		{
			Pair.Send(i, 64);
		}
		FBitWriter ReflectedCompactAfter = Pair.Send(34, 64);
		REQUIRE(ReflectedCompactAfter.GetNumBits() == ExpectedBits(11, false, 64));
		FeedAndExpectError(*Pair.Sender, ReflectedCompactAfter, EAESGCMNetResult::AESDecryptionFailed);

		// Sender's locked peer base and counter remain intact, and Receiver's next compact packet still decrypts
		REQUIRE(FMemory::Memcmp(Pair.Sender->InIV.GetData(), LockedIV.GetData(), LockedIV.Num()) == 0);
		REQUIRE(Pair.Sender->InCounter == LockedCounter);
		FBitWriter NextFromReceiver = SendFromReceiver(40, 80);
		REQUIRE(NextFromReceiver.GetNumBits() == ExpectedBits(11, false, 80));
		REQUIRE(ReceiveOnSender(NextFromReceiver, 40, 80));
	}

	// Once a peer's base is locked, any different IV base is rejected until SetEncryptionData rotates the key
	static void CompactBaseLockAndKeyRotationTest()
	{
		FCompactPair Pair(11);
		for (int32 i = 0; i < 35; ++i)
		{
			REQUIRE(Pair.Receive(Pair.Send(i, 48), i, 48));
		}

		// A third component with the same key has an independent random IV base
		FAESGCMHandlerComponent ThirdPeer;
		SetLayout(ThirdPeer, 11, FAESGCMHandlerComponent::AuthTagSizeInBytes);
		TArray<uint8> Key{ TestKey, sizeof(TestKey) };
		FEncryptionData EncryptionData = { Key };
		ThirdPeer.SetEncryptionData(EncryptionData);
		ThirdPeer.EnableEncryption();

		FBitWriter ThirdPacket{ 8 * MAX_PACKET_SIZE, false };
		FMemory::Memcpy(ThirdPacket.GetData(), FCompactPair::Payload(0), 48);
		ThirdPacket.SetNumBits(8 * 48);
		FOutPacketTraits OutTraits;
		ThirdPeer.Outgoing(ThirdPacket, OutTraits);
		REQUIRE(!ThirdPacket.IsError());

		FeedAndExpectError(*Pair.Receiver, ThirdPacket, EAESGCMNetResult::AESDecryptionFailed);
		// Original peer's compact packets continue to decrypt cleanly
		REQUIRE(Pair.Receive(Pair.Send(35, 48), 35, 48));

		// Rotating the key via SetEncryptionData unlocks the base so a fresh peer base is accepted
		Pair.Receiver->SetEncryptionData(EncryptionData);
		Pair.Receiver->EnableEncryption();
		REQUIRE(!Pair.Receiver->bHasInIV);

		TArray<uint8> Bytes(ThirdPacket.GetData(), static_cast<int32>(ThirdPacket.GetNumBytes()));
		FBitReader Reader{ Bytes.GetData(), ThirdPacket.GetNumBits() };
		TSharedPtr<const FInternetAddr> Address;
		FInPacketTraits Traits;
		FIncomingPacketRef PacketRef = { Reader, Address, Traits };
		Pair.Receiver->Incoming(PacketRef);
		REQUIRE(!Reader.IsError());
		REQUIRE(Pair.Receiver->bHasInIV);
		REQUIRE(Reader.GetNumBytes() == 48);
	}

	// Initial time window continues sending full IVs past 32 packets so a peer that sets its key late recovers on the next packet
	static void CompactInitialTimeWindowTest()
	{
		FCompactPair Pair(11, /*bExpireInitialTimeWindow=*/false);

		// Send 40 packets (>32) right after SetEncryptionData while Receiver has not received any yet
		for (int32 i = 0; i < 40; ++i)
		{
			FBitWriter Packet = Pair.Send(i, 64);
			REQUIRE(Packet.GetNumBits() == ExpectedBits(11, true, 64));
		}

		// Packet 41 still carries a full IV, so Receiver decrypts it immediately as its very first packet
		FBitWriter Packet41 = Pair.Send(40, 64);
		REQUIRE(Packet41.GetNumBits() == ExpectedBits(11, true, 64));
		REQUIRE(Pair.Receive(Packet41, 40, 64));

		// Once the initial time window expires, the next packet switches to compact IV
		Pair.Sender->KeySetTimeSeconds = 0.0;
		FBitWriter Packet42 = Pair.Send(41, 64);
		REQUIRE(Packet42.GetNumBits() == ExpectedBits(11, false, 64));
		REQUIRE(Pair.Receive(Packet42, 41, 64));
	}

	// Stack-allocated FBitWriter passed to Outgoing can be destroyed before the next Outgoing call without dangling ActiveFPLB
	static void CompactStackWriterLifetimeTest()
	{
		FCompactPair Pair(11);
		for (int32 i = 0; i < 40; ++i)
		{
			TArray<uint8> WireBytes;
			int64 WireBits = 0;
			{
				FBitWriter StackPacket{ 8 * MAX_PACKET_SIZE, false };
				const int32 Size = PayloadSize(i);
				FMemory::Memcpy(StackPacket.GetData(), FCompactPair::Payload(i), Size);
				StackPacket.SetNumBits(8 * Size);
				FOutPacketTraits OutTraits;
				Pair.Sender->Outgoing(StackPacket, OutTraits);
				REQUIRE(!StackPacket.IsError());
				WireBits = StackPacket.GetNumBits();
				WireBytes.Append(StackPacket.GetData(), static_cast<int32>(StackPacket.GetNumBytes()));
			}
			// StackPacket is now destroyed; next iteration will Reset() CompactPacket moved from it
			FBitReader Reader{ WireBytes.GetData(), WireBits };
			TSharedPtr<const FInternetAddr> Address;
			FInPacketTraits Traits;
			FIncomingPacketRef PacketRef = { Reader, Address, Traits };
			Pair.Receiver->Incoming(PacketRef);
			REQUIRE(!Reader.IsError());
			REQUIRE(Reader.GetNumBytes() == PayloadSize(i));
		}
	}

	// Truncated/malformed compact packets return specific errors, and unencrypted packets are rejected once encrypted traffic arrives
	static void CompactMalformedAndUnencryptedRejectionTest()
	{
		FCompactPair Pair(11);

		// 1-bit packet (encrypted flag only, no compact/full bit)
		{
			uint8 Data[1] = { 0x01 };
			FBitReader Reader{ Data, 1 };
			TSharedPtr<const FInternetAddr> Address;
			FInPacketTraits Traits;
			FIncomingPacketRef PacketRef = { Reader, Address, Traits };
			Pair.Receiver->Incoming(PacketRef);
			REQUIRE(Reader.IsError());
			REQUIRE(Traits.ExtendedError.IsValid());
			REQUIRE(Traits.ExtendedError->HasChainResult(EAESGCMNetResult::AESMissingIV));
		}

		// Truncated full IV (< 2 + 96 bits)
		{
			uint8 Data[4] = { 0x01, 0, 0, 0 }; // bit0=1 (encrypted), bit1=0 (full IV)
			FBitReader Reader{ Data, 16 };
			TSharedPtr<const FInternetAddr> Address;
			FInPacketTraits Traits;
			FIncomingPacketRef PacketRef = { Reader, Address, Traits };
			Pair.Receiver->Incoming(PacketRef);
			REQUIRE(Reader.IsError());
			REQUIRE(Traits.ExtendedError.IsValid());
			REQUIRE(Traits.ExtendedError->HasChainResult(EAESGCMNetResult::AESMissingIV));
		}

		// Establish peer IV base, then test truncated compact IV, missing auth tag, non-byte-aligned payload, and unencrypted downgrade rejection
		REQUIRE(Pair.Receive(Pair.Send(0, 32), 0, 32));

		// Truncated compact IV (< 2 + 11 bits)
		{
			uint8 Data[2] = { 0x03, 0 }; // bit0=1, bit1=1 (compact IV)
			FBitReader Reader{ Data, 8 };
			TSharedPtr<const FInternetAddr> Address;
			FInPacketTraits Traits;
			FIncomingPacketRef PacketRef = { Reader, Address, Traits };
			Pair.Receiver->Incoming(PacketRef);
			REQUIRE(Reader.IsError());
			REQUIRE(Traits.ExtendedError.IsValid());
			REQUIRE(Traits.ExtendedError->HasChainResult(EAESGCMNetResult::AESMissingIV));
		}

		// Missing auth tag on compact packet (2 + 11 bits IV, < 128 bits tag left)
		{
			uint8 Data[8] = { 0x03, 0, 0, 0, 0, 0, 0, 0 }; // bit0=1, bit1=1 (compact IV)
			FBitReader Reader{ Data, 2 + 11 + 64 };
			TSharedPtr<const FInternetAddr> Address;
			FInPacketTraits Traits;
			FIncomingPacketRef PacketRef = { Reader, Address, Traits };
			Pair.Receiver->Incoming(PacketRef);
			REQUIRE(Reader.IsError());
			REQUIRE(Traits.ExtendedError.IsValid());
			REQUIRE(Traits.ExtendedError->HasChainResult(EAESGCMNetResult::AESMissingAuthTag));
		}

		// Zero-length or non-byte-aligned ciphertext
		{
			uint8 Data[32] = { 0x03 };
			FBitReader Reader{ Data, 2 + 11 + 128 + 3 };
			TSharedPtr<const FInternetAddr> Address;
			FInPacketTraits Traits;
			FIncomingPacketRef PacketRef = { Reader, Address, Traits };
			Pair.Receiver->Incoming(PacketRef);
			REQUIRE(Reader.IsError());
			REQUIRE(Traits.ExtendedError.IsValid());
			REQUIRE(Traits.ExtendedError->HasChainResult(EAESGCMNetResult::AESMissingPayload));
		}

		// Unencrypted packet after receiving an authenticated compact encrypted packet must be rejected
		{
			uint8 Data[8] = { 0x00, 0xAA, 0xBB, 0xCC }; // bit0=0 (unencrypted)
			FBitReader Reader{ Data, 32 };
			TSharedPtr<const FInternetAddr> Address;
			FInPacketTraits Traits;
			FIncomingPacketRef PacketRef = { Reader, Address, Traits };
			Pair.Receiver->Incoming(PacketRef);
			REQUIRE(Reader.IsError());
			REQUIRE(Traits.ExtendedError.IsValid());
			REQUIRE(Traits.ExtendedError->HasChainResult(EAESGCMNetResult::AESDecryptionFailed));
		}
	}

	static void ShortTagKnownAnswerTest(int32 TagBytes, bool bForceTwoPassFallback)
	{
		const int32 PacketBytes = static_cast<int32>(sizeof(TestIV) + TagBytes + sizeof(TestCipherText));
		TArray<uint8> Bytes;
		Bytes.SetNumUninitialized(PacketBytes);
		uint8* DataPtr = Bytes.GetData();
		FMemory::Memcpy(DataPtr, TestIV, sizeof(TestIV));
		DataPtr += sizeof(TestIV);
		FMemory::Memcpy(DataPtr, TestAuthTag, TagBytes);
		DataPtr += TagBytes;
		FMemory::Memcpy(DataPtr, TestCipherText, sizeof(TestCipherText));

		TArray<uint8> Key{ TestKey, sizeof(TestKey) };
		FEncryptionData EncryptionData = { Key };

		// Incoming (verifies the platform-selected path, and also exercises the 2-pass fallback when the backend is native)
		{
			FAESGCMHandlerComponent Receiver;
			SetLayout(Receiver, 0, TagBytes);
			Receiver.SetEncryptionData(EncryptionData);
			Receiver.EnableEncryption();

			if (bForceTwoPassFallback && !Receiver.TagEncryptor.IsValid())
			{
				uint8 DummyIV[FAESGCMHandlerComponent::IVSizeInBytes] = { 0 };
				Receiver.TagEncryptor = Receiver.EncryptionContext->CreateEncryptor_AES_256_GCM(EncryptionData.Key, DummyIV);
				REQUIRE(Receiver.TagEncryptor.IsValid());
			}

			TArray<uint8> Copy = Bytes;
			FBitReader Reader{ Copy.GetData(), 8 * PacketBytes };
			TSharedPtr<const FInternetAddr> Address;
			FInPacketTraits Traits;
			FIncomingPacketRef PacketRef = { Reader, Address, Traits };
			Receiver.Incoming(PacketRef);

			REQUIRE(!Reader.IsError());
			REQUIRE(Reader.GetNumBytes() == static_cast<int64>(sizeof(TestPlainText)));
			REQUIRE(FMemory::Memcmp(Reader.GetData(), TestPlainText, sizeof(TestPlainText)) == 0);

			// One flipped bit in the tag or in the ciphertext fails authentication
			auto ExpectFailure = [&Receiver](TArray<uint8> BadBytes)
			{
				FBitReader BadReader{ BadBytes.GetData(), 8 * BadBytes.Num() };
				TSharedPtr<const FInternetAddr> Addr;
				FInPacketTraits BadTraits;
				FIncomingPacketRef BadRef = { BadReader, Addr, BadTraits };
				Receiver.Incoming(BadRef);
				REQUIRE(BadReader.IsError());
				REQUIRE(BadTraits.ExtendedError.IsValid());
				REQUIRE(BadTraits.ExtendedError->HasChainResult(EAESGCMNetResult::AESDecryptionFailed));
			};

			TArray<uint8> BadTag = Bytes;
			BadTag[sizeof(TestIV) + TagBytes - 1] ^= 0x80;
			ExpectFailure(MoveTemp(BadTag));

			TArray<uint8> BadCipherText = Bytes;
			BadCipherText[PacketBytes - 1] ^= 0x01;
			ExpectFailure(MoveTemp(BadCipherText));
		}

		// Outgoing
		{
			FAESGCMHandlerComponent Sender;
			SetLayout(Sender, 0, TagBytes);
			Sender.SetEncryptionData(EncryptionData);
			Sender.EnableEncryption();

			FMemory::Memcpy(Sender.OutIV.GetData(), TestIV, sizeof(TestIV));
			Sender.OutIV[1] -= 1; // Outgoing will increment the counter by 1

			FBitWriter Packet{ 8 * MAX_PACKET_SIZE, false };
			FMemory::Memcpy(Packet.GetData(), TestPlainText, sizeof(TestPlainText));
			Packet.SetNumBits(8 * sizeof(TestPlainText));
			FOutPacketTraits Traits;
			Sender.Outgoing(Packet, Traits);

			REQUIRE(!Packet.IsError());
			REQUIRE(Packet.GetNumBytes() == PacketBytes);
			REQUIRE(FMemory::Memcmp(Packet.GetData(), Bytes.GetData(), PacketBytes) == 0);
		}
	}

	static void ShortTagCompactTest(int32 TagBytes)
	{
		CompactRoundTripTest(11, TagBytes);
		CompactNearLimitTest(TagBytes);

		{
			FCompactPair Pair(11, true, TagBytes);
			int32 Index = 0;
			for (; Index < 40; ++Index)
			{
				REQUIRE(Pair.Receive(Pair.Send(Index, PayloadSize(Index)), Index, PayloadSize(Index)));
			}

			FBitWriter Packet = Pair.Send(Index, 100);
			Packet.GetData()[Packet.GetNumBytes() - 1] ^= 0x01;
			FeedAndExpectError(*Pair.Receiver, Packet, EAESGCMNetResult::AESDecryptionFailed);
		}

		// Mismatched tag lengths between sender and receiver must fail decryption
		{
			FCompactPair Mismatch(11, true, TagBytes, sizeof(TestAuthTag));
			FBitWriter Packet = Mismatch.Send(0, 100);
			FeedAndExpectError(*Mismatch.Receiver, Packet, EAESGCMNetResult::AESDecryptionFailed);
		}
	}
};

TEST_CASE_NAMED(AESGCMHandlerComponentTest, "Plugins::PacketHandlers::AESGCMHandlerComponent", "[Core][EngineFilter]")
{
	FAESGCMHandlerComponentTests Tests;
	
	Tests.EncryptTest();
	Tests.DecryptTest();

	Tests.IncomingTest();
	Tests.OutgoingTest();
}

TEST_CASE_NAMED(AESGCMCompactLayoutTest, "Plugins::PacketHandlers::AESGCMHandlerComponent::CompactLayout", "[Core][EngineFilter]")
{
	FAESGCMHandlerComponentTests::CompactRoundTripTest(10);
	FAESGCMHandlerComponentTests::CompactRoundTripTest(11);
	FAESGCMHandlerComponentTests::CompactLostFullIVTest();
	FAESGCMHandlerComponentTests::CompactReorderAndGapTest();
	FAESGCMHandlerComponentTests::CompactCounterWrapTest();
	FAESGCMHandlerComponentTests::CompactTamperTest();
	FAESGCMHandlerComponentTests::CompactNearLimitTest();
	FAESGCMHandlerComponentTests::CompactUnencryptedTest();
	FAESGCMHandlerComponentTests::CompactReflectionAttackTest();
	FAESGCMHandlerComponentTests::CompactBaseLockAndKeyRotationTest();
	FAESGCMHandlerComponentTests::CompactInitialTimeWindowTest();
	FAESGCMHandlerComponentTests::CompactStackWriterLifetimeTest();
	FAESGCMHandlerComponentTests::CompactMalformedAndUnencryptedRejectionTest();
}

TEST_CASE_NAMED(AESGCMShortAuthTagTest, "Plugins::PacketHandlers::AESGCMHandlerComponent::ShortAuthTag", "[Core][EngineFilter]")
{
	for (const int32 TagBytes : { 12, 8 })
	{
		FAESGCMHandlerComponentTests::ShortTagKnownAnswerTest(TagBytes, /*bForceTwoPassFallback=*/false);
		FAESGCMHandlerComponentTests::ShortTagKnownAnswerTest(TagBytes, /*bForceTwoPassFallback=*/true);
		FAESGCMHandlerComponentTests::ShortTagCompactTest(TagBytes);
	}
}

TEST_CASE_NAMED(AESGCMUnencryptedRejectionTest, "Plugins::PacketHandlers::AESGCMHandlerComponent::UnencryptedRejection", "[Core][EngineFilter]")
{
	FAESGCMHandlerComponent FreshComponent;
	FAESGCMHandlerComponentTests::SetLayout(FreshComponent, 0, FAESGCMHandlerComponent::AuthTagSizeInBytes);
	TArray<uint8> Key{ TestKey, sizeof(TestKey) };
	FEncryptionData EncryptionData = { Key };
	FreshComponent.SetEncryptionData(EncryptionData);

	auto MakeUnencryptedPacket = [](uint8 (&OutBytes)[4])
	{
		OutBytes[0] = 0;
		OutBytes[1] = 0xAA;
		OutBytes[2] = 0xBB;
		OutBytes[3] = 0xCC;
	};

	auto FeedEncryptedPacket = [&FreshComponent]()
	{
		TStaticArray<uint8, MAX_PACKET_SIZE> Bytes;
		uint8* DataPtr = Bytes.GetData();
		FMemory::Memcpy(DataPtr, TestIV, sizeof(TestIV));
		DataPtr += sizeof(TestIV);
		FMemory::Memcpy(DataPtr, TestAuthTag, sizeof(TestAuthTag));
		DataPtr += sizeof(TestAuthTag);
		FMemory::Memcpy(DataPtr, TestCipherText, sizeof(TestCipherText));

		FBitReader Packet{ Bytes.GetData(), 8 * Bytes.Num() };
		TSharedPtr<const FInternetAddr> Address;
		FInPacketTraits Traits;
		FIncomingPacketRef PacketRef = { Packet, Address, Traits };

		FreshComponent.Incoming(PacketRef);

		REQUIRE(!Packet.IsError());
	};

	// Out-of-order encrypted packet arriving before EnableEncryption() must not latch rejection of a delayed EncryptionAck
	FeedEncryptedPacket();
	FreshComponent.EnableEncryption();

	// Before an encrypted packet arrives after EnableEncryption() (handshake transition), plaintext is still accepted
	{
		uint8 Bytes[4];
		MakeUnencryptedPacket(Bytes);
		FBitReader Packet{ Bytes, 8 * sizeof(Bytes) };
		TSharedPtr<const FInternetAddr> Address;
		FInPacketTraits Traits;
		FIncomingPacketRef PacketRef = { Packet, Address, Traits };

		FreshComponent.Incoming(PacketRef);

		REQUIRE(!Packet.IsError());
		REQUIRE(Packet.GetPosBits() == 8);
	}

	// Once an encrypted packet is received while encryption is enabled, reject subsequent unencrypted packets
	FeedEncryptedPacket();
	{
		uint8 Bytes[4];
		MakeUnencryptedPacket(Bytes);
		FBitReader Packet{ Bytes, 8 * sizeof(Bytes) };
		TSharedPtr<const FInternetAddr> Address;
		FInPacketTraits Traits;
		FIncomingPacketRef PacketRef = { Packet, Address, Traits };

		FreshComponent.Incoming(PacketRef);

		REQUIRE(Packet.IsError());
		REQUIRE(Traits.ExtendedError.IsValid());
		REQUIRE(Traits.ExtendedError->HasChainResult(EAESGCMNetResult::AESDecryptionFailed));
	}

	// Disabling encryption restores acceptance of unencrypted packets
	FreshComponent.DisableEncryption();
	{
		uint8 Bytes[4];
		MakeUnencryptedPacket(Bytes);
		FBitReader Packet{ Bytes, 8 * sizeof(Bytes) };
		TSharedPtr<const FInternetAddr> Address;
		FInPacketTraits Traits;
		FIncomingPacketRef PacketRef = { Packet, Address, Traits };

		FreshComponent.Incoming(PacketRef);

		REQUIRE(!Packet.IsError());
		REQUIRE(Packet.GetPosBits() == 8);
	}
}

#endif // WITH_TESTS
