// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "DNA3CoordinateSystem.h"
#include "UObject/Class.h"

#include <riglogic5/riglogic/Compilation.h>
#include <riglogic5/types/Status.h>

namespace UE::RL5Module::Private
{
	// What a restore made of a compiled form, in words: the one sentence of each compilation status, a refusal or a passed
	// restore (Ok, Adapted); a value this table lacks by the library's own name.
	inline FString DescribeCompilationStatus(rl5::CompilationStatus Status)
	{
		switch (Status)
		{
		case rl5::CompilationStatus::Ok:
			return TEXT("accepted");
		case rl5::CompilationStatus::Build:
			return TEXT("this build lacks a build option or a compiled format they need");
		case rl5::CompilationStatus::Configuration:
			return TEXT("they were compiled in floats for a rig of half floats, or under another rotation type or GUI mapping");
		case rl5::CompilationStatus::BlockLayout:
			return TEXT("a module's block layout is one its restore does not lay again");
		case rl5::CompilationStatus::Source:
			return TEXT("the source units they were compiled from are not the ones the image holds");
		case rl5::CompilationStatus::Damaged:
			return TEXT("their bytes are damaged");
		case rl5::CompilationStatus::Content:
			return TEXT("they differ from what a compile from source writes");
		case rl5::CompilationStatus::Adapted:
			return TEXT("restored, laid again at the run-time instruction set's block layout or widened to its floating point type");
		}
		return FString(UTF8_TO_TCHAR(rl5::compilationStatusName(Status).data()));
	}

	// The status by the library's name and the one number it carries; a refused compiled unit by its compilation status
	// in words; a rotation sequence this build does not support by its name.
	inline FString DescribeResult(const rl5::Result& Result)
	{
		if (Result.status == rl5::Status::CompiledUnitRefused && Result.data <= MAX_uint8)
		{
			return FString::Printf(TEXT("%hs: %s"), rl5::statusName(Result.status).data(), *DescribeCompilationStatus(static_cast<rl5::CompilationStatus>(static_cast<uint8>(Result.data))));
		}
		if (Result.status == rl5::Status::RotationSequenceNotSupported)
		{
			// EDNA3RotationSequence's values are tdm::rot_seq's.
			const FString Sequence = StaticEnum<EDNA3RotationSequence>()->GetNameStringByValue(static_cast<int64>(Result.data));
			return FString::Printf(TEXT("%hs: the rig is stored in rotation sequence %s, which this build does not compile"), rl5::statusName(Result.status).data(),
				Sequence.IsEmpty() ? *FString::Printf(TEXT("%llu"), static_cast<uint64>(Result.data)) : *Sequence);
		}
		return FString::Printf(TEXT("%hs, data %llu"), rl5::statusName(Result.status).data(), static_cast<uint64>(Result.data));
	}

	// The one line of a rig refused over an image that holds compiled units only (FDNA3Image::HoldsEveryRigUnit false):
	// no fall-back to source stands, so the line says what fixes it. Callers prefix the asset's name.
	inline FString DescribeCompiledOnlyRefusal(const rl5::Result& Result)
	{
		return FString::Printf(TEXT("%s: the asset holds compiled units only, so no rig is compiled from source: cook it again for this platform, or set its Cooked Content to RigLogic only"), *DescribeResult(Result));
	}
}
