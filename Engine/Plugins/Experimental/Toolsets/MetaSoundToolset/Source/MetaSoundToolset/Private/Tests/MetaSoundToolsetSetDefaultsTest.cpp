// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CQTest.h"
#include "MetaSoundAuthoringToolset.h"
#include "MetaSoundToolsetTypes.h"
#include "MetasoundBuilderBase.h"
#include "MetasoundBuilderSubsystem.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendDocumentBuilder.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::MetaSoundToolset::Test
{
	TEST_CLASS_WITH_FLAGS(MetaSoundToolsetSetDefaultsTest, "Audio.MetaSoundToolset.SetDefaults",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	{
		const FString BuilderName = TEXT("MetaSoundToolsetSetDefaultsTest");
		const FName ArrayPin = TEXT("Array");
		const FName GainInput = TEXT("Gain");
		const FName LevelsOutput = TEXT("Levels");
		FMetaSoundToolsetNode ArrayNum;

		BEFORE_EACH()
		{
			UMetaSoundAuthoringToolset::CreatePatchBuilder(BuilderName);

			FMetaSoundToolsetNodeSpec Spec;
			Spec.ClassName = FMetasoundFrontendClassName(TEXT("Array"), TEXT("Num"), TEXT("Float:Array"));
			const FMetaSoundToolsetBatchReport Added = UMetaSoundAuthoringToolset::AddNodes(BuilderName, { Spec });
			ASSERT_THAT(IsTrue(Added.bOk));
			ASSERT_THAT(AreEqual(1, Added.Nodes.Num()));
			ArrayNum = Added.Nodes[0];

			FMetaSoundToolsetGraphMember Gain;
			Gain.Name = GainInput;
			Gain.DataType = TEXT("Float");
			ASSERT_THAT(IsTrue(UMetaSoundAuthoringToolset::AddGraphInputs(BuilderName, { Gain }).bOk));

			FMetaSoundToolsetGraphMember Levels;
			Levels.Name = LevelsOutput;
			Levels.DataType = TEXT("Float:Array");
			ASSERT_THAT(IsTrue(UMetaSoundAuthoringToolset::AddGraphOutputs(BuilderName, { Levels }).bOk));
		}

		AFTER_EACH()
		{
			if (UMetaSoundBuilderSubsystem* Subsystem = UMetaSoundBuilderSubsystem::Get())
			{
				Subsystem->UnregisterPatchBuilder(FName(*BuilderName));
			}
		}

		const FMetaSoundFrontendDocumentBuilder& GetDocBuilder() const
		{
			UMetaSoundBuilderBase* Builder = UMetaSoundBuilderSubsystem::Get()->FindBuilder(FName(*BuilderName));
			check(Builder);
			return Builder->GetConstBuilder();
		}

		static FMetaSoundToolsetDefault MakeDefault(const FString& Node, FName Pin, const FString& Value)
		{
			FMetaSoundToolsetDefault Default;
			Default.Node = Node;
			Default.Pin = Pin;
			Default.Value = Value;
			return Default;
		}

		TEST_METHOD(ArrayOnClassNodePinFailsTheWholeBatch)
		{
			const FMetaSoundToolsetBatchReport Report = UMetaSoundAuthoringToolset::SetDefaults(BuilderName,
				{ MakeDefault(ArrayNum.Ref, ArrayPin, TEXT("[0.5]")), MakeDefault(FString(), GainInput, TEXT("0.25")) });
			ASSERT_THAT(IsFalse(Report.bOk));
			ASSERT_THAT(AreEqual(0, Report.Applied));
			ASSERT_THAT(AreEqual(1, Report.Errors.Num()));
			ASSERT_THAT(IsTrue(Report.Errors[0].Contains(TEXT("can't edit an array value"))));
			ASSERT_THAT(IsNull(GetDocBuilder().FindNodeInputDefault(ArrayNum.NodeId, ArrayPin)));
		}

		TEST_METHOD(ArrayOnGraphOutputIsStored)
		{
			const FMetaSoundToolsetBatchReport Report = UMetaSoundAuthoringToolset::SetDefaults(BuilderName,
				{ MakeDefault(LevelsOutput.ToString(), LevelsOutput, TEXT("[0.5]")) });
			ASSERT_THAT(IsTrue(Report.bOk));
			ASSERT_THAT(AreEqual(1, Report.Applied));
		}

		TEST_METHOD(EmptyValueRemovesAStoredArray)
		{
			UMetaSoundBuilderBase* Builder = UMetaSoundBuilderSubsystem::Get()->FindBuilder(FName(*BuilderName));
			ASSERT_THAT(IsNotNull(Builder));
			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			const FMetaSoundBuilderNodeInputHandle InputHandle = Builder->FindNodeInputByName(FMetaSoundNodeHandle(ArrayNum.NodeId), ArrayPin, Result);
			FMetasoundFrontendLiteral ArrayLiteral;
			ArrayLiteral.Set(TArray<float>{ 0.5f });
			Builder->SetNodeInputDefault(InputHandle, ArrayLiteral, Result);
			ASSERT_THAT(IsNotNull(GetDocBuilder().FindNodeInputDefault(ArrayNum.NodeId, ArrayPin)));

			const FMetaSoundToolsetBatchReport Report = UMetaSoundAuthoringToolset::SetDefaults(BuilderName,
				{ MakeDefault(ArrayNum.Ref, ArrayPin, FString()) });
			ASSERT_THAT(IsTrue(Report.bOk));
			ASSERT_THAT(AreEqual(1, Report.Applied));
			ASSERT_THAT(IsNull(GetDocBuilder().FindNodeInputDefault(ArrayNum.NodeId, ArrayPin)));
		}

		TEST_METHOD(EmptyValueWithNothingStoredSucceeds)
		{
			const FMetaSoundToolsetBatchReport Report = UMetaSoundAuthoringToolset::SetDefaults(BuilderName,
				{ MakeDefault(ArrayNum.Ref, ArrayPin, FString()) });
			ASSERT_THAT(IsTrue(Report.bOk));
			ASSERT_THAT(AreEqual(1, Report.Applied));
			ASSERT_THAT(IsNull(GetDocBuilder().FindNodeInputDefault(ArrayNum.NodeId, ArrayPin)));
		}
	};
} // namespace UE::MetaSoundToolset::Test

#endif // WITH_DEV_AUTOMATION_TESTS
