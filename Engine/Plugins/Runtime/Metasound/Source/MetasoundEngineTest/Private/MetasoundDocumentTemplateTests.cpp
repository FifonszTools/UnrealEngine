// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS

#include "CQTest.h"

#include "DocumentTemplates/MetasoundFrontendDocumentTemplate.h"
#include "DocumentTemplates/MetasoundFrontendPresetTemplate.h"
#include "EngineTestMetaSoundBuilder.h"
#include "Interfaces/MetasoundFrontendSourceInterface.h"
#include "Interfaces/MetasoundOutputFormatInterfaces.h"
#include "MetasoundBuilderSubsystem.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendDocumentBuilder.h"
#include "StructUtils/InstancedStruct.h"

// Covers the Preset template before its parent is set, as the MetaSound editor's Set Template menu applies it. With no parent, it
// configures the document as the base template does: it clears the document and adds the class's default interfaces.

namespace Metasound::Test::DocumentTemplate
{
	TInstancedStruct<FMetaSoundFrontendDocumentTemplate> MakePresetTemplate()
	{
		TInstancedStruct<FMetaSoundFrontendDocumentTemplate> Template;
		Template.InitializeAsScriptStruct(FMetaSoundFrontendPresetTemplate::StaticStruct());
		return Template;
	}
} // namespace Metasound::Test::DocumentTemplate

TEST_CLASS(MetasoundDocumentTemplateTests, "Audio.Metasound.DocumentTemplate")
{
	TEST_METHOD(PresetTemplateWithoutParentLeavesAPatchWithoutInterfaces)
	{
		using namespace Metasound::Test::DocumentTemplate;

		// A Patch has no default interfaces, so the cleared document gets none back, and an ensure here fails the test.
		UMetaSoundPatchBuilder& Builder = EngineTestMetaSoundPatchBuilderPrivate::CreatePatchBuilderChecked(*TestRunner, "DocumentTemplatePatch",
			{ Metasound::Engine::OutputFormatMonoInterface::GetVersion().Name });
		Builder.SetTemplate(MakePresetTemplate());

		const FMetaSoundFrontendDocumentBuilder& DocBuilder = Builder.GetConstBuilder();
		ASSERT_THAT(IsTrue(DocBuilder.GetConstDocumentTemplate().GetScriptStruct() == FMetaSoundFrontendPresetTemplate::StaticStruct(), TEXT("The Patch has the Preset template")));
		ASSERT_THAT(IsTrue(DocBuilder.GetConstDocumentChecked().Interfaces.IsEmpty(), TEXT("The Patch has no interfaces")));
	}

	TEST_METHOD(PresetTemplateWithoutParentGivesASourceItsDefaultInterfaces)
	{
		using namespace Metasound::Test::DocumentTemplate;

		FMetaSoundBuilderNodeOutputHandle OnPlayOutput;
		FMetaSoundBuilderNodeInputHandle OnFinishedInput;
		TArray<FMetaSoundBuilderNodeInputHandle> AudioOutNodeInputs;
		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		constexpr bool bIsOneShot = false;
		UMetaSoundSourceBuilder* Builder = UMetaSoundBuilderSubsystem::GetChecked().CreateSourceBuilder("DocumentTemplateSource", OnPlayOutput, OnFinishedInput,
			AudioOutNodeInputs, Result, EMetaSoundOutputAudioFormat::Mono, bIsOneShot);
		ASSERT_THAT(IsNotNull(Builder));
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));

		Builder->SetTemplate(MakePresetTemplate());

		const FMetasoundFrontendDocument& Document = Builder->GetConstBuilder().GetConstDocumentChecked();
		ASSERT_THAT(IsTrue(Document.Interfaces.Contains(Metasound::Frontend::SourceInterface::GetVersion()), TEXT("The Source has UE.Source")));
	}
};

#endif // WITH_DEV_AUTOMATION_TESTS
