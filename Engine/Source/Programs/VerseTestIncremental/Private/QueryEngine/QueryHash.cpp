// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryEngine/QueryHash.h"

#include "Misc/StringBuilder.h"

FQueryHash FQueryHash::HashBuffer(const void* Data, uint64 Size)
{
	return FQueryHash{FXxHash128::HashBuffer(Data, Size)};
}

FString LexToString(const FQueryHash& Hash)
{
	TStringBuilder<33> Text;
	Text << Hash.Value;
	return FString(Text);
}

void FQueryHashBuilder::Update(const void* Data, uint64 Size)
{
	Builder.Update(Data, Size);
}

void FQueryHashBuilder::Update(const FQueryHash& Hash)
{
	Builder.Update(Hash.GetBytes(), sizeof(FQueryHash::ByteArray));
}

FQueryHash FQueryHashBuilder::Finalize() const
{
	return FQueryHash{Builder.Finalize()};
}
