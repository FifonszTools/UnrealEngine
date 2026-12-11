// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_WORKER

#include "SlateCoreTestHelpers.h"

// Tests for SlateCore textures (Textures/): atlas slot info and texture data.

// FAtlasSlotInfo::operator!= used a bitwise '&' and only returned true when both members differed.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateCoreAtlasSlotInfoInequalityTest, "Slate.Core.Textures.AtlasSlotInfo.Inequality", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FSlateCoreAtlasSlotInfoInequalityTest::RunTest(const FString& Parameters)
{
	auto MakeSlotInfo = [](const FSlateRect& Rect, const TCHAR* TextureName)
	{
		FAtlasSlotInfo Info;
		Info.AtlasSlotRect = Rect;
		Info.TextureName = TextureName;
		return Info;
	};

	const FSlateRect Rect(0.f, 0.f, 10.f, 10.f);
	const FSlateRect OtherRect(0.f, 0.f, 20.f, 20.f);
	const FAtlasSlotInfo A = MakeSlotInfo(Rect, TEXT("TextureA"));

	// The infos are different as soon as one member differs: check every combination of the two members.
	TestFalse(TEXT("Infos with the same rect and texture name are not different"), A != MakeSlotInfo(Rect, TEXT("TextureA")));
	TestTrue(TEXT("Infos with different texture names are different"), A != MakeSlotInfo(Rect, TEXT("TextureB")));
	TestTrue(TEXT("Infos with different rects are different"), A != MakeSlotInfo(OtherRect, TEXT("TextureA")));
	TestTrue(TEXT("Infos with different rects and texture names are different"), A != MakeSlotInfo(OtherRect, TEXT("TextureB")));
	return true;
}

// The FSlateTextureData 'move from TArray' constructor copied the array.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSlateCoreTextureDataMoveFromArrayTest, "Slate.Core.Textures.TextureData.MoveFromArray", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
bool FSlateCoreTextureDataMoveFromArrayTest::RunTest(const FString& Parameters)
{
	TArray<uint8> Bytes;
	Bytes.SetNumZeroed(2 * 2 * 4);
	const uint8* const OriginalData = Bytes.GetData();

	const FSlateTextureData TextureData(2, 2, 4, MoveTemp(Bytes));
	TestEqual(TEXT("The texture data has all the bytes"), TextureData.GetRawBytes().Num(), 2 * 2 * 4);
	TestTrue(TEXT("The texture data took over the original allocation (no copy)"), TextureData.GetRawBytes().GetData() == OriginalData);
	TestEqual(TEXT("The source array is empty after the move"), Bytes.Num(), 0);
	return true;
}

#endif // WITH_AUTOMATION_WORKER
