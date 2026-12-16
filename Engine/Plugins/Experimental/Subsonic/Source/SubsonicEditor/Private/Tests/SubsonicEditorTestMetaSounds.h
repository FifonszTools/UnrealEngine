// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Interfaces/MetasoundFrontendSourceInterface.h"
#include "Interfaces/MetasoundOutputFormatInterfaces.h"
#include "Metasound.h"
#include "MetasoundBuilderBase.h"
#include "MetasoundBuilderSubsystem.h"
#include "MetasoundSource.h"
#include "UObject/NameTypes.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"


namespace UE::Subsonic::Editor::Test
{
	// A MetaSound Source a source builder builds, which declares UE.Source and the Mono output format, and the OneShot
	// interface if bIsOneShot, so it registers and plays: an empty transient MetaSound Source fails to register, which
	// MetaSound reports as an error. It and its builder take names nothing else in the transient package has, since a
	// MetaSound built under its builder's name collides with it, which is fatal.
	inline UMetaSoundSource* MakeTestMetaSound(const bool bIsOneShot)
	{
		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		FMetaSoundBuilderNodeOutputHandle OnPlayOutput;
		FMetaSoundBuilderNodeInputHandle OnFinishedInput;
		TArray<FMetaSoundBuilderNodeInputHandle> AudioOutInputs;
		const FName BuilderName = MakeUniqueObjectName(GetTransientPackage(), UMetaSoundSourceBuilder::StaticClass(), "SubsonicEditorTestSourceBuilder");
		const UMetaSoundSourceBuilder* Builder = UMetaSoundBuilderSubsystem::GetChecked().CreateSourceBuilder(
			BuilderName, OnPlayOutput, OnFinishedInput, AudioOutInputs, Result, EMetaSoundOutputAudioFormat::Mono, bIsOneShot);
		if (!Builder)
		{
			return nullptr;
		}

		const FName SourceName = MakeUniqueObjectName(GetTransientPackage(), UMetaSoundSource::StaticClass(), "SubsonicEditorTestSource");
		return Cast<UMetaSoundSource>(Builder->BuildNewMetaSound(SourceName).GetObject());
	}

	// A MetaSound Patch a patch builder builds, declaring UE.Source if bDeclaresSource and the Mono output format if
	// bDeclaresOutputFormat, which a patch builder may add. Named as MakeTestMetaSound names its MetaSound.
	inline UMetaSoundPatch* MakeTestMetaSoundPatch(const bool bDeclaresSource, const bool bDeclaresOutputFormat)
	{
		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		const FName BuilderName = MakeUniqueObjectName(GetTransientPackage(), UMetaSoundPatchBuilder::StaticClass(), "SubsonicEditorTestPatchBuilder");
		UMetaSoundPatchBuilder* Builder = UMetaSoundBuilderSubsystem::GetChecked().CreatePatchBuilder(BuilderName, Result);
		if (!Builder)
		{
			return nullptr;
		}

		if (bDeclaresSource)
		{
			Builder->AddInterface(Metasound::Frontend::SourceInterface::GetVersion().Name, Result);
		}
		if (bDeclaresOutputFormat)
		{
			Builder->AddInterface(Metasound::Engine::OutputFormatMonoInterface::GetVersion().Name, Result);
		}

		const FName PatchName = MakeUniqueObjectName(GetTransientPackage(), UMetaSoundPatch::StaticClass(), "SubsonicEditorTestPatch");
		return Cast<UMetaSoundPatch>(Builder->BuildNewMetaSound(PatchName).GetObject());
	}
} // namespace UE::Subsonic::Editor::Test
