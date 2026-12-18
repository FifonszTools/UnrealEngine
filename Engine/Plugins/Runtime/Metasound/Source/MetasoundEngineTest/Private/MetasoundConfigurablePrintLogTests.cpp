// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA

#include "CQTest.h"
#include "Interfaces/IPluginManager.h"
#include "Metasound.h"
#include "MetasoundAssetBase.h"
#include "MetasoundBuilderSubsystem.h"
#include "MetasoundDynamicInterfaceNodeConfiguration.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendDocumentBuilder.h"
#include "MetasoundFrontendNodeClassRegistry.h"
#include "MetasoundFrontendNodeCookTransformRegistry.h"
#include "MetasoundFrontendNodeUpdateTransform.h"
#include "MetasoundFrontendRegistryKey.h"
#include "MetasoundFrontendTransform.h"
#include "MetasoundPrimitives.h"
#include "MetasoundPrintLogNodeConfiguration.h"
#include "Misc/EnumClassFlags.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/EnumProperty.h"
#include "UObject/NameTypes.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UnrealType.h"

// Covers the MetasoundExperimental Print Log, found by class name since this module does not depend on that plugin.

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS

namespace Metasound::Test::ConfigurablePrintLogTests
{
	const FMetasoundFrontendClassName ConfigurablePrintLogClassName{ "UE", "Print Log", "" };

	Frontend::FNodeClassRegistryKey GetConfigurablePrintLogKey()
	{
		return Frontend::FNodeClassRegistryKey(EMetasoundFrontendClassType::External, ConfigurablePrintLogClassName, 1, 0);
	}

	// The configuration struct is private to MetasoundExperimental, so its options are read by name.
	bool ReadPrintLogOptions(const TInstancedStruct<FMetaSoundFrontendNodeConfiguration>& InConfiguration, EMetaSoundPrintLogSeverity& OutSeverity, int32& OutBuilds)
	{
		const UScriptStruct* Struct = InConfiguration.GetScriptStruct();
		const uint8* Memory = InConfiguration.GetMemory();
		if (!Struct || !Memory)
		{
			return false;
		}

		const FEnumProperty* SeverityProperty = CastField<FEnumProperty>(Struct->FindPropertyByName("Severity"));
		const FIntProperty* BuildsProperty = CastField<FIntProperty>(Struct->FindPropertyByName("Builds"));
		if (!SeverityProperty || !BuildsProperty)
		{
			return false;
		}

		const int64 SeverityValue = SeverityProperty->GetUnderlyingProperty()->GetSignedIntPropertyValue(SeverityProperty->ContainerPtrToValuePtr<void>(Memory));
		OutSeverity = static_cast<EMetaSoundPrintLogSeverity>(SeverityValue);
		OutBuilds = BuildsProperty->GetPropertyValue_InContainer(Memory);
		return true;
	}

	// The Type the node's configuration selects, or None if it selects none.
	FName FindSelectedType(const FMetasoundFrontendNode& InNode)
	{
		const FMetaSoundDynamicInterfaceNodeConfiguration* Configuration = InNode.Configuration.GetPtr<FMetaSoundDynamicInterfaceNodeConfiguration>();
		const FName* Type = Configuration ? Configuration->VariantSelections.Find("Type") : nullptr;
		return Type ? *Type : FName();
	}
} // namespace Metasound::Test::ConfigurablePrintLogTests

TEST_CLASS(MetasoundConfigurablePrintLogTests, "Audio.Metasound.Nodes.ConfigurablePrintLog")
{
	bool bIsRegistered = false;

	BEFORE_EACH()
	{
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::ConfigurablePrintLogTests;

		bIsRegistered = INodeClassRegistry::GetChecked().IsNodeRegistered(GetConfigurablePrintLogKey());
		if (!bIsRegistered)
		{
			// If MetasoundExperimental is enabled, then fail, since only a project without the plugin may skip these tests.
			ASSERT_THAT(IsFalse(IPluginManager::Get().FindEnabledPlugin(TEXT("MetasoundExperimental")).IsValid(),
				TEXT("MetasoundExperimental is enabled, so its Print Log should be registered")));
			TestRunner->AddInfo(TEXT("The configurable Print Log is not registered, so MetasoundExperimental is off."));
		}
	}

	TEST_METHOD(IsDevelopmentAndRemovedInCook)
	{
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::ConfigurablePrintLogTests;

		if (!bIsRegistered)
		{
			return;
		}

		FMetasoundFrontendClass PrintLogClass;
		ASSERT_THAT(IsTrue(INodeClassRegistry::GetFrontendClassFromRegistered(GetConfigurablePrintLogKey(), PrintLogClass)));
		ASSERT_THAT(IsTrue(EnumHasAnyFlags(PrintLogClass.Metadata.GetAccessFlags(), EMetasoundFrontendClassAccessFlags::Development)));
		ASSERT_THAT(IsTrue(INodeCookTransformRegistry::Get().FindCookTransform(ConfigurablePrintLogClassName, 1).IsValid()));
	}

	TEST_METHOD(OffersSeverityAndBuildsBesideType)
	{
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::ConfigurablePrintLogTests;

		if (!bIsRegistered)
		{
			return;
		}

		const TInstancedStruct<FMetaSoundFrontendNodeConfiguration> Configuration = INodeClassRegistry::GetChecked().CreateFrontendNodeConfiguration(GetConfigurablePrintLogKey());
		ASSERT_THAT(IsNotNull(Configuration.GetPtr<FMetaSoundDynamicInterfaceNodeConfiguration>()));

		EMetaSoundPrintLogSeverity Severity = EMetaSoundPrintLogSeverity::Verbose;
		int32 Builds = 0;
		ASSERT_THAT(IsTrue(ReadPrintLogOptions(Configuration, Severity, Builds)));
		ASSERT_THAT(IsTrue(Severity == EMetaSoundPrintLogSeverity::Display));
		ASSERT_THAT(IsTrue(Builds == static_cast<int32>(EMetaSoundPrintLogBuilds::Debug | EMetaSoundPrintLogBuilds::Development)));
		ASSERT_THAT(IsTrue(Configuration.Get().GetOperatorData().IsValid()));
	}

	TEST_METHOD(UpdateFromStandardPrintLog_KeepsSeverityAndBuilds)
	{
		using namespace Metasound;
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::ConfigurablePrintLogTests;

		if (!bIsRegistered)
		{
			return;
		}

		const FMetasoundFrontendClassName StandardClassName("Print Log", "Print Log", GetMetasoundDataTypeName<float>());
		const TSharedPtr<const FBaseNodeUpdateTransform> Update = INodeClassRegistry::GetChecked().FindCustomNodeUpdateTransform(StandardClassName, 1);
		ASSERT_THAT(IsTrue(Update.IsValid()));

		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		TStrongObjectPtr<UMetaSoundPatchBuilder> Builder(UMetaSoundBuilderSubsystem::GetChecked().CreatePatchBuilder("ConfigurablePrintLogUpdateTest", Result));
		ASSERT_THAT(IsTrue(Builder.IsValid() && Result == EMetaSoundBuilderResult::Succeeded));
		FMetaSoundFrontendDocumentBuilder& DocBuilder = Builder->GetBuilder();

		const FMetasoundFrontendNode* Node = DocBuilder.AddNodeByClassName(StandardClassName, 1);
		ASSERT_THAT(IsNotNull(Node));
		const FGuid NodeID = Node->GetID();

		TInstancedStruct<FMetaSoundFrontendNodeConfiguration> Configuration = INodeClassRegistry::GetChecked().CreateFrontendNodeConfiguration(FNodeClassRegistryKey(EMetasoundFrontendClassType::External, StandardClassName, 1, 0));
		FMetaSoundPrintLogNodeConfiguration* Options = Configuration.GetMutablePtr<FMetaSoundPrintLogNodeConfiguration>();
		ASSERT_THAT(IsNotNull(Options));
		Options->Severity = EMetaSoundPrintLogSeverity::Warning;
		Options->Builds = static_cast<int32>(EMetaSoundPrintLogBuilds::Test | EMetaSoundPrintLogBuilds::Shipping);
		ASSERT_THAT(IsTrue(DocBuilder.SetNodeConfiguration(NodeID, MoveTemp(Configuration))));

		const FNodeUpdateTransformData Data = Update->CreateNodeUpdateTransformData(DocBuilder, NodeID, nullptr);

		EMetaSoundPrintLogSeverity Severity = EMetaSoundPrintLogSeverity::Display;
		int32 Builds = 0;
		ASSERT_THAT(IsTrue(ReadPrintLogOptions(Data.NodeReplacementData.Configuration, Severity, Builds)));
		ASSERT_THAT(IsTrue(Severity == EMetaSoundPrintLogSeverity::Warning));
		ASSERT_THAT(IsTrue(Builds == static_cast<int32>(EMetaSoundPrintLogBuilds::Test | EMetaSoundPrintLogBuilds::Shipping)));

		const FMetaSoundDynamicInterfaceNodeConfiguration* DynamicConfiguration = Data.NodeReplacementData.Configuration.GetPtr<FMetaSoundDynamicInterfaceNodeConfiguration>();
		ASSERT_THAT(IsNotNull(DynamicConfiguration));
		const FName* Type = DynamicConfiguration->VariantSelections.Find("Type");
		ASSERT_THAT(IsTrue(Type && *Type == GetMetasoundDataTypeName<float>()));
	}

	TEST_METHOD(UpdateFromStandardPrintLog_KeepsIncludeInCook)
	{
		using namespace Metasound;
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::ConfigurablePrintLogTests;

		if (!bIsRegistered)
		{
			return;
		}

		const FMetasoundFrontendClassName StandardClassName("Print Log", "Print Log", GetMetasoundDataTypeName<float>());
		const TSharedPtr<const FBaseNodeUpdateTransform> Update = INodeClassRegistry::GetChecked().FindCustomNodeUpdateTransform(StandardClassName, 1);
		ASSERT_THAT(IsTrue(Update.IsValid()));

		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		TStrongObjectPtr<UMetaSoundPatchBuilder> Builder(UMetaSoundBuilderSubsystem::GetChecked().CreatePatchBuilder("ConfigurablePrintLogIncludeInCookTest", Result));
		ASSERT_THAT(IsTrue(Builder.IsValid() && Result == EMetaSoundBuilderResult::Succeeded));
		FMetaSoundFrontendDocumentBuilder& DocBuilder = Builder->GetBuilder();

		const FMetasoundFrontendNode* Node = DocBuilder.AddNodeByClassName(StandardClassName, 1);
		ASSERT_THAT(IsNotNull(Node));
		const FGuid NodeID = Node->GetID();
		ASSERT_THAT(IsTrue(DocBuilder.SetNodeIncludeInCook(NodeID, true)));

		ASSERT_THAT(IsTrue(Update->Update(DocBuilder, NodeID, nullptr)));

		const FMetasoundFrontendNode* Replacement = DocBuilder.FindNode(NodeID);
		ASSERT_THAT(IsNotNull(Replacement));
		const FMetasoundFrontendClass* ReplacementClass = DocBuilder.FindDependency(Replacement->ClassID);
		ASSERT_THAT(IsNotNull(ReplacementClass));
		ASSERT_THAT(IsTrue(ReplacementClass->Metadata.GetClassName() == ConfigurablePrintLogClassName));
		ASSERT_THAT(IsTrue(Replacement->bIncludeInCook, TEXT("The configurable Print Log keeps the standard node's Include in Cook")));
	}

	// Nodes saved before the class registered its options configuration hold the FMetaSoundDynamicInterfaceNodeConfiguration that
	// every variant node gets by default. Auto-update on load keeps their Type and the connection to Value To Log.
	TEST_METHOD(AutoUpdate_KeepsTypeSavedWithTheDynamicInterfaceConfiguration)
	{
		using namespace Metasound;
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::ConfigurablePrintLogTests;

		if (!bIsRegistered)
		{
			return;
		}

		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		TStrongObjectPtr<UMetaSoundPatchBuilder> Builder(UMetaSoundBuilderSubsystem::GetChecked().CreatePatchBuilder("ConfigurablePrintLogSavedTypeTest", Result));
		ASSERT_THAT(IsTrue(Builder.IsValid() && Result == EMetaSoundBuilderResult::Succeeded));
		FMetaSoundFrontendDocumentBuilder& DocBuilder = Builder->GetBuilder();

		const FMetasoundFrontendNode* Node = DocBuilder.AddNodeByClassName(ConfigurablePrintLogClassName, 1);
		ASSERT_THAT(IsNotNull(Node));
		const FGuid NodeID = Node->GetID();

		TInstancedStruct<FMetaSoundFrontendNodeConfiguration> Configuration = INodeClassRegistry::GetChecked().CreateFrontendNodeConfiguration(GetConfigurablePrintLogKey());
		FMetaSoundDynamicInterfaceNodeConfiguration* Options = Configuration.GetMutablePtr<FMetaSoundDynamicInterfaceNodeConfiguration>();
		ASSERT_THAT(IsNotNull(Options));
		Options->VariantSelections.Add("Type", GetMetasoundDataTypeName<float>());
		ASSERT_THAT(IsTrue(DocBuilder.SetNodeConfiguration(NodeID, MoveTemp(Configuration))));

		const FMetaSoundBuilderNodeOutputHandle GraphInput = Builder->AddGraphInputNode("GraphIn", GetMetasoundDataTypeName<float>(), FMetasoundFrontendLiteral(), Result);
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));
		const FMetaSoundBuilderNodeInputHandle ValueToLog = Builder->FindNodeInputByName(FMetaSoundNodeHandle(NodeID), "Value To Log", Result);
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));
		Builder->ConnectNodes(GraphInput, ValueToLog, Result);
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));

		// The builder only hands out a const document, so the saved configuration is put back through the asset.
		FMetasoundFrontendDocument& Document = static_cast<FMetasoundAssetBase&>(DocBuilder.CastDocumentObjectChecked<UMetaSoundPatch>()).GetDocumentChecked();
		FMetasoundFrontendNode* SavedNode = Document.RootGraph.GetDefaultGraph().Nodes.FindByPredicate(
			[&NodeID](const FMetasoundFrontendNode& InNode) { return InNode.GetID() == NodeID; });
		ASSERT_THAT(IsNotNull(SavedNode));
		FMetaSoundDynamicInterfaceNodeConfiguration SavedConfiguration;
		SavedConfiguration.VariantSelections.Add("Type", GetMetasoundDataTypeName<float>());
		SavedNode->Configuration.InitializeAs<FMetaSoundDynamicInterfaceNodeConfiguration>(MoveTemp(SavedConfiguration));

		FAutoUpdateRootGraph AutoUpdate(TEXT("ConfigurablePrintLogSavedTypeTest"), /*bInLogWarningOnDroppedConnection*/ false);
		ASSERT_THAT(IsTrue(AutoUpdate.Transform(DocBuilder), TEXT("Auto-update replaces the saved configuration")));

		const FMetasoundFrontendNode* UpdatedNode = DocBuilder.FindNode(NodeID);
		ASSERT_THAT(IsNotNull(UpdatedNode));
		EMetaSoundPrintLogSeverity Severity = EMetaSoundPrintLogSeverity::Verbose;
		int32 Builds = 0;
		ASSERT_THAT(IsTrue(ReadPrintLogOptions(UpdatedNode->Configuration, Severity, Builds), TEXT("The node holds the options configuration")));
		ASSERT_THAT(IsTrue(FindSelectedType(*UpdatedNode) == GetMetasoundDataTypeName<float>(), TEXT("The saved Type is kept")));

		const FMetasoundFrontendVertex* Input = DocBuilder.FindNodeInput(NodeID, "Value To Log");
		ASSERT_THAT(IsNotNull(Input));
		ASSERT_THAT(IsTrue(Input->TypeName == GetMetasoundDataTypeName<float>()));
		ASSERT_THAT(IsTrue(DocBuilder.IsNodeInputConnected(NodeID, Input->VertexID), TEXT("Value To Log stays connected")));
	}
};

PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA
