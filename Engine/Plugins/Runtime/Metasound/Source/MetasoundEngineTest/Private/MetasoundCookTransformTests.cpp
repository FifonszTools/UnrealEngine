// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA

#include "CQTest.h"
#include "Math/UnrealMathUtility.h"
#include "MetasoundBuilderSubsystem.h"
#include "MetasoundDataReference.h"
#include "MetasoundExecutableOperator.h"
#include "MetasoundFacade.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendDocumentBuilder.h"
#include "MetasoundFrontendNodeClassRegistry.h"
#include "MetasoundFrontendNodeCookTransformRegistry.h"
#include "MetasoundFrontendRegistryKey.h"
#include "MetasoundNodeInterface.h"
#include "MetasoundNodeRegistrationMacro.h"
#include "MetasoundPrimitives.h"
#include "MetasoundPrintLogNodeConfiguration.h"
#include "MetasoundVertex.h"
#include "Misc/EnumClassFlags.h"
#include "UObject/NameTypes.h"
#include "UObject/StrongObjectPtr.h"

namespace Metasound::Test::CookTransformTests
{
	const Frontend::FModuleInfo ModuleInfo{ TEXT("Metasound"), TEXT("MetasoundEngineTest") };

	const FLazyName InputName("In");
	const FLazyName OutputName("Out");
	constexpr float ClassDefaultValue = 0.25f;

	FNodeClassMetadata CreateTestMetadata(FName InClassName, bool bInHasOutput)
	{
		FOutputVertexInterface Outputs;
		if (bInHasOutput)
		{
			Outputs = FOutputVertexInterface(TOutputDataVertex<float>(OutputName, FDataVertexMetadata{ INVTEXT("Value out") }));
		}

		return FNodeClassMetadata
		{
			FNodeClassName{ "Test", InClassName, "" },
			1, // Major Version
			0, // Minor Version
			INVTEXT("Cook Transform Test Node"),
			INVTEXT("Test node for cook transforms."),
			{}, // Author
			{}, // Prompt if missing
			FVertexInterface(
				FInputVertexInterface(TInputDataVertex<float>(InputName, FDataVertexMetadata{ INVTEXT("Value in") }, ClassDefaultValue)),
				MoveTemp(Outputs))
		};
	}

	// Registered with a bypass cook transform from its input to its output.
	class FPassThroughOperator : public FNoOpOperator
	{
	public:
		static const FNodeClassMetadata& GetNodeInfo()
		{
			static const FNodeClassMetadata Info = CreateTestMetadata("CookTransformPassThrough", true);
			return Info;
		}

		static TUniquePtr<IOperator> CreateOperator(const FBuildOperatorParams& InParams, FBuildResults& OutResults)
		{
			return MakeUnique<FPassThroughOperator>();
		}

		virtual void BindInputs(FInputVertexInterfaceData& InOutVertexData) override {}
		virtual void BindOutputs(FOutputVertexInterfaceData& InOutVertexData) override {}
	};

	// Registered with the remove cook transform.
	class FRemovedOperator : public FNoOpOperator
	{
	public:
		static const FNodeClassMetadata& GetNodeInfo()
		{
			static const FNodeClassMetadata Info = CreateTestMetadata("CookTransformRemoved", true);
			return Info;
		}

		static TUniquePtr<IOperator> CreateOperator(const FBuildOperatorParams& InParams, FBuildResults& OutResults)
		{
			return MakeUnique<FRemovedOperator>();
		}

		virtual void BindInputs(FInputVertexInterfaceData& InOutVertexData) override {}
		virtual void BindOutputs(FOutputVertexInterfaceData& InOutVertexData) override {}
	};

	// Has no cook transform, so it stays after cook.
	class FSinkOperator : public FNoOpOperator
	{
	public:
		static const FNodeClassMetadata& GetNodeInfo()
		{
			static const FNodeClassMetadata Info = CreateTestMetadata("CookTransformSink", false);
			return Info;
		}

		static TUniquePtr<IOperator> CreateOperator(const FBuildOperatorParams& InParams, FBuildResults& OutResults)
		{
			return MakeUnique<FSinkOperator>();
		}

		virtual void BindInputs(FInputVertexInterfaceData& InOutVertexData) override {}
		virtual void BindOutputs(FOutputVertexInterfaceData& InOutVertexData) override {}
	};

	// Passes the input through only on nodes whose input is connected, so the change varies per node.
	class FPassConnectedInputCookTransform : public Frontend::INodeCookTransform
	{
	public:
		virtual Frontend::FNodeCookTransformData CreateCookTransformData(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, const FGuid& InPageID) const override
		{
			Frontend::FNodeCookTransformData TransformData;
			const FMetasoundFrontendVertex* Input = InBuilder.FindNodeInput(InNodeID, InputName, &InPageID);
			if (Input && InBuilder.IsNodeInputConnected(InNodeID, Input->VertexID, &InPageID))
			{
				TransformData.PassThroughs.Add({ InputName.Resolve(), OutputName.Resolve() });
			}
			return TransformData;
		}
	};

	using FPassThroughNode = TNodeFacade<FPassThroughOperator>;
	using FRemovedNode = TNodeFacade<FRemovedOperator>;
	using FSinkNode = TNodeFacade<FSinkOperator>;

	FMetasoundFrontendClassName GetClassName(const FNodeClassMetadata& InMetadata)
	{
		return FMetasoundFrontendClassName(InMetadata.ClassName);
	}
} // namespace Metasound::Test::CookTransformTests

TEST_CLASS(MetasoundCookTransformTests, "Audio.Metasound.Frontend.CookTransforms")
{
	TStrongObjectPtr<UMetaSoundPatchBuilder> Builder;

	BEFORE_EACH()
	{
		using namespace Metasound;
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::CookTransformTests;

		// Registered only for this test so nothing else sees them.
		ASSERT_THAT(IsTrue(RegisterNode<FPassThroughNode>(ModuleInfo)));
		ASSERT_THAT(IsTrue(RegisterNode<FRemovedNode>(ModuleInfo)));
		ASSERT_THAT(IsTrue(RegisterNode<FSinkNode>(ModuleInfo)));

		INodeCookTransformRegistry& CookTransforms = INodeCookTransformRegistry::Get();
		TArray<FNodeCookPassThrough> PassThroughs;
		PassThroughs.Add({ InputName.Resolve(), OutputName.Resolve() });
		ASSERT_THAT(IsTrue(CookTransforms.RegisterCookTransform(GetClassName(FPassThroughOperator::GetNodeInfo()), 1, MakeShared<const FBypassNodeCookTransform>(MoveTemp(PassThroughs)))));
		ASSERT_THAT(IsTrue(CookTransforms.RegisterCookTransform(GetClassName(FRemovedOperator::GetNodeInfo()), 1, MakeShared<const FRemoveNodeCookTransform>())));

		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		Builder.Reset(UMetaSoundBuilderSubsystem::GetChecked().CreatePatchBuilder("CookTransformTest", Result));
		ASSERT_THAT(IsTrue(Builder.IsValid() && Result == EMetaSoundBuilderResult::Succeeded));
	}

	AFTER_EACH()
	{
		using namespace Metasound;
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::CookTransformTests;

		Builder.Reset();

		INodeCookTransformRegistry& CookTransforms = INodeCookTransformRegistry::Get();
		CookTransforms.UnregisterCookTransform(GetClassName(FPassThroughOperator::GetNodeInfo()), 1);
		CookTransforms.UnregisterCookTransform(GetClassName(FRemovedOperator::GetNodeInfo()), 1);

		UnregisterNode<FPassThroughNode>(ModuleInfo);
		UnregisterNode<FRemovedNode>(ModuleInfo);
		UnregisterNode<FSinkNode>(ModuleInfo);
	}

	FMetaSoundNodeHandle AddNode(const Metasound::FNodeClassMetadata& InMetadata)
	{
		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		const FMetaSoundNodeHandle Node = Builder->AddNodeByClassName(Metasound::Test::CookTransformTests::GetClassName(InMetadata), Result);
		if (!Assert.IsTrue(Result == EMetaSoundBuilderResult::Succeeded && Node.IsSet()))
		{
			return {};
		}
		return Node;
	}

	void Connect(const FMetaSoundNodeHandle& InFromNode, const FMetaSoundNodeHandle& InToNode)
	{
		using namespace Metasound::Test::CookTransformTests;

		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		Builder->ConnectNodes(InFromNode, OutputName, InToNode, InputName, Result);
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));
	}

	FMetaSoundBuilderNodeOutputHandle AddGraphInput()
	{
		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		const FMetaSoundBuilderNodeOutputHandle GraphInput = Builder->AddGraphInputNode("GraphIn", Metasound::GetMetasoundDataTypeName<float>(), FMetasoundFrontendLiteral(), Result);
		if (!Assert.IsTrue(Result == EMetaSoundBuilderResult::Succeeded))
		{
			return {};
		}
		return GraphInput;
	}

	FMetaSoundBuilderNodeInputHandle FindInput(const FMetaSoundNodeHandle& InNode)
	{
		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		const FMetaSoundBuilderNodeInputHandle Input = Builder->FindNodeInputByName(InNode, Metasound::Test::CookTransformTests::InputName, Result);
		if (!Assert.IsTrue(Result == EMetaSoundBuilderResult::Succeeded))
		{
			return {};
		}
		return Input;
	}

	float GetSinkDefault(const FMetaSoundNodeHandle& InSink)
	{
		const FMetasoundFrontendVertexLiteral* Default = Builder->GetConstBuilder().FindNodeInputDefault(InSink.NodeID, Metasound::Test::CookTransformTests::InputName);
		float Value = -1.0f;
		if (Assert.IsNotNull(Default) && Assert.IsTrue(Default->Value.TryGet(Value)))
		{
			return Value;
		}
		return -1.0f;
	}

	TEST_METHOD(Bypass_ConnectsInputSourceToOutputDestinations)
	{
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::CookTransformTests;

		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		const FMetaSoundBuilderNodeOutputHandle GraphInput = AddGraphInput();
		const FMetaSoundBuilderNodeInputHandle GraphOutput = Builder->AddGraphOutputNode("GraphOut", Metasound::GetMetasoundDataTypeName<float>(), FMetasoundFrontendLiteral(), Result);
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));

		const FMetaSoundNodeHandle PassThrough = AddNode(FPassThroughOperator::GetNodeInfo());
		Builder->ConnectNodes(GraphInput, FindInput(PassThrough), Result);
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));
		const FMetaSoundBuilderNodeOutputHandle PassThroughOutput = Builder->FindNodeOutputByName(PassThrough, OutputName, Result);
		Builder->ConnectNodes(PassThroughOutput, GraphOutput, Result);
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));

		FMetaSoundFrontendDocumentBuilder& DocBuilder = Builder->GetBuilder();
		ASSERT_THAT(IsTrue(DocBuilder.ApplyCookTransforms()));

		FMetasoundFrontendEdge Bypass;
		Bypass.FromNodeID = GraphInput.NodeID;
		Bypass.FromVertexID = GraphInput.VertexID;
		Bypass.ToNodeID = GraphOutput.NodeID;
		Bypass.ToVertexID = GraphOutput.VertexID;
		ASSERT_THAT(IsNull(DocBuilder.FindNode(PassThrough.NodeID)));
		ASSERT_THAT(IsTrue(DocBuilder.ContainsEdge(Bypass)));
		ASSERT_THAT(IsNull(DocBuilder.FindDependency(FNodeClassRegistryKey(FPassThroughOperator::GetNodeInfo()))));
	}

	TEST_METHOD(Bypass_UnconnectedInput_PassesNodeDefault)
	{
		using namespace Metasound::Test::CookTransformTests;

		const FMetaSoundNodeHandle PassThrough = AddNode(FPassThroughOperator::GetNodeInfo());
		const FMetaSoundNodeHandle Sink = AddNode(FSinkOperator::GetNodeInfo());
		Connect(PassThrough, Sink);

		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		Builder->SetNodeInputDefault(PassThrough, InputName, 0.5f, Result);
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));

		ASSERT_THAT(IsTrue(Builder->GetBuilder().ApplyCookTransforms()));

		ASSERT_THAT(IsNull(Builder->GetConstBuilder().FindNode(PassThrough.NodeID)));
		ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(GetSinkDefault(Sink), 0.5f)));
	}

	TEST_METHOD(Bypass_UnconnectedInput_PassesClassDefault)
	{
		using namespace Metasound::Test::CookTransformTests;

		const FMetaSoundNodeHandle PassThrough = AddNode(FPassThroughOperator::GetNodeInfo());
		const FMetaSoundNodeHandle Sink = AddNode(FSinkOperator::GetNodeInfo());
		Connect(PassThrough, Sink);

		ASSERT_THAT(IsTrue(Builder->GetBuilder().ApplyCookTransforms()));

		ASSERT_THAT(IsNull(Builder->GetConstBuilder().FindNode(PassThrough.NodeID)));
		ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(GetSinkDefault(Sink), ClassDefaultValue)));
	}

	TEST_METHOD(Bypass_PassThroughNotOnNode_KeepsNode)
	{
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::CookTransformTests;

		INodeCookTransformRegistry& CookTransforms = INodeCookTransformRegistry::Get();
		const FMetasoundFrontendClassName RemovedClassName = GetClassName(FRemovedOperator::GetNodeInfo());
		ASSERT_THAT(IsTrue(CookTransforms.UnregisterCookTransform(RemovedClassName, 1)));
		TArray<FNodeCookPassThrough> PassThroughs;
		PassThroughs.Add({ InputName.Resolve(), "Missing" });
		ASSERT_THAT(IsTrue(CookTransforms.RegisterCookTransform(RemovedClassName, 1, MakeShared<const FBypassNodeCookTransform>(MoveTemp(PassThroughs)))));

		const FMetaSoundNodeHandle Removed = AddNode(FRemovedOperator::GetNodeInfo());
		const FMetaSoundNodeHandle Sink = AddNode(FSinkOperator::GetNodeInfo());
		Connect(Removed, Sink);

		const FMetaSoundBuilderNodeInputHandle SinkInput = FindInput(Sink);
		FMetaSoundFrontendDocumentBuilder& DocBuilder = Builder->GetBuilder();
		TestRunner->AddExpectedMessagePlain(TEXT("which the node doesn't have with matching data types"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		ASSERT_THAT(IsFalse(DocBuilder.ApplyCookTransforms()));

		ASSERT_THAT(IsNotNull(DocBuilder.FindNode(Removed.NodeID)));
		ASSERT_THAT(IsTrue(DocBuilder.IsNodeInputConnected(SinkInput.NodeID, SinkInput.VertexID)));
	}

	TEST_METHOD(PerNodeTransform_PassesThroughOnlyWhereItsDataSays)
	{
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::CookTransformTests;

		INodeCookTransformRegistry& CookTransforms = INodeCookTransformRegistry::Get();
		const FMetasoundFrontendClassName RemovedClassName = GetClassName(FRemovedOperator::GetNodeInfo());
		ASSERT_THAT(IsTrue(CookTransforms.UnregisterCookTransform(RemovedClassName, 1)));
		ASSERT_THAT(IsTrue(CookTransforms.RegisterCookTransform(RemovedClassName, 1, MakeShared<const FPassConnectedInputCookTransform>())));

		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		const FMetaSoundBuilderNodeOutputHandle GraphInput = AddGraphInput();
		const FMetaSoundNodeHandle Connected = AddNode(FRemovedOperator::GetNodeInfo());
		const FMetaSoundNodeHandle Unconnected = AddNode(FRemovedOperator::GetNodeInfo());
		const FMetaSoundNodeHandle ConnectedSink = AddNode(FSinkOperator::GetNodeInfo());
		const FMetaSoundNodeHandle UnconnectedSink = AddNode(FSinkOperator::GetNodeInfo());
		Builder->ConnectNodes(GraphInput, FindInput(Connected), Result);
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));
		Connect(Connected, ConnectedSink);
		Connect(Unconnected, UnconnectedSink);

		const FMetaSoundBuilderNodeInputHandle ConnectedSinkInput = FindInput(ConnectedSink);
		const FMetaSoundBuilderNodeInputHandle UnconnectedSinkInput = FindInput(UnconnectedSink);
		FMetaSoundFrontendDocumentBuilder& DocBuilder = Builder->GetBuilder();
		ASSERT_THAT(IsTrue(DocBuilder.ApplyCookTransforms()));

		FMetasoundFrontendEdge Bypass;
		Bypass.FromNodeID = GraphInput.NodeID;
		Bypass.FromVertexID = GraphInput.VertexID;
		Bypass.ToNodeID = ConnectedSinkInput.NodeID;
		Bypass.ToVertexID = ConnectedSinkInput.VertexID;
		ASSERT_THAT(IsNull(DocBuilder.FindNode(Connected.NodeID)));
		ASSERT_THAT(IsNull(DocBuilder.FindNode(Unconnected.NodeID)));
		ASSERT_THAT(IsTrue(DocBuilder.ContainsEdge(Bypass)));
		ASSERT_THAT(IsFalse(DocBuilder.IsNodeInputConnected(UnconnectedSinkInput.NodeID, UnconnectedSinkInput.VertexID)));
	}

	TEST_METHOD(PerNodeTransform_ReadsGraphBeforeAnyNodeChanges)
	{
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::CookTransformTests;

		INodeCookTransformRegistry& CookTransforms = INodeCookTransformRegistry::Get();
		const FMetasoundFrontendClassName RemovedClassName = GetClassName(FRemovedOperator::GetNodeInfo());
		ASSERT_THAT(IsTrue(CookTransforms.UnregisterCookTransform(RemovedClassName, 1)));
		ASSERT_THAT(IsTrue(CookTransforms.RegisterCookTransform(RemovedClassName, 1, MakeShared<const FPassConnectedInputCookTransform>())));

		// Added first, so visited first. Bypassing it disconnects the next node's input, which that node's transform
		// must not see.
		const FMetaSoundNodeHandle PassThrough = AddNode(FPassThroughOperator::GetNodeInfo());
		const FMetaSoundNodeHandle Removed = AddNode(FRemovedOperator::GetNodeInfo());
		const FMetaSoundNodeHandle Sink = AddNode(FSinkOperator::GetNodeInfo());
		Connect(PassThrough, Removed);
		Connect(Removed, Sink);

		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		Builder->SetNodeInputDefault(PassThrough, InputName, 0.5f, Result);
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));

		FMetaSoundFrontendDocumentBuilder& DocBuilder = Builder->GetBuilder();
		ASSERT_THAT(IsTrue(DocBuilder.ApplyCookTransforms()));

		ASSERT_THAT(IsNull(DocBuilder.FindNode(PassThrough.NodeID)));
		ASSERT_THAT(IsNull(DocBuilder.FindNode(Removed.NodeID)));
		ASSERT_THAT(IsTrue(FMath::IsNearlyEqual(GetSinkDefault(Sink), 0.5f)));
	}

	TEST_METHOD(Remove_RemovesNodeAndItsEdges)
	{
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::CookTransformTests;

		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		const FMetaSoundBuilderNodeOutputHandle GraphInput = AddGraphInput();
		const FMetaSoundNodeHandle Removed = AddNode(FRemovedOperator::GetNodeInfo());
		const FMetaSoundNodeHandle Sink = AddNode(FSinkOperator::GetNodeInfo());
		Builder->ConnectNodes(GraphInput, FindInput(Removed), Result);
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));
		Connect(Removed, Sink);

		const FMetaSoundBuilderNodeInputHandle SinkInput = FindInput(Sink);
		FMetaSoundFrontendDocumentBuilder& DocBuilder = Builder->GetBuilder();
		ASSERT_THAT(IsTrue(DocBuilder.ApplyCookTransforms()));

		ASSERT_THAT(IsNull(DocBuilder.FindNode(Removed.NodeID)));
		ASSERT_THAT(IsNotNull(DocBuilder.FindNode(Sink.NodeID)));
		ASSERT_THAT(IsFalse(DocBuilder.IsNodeInputConnected(SinkInput.NodeID, SinkInput.VertexID)));
		ASSERT_THAT(IsFalse(DocBuilder.IsNodeOutputConnected(GraphInput.NodeID, GraphInput.VertexID)));
		ASSERT_THAT(IsNull(DocBuilder.FindDependency(FNodeClassRegistryKey(FRemovedOperator::GetNodeInfo()))));
		ASSERT_THAT(IsNotNull(DocBuilder.FindDependency(FNodeClassRegistryKey(FSinkOperator::GetNodeInfo()))));
	}

	TEST_METHOD(IncludeInCook_KeepsNodeAndDependency)
	{
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::CookTransformTests;

		const FMetaSoundNodeHandle Removed = AddNode(FRemovedOperator::GetNodeInfo());
		const FMetaSoundNodeHandle Sink = AddNode(FSinkOperator::GetNodeInfo());
		Connect(Removed, Sink);

		const FMetaSoundBuilderNodeInputHandle SinkInput = FindInput(Sink);
		FMetaSoundFrontendDocumentBuilder& DocBuilder = Builder->GetBuilder();
		ASSERT_THAT(IsTrue(DocBuilder.SetNodeIncludeInCook(Removed.NodeID, true)));
		ASSERT_THAT(IsFalse(DocBuilder.ApplyCookTransforms()));

		ASSERT_THAT(IsNotNull(DocBuilder.FindNode(Removed.NodeID)));
		ASSERT_THAT(IsTrue(DocBuilder.IsNodeInputConnected(SinkInput.NodeID, SinkInput.VertexID)));
		ASSERT_THAT(IsNotNull(DocBuilder.FindDependency(FNodeClassRegistryKey(FRemovedOperator::GetNodeInfo()))));
	}

	TEST_METHOD(IncludeInCook_SurvivesNodeReplacement)
	{
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::CookTransformTests;

		const FMetaSoundNodeHandle Removed = AddNode(FRemovedOperator::GetNodeInfo());
		FMetaSoundFrontendDocumentBuilder& DocBuilder = Builder->GetBuilder();
		ASSERT_THAT(IsTrue(DocBuilder.SetNodeIncludeInCook(Removed.NodeID, true)));

		// Removes the node and adds it back with the same ID, as auto-update does.
		const FNodeClassRegistryKey RemovedKey(FRemovedOperator::GetNodeInfo());
		ASSERT_THAT(IsTrue(DocBuilder.ReplaceDependency(RemovedKey, RemovedKey)));

		const FMetasoundFrontendNode* Node = DocBuilder.FindNode(Removed.NodeID);
		ASSERT_THAT(IsNotNull(Node));
		ASSERT_THAT(IsTrue(Node->bIncludeInCook));

		ASSERT_THAT(IsFalse(DocBuilder.ApplyCookTransforms()));
		ASSERT_THAT(IsNotNull(DocBuilder.FindNode(Removed.NodeID)));
	}

	TEST_METHOD(NoCookTransforms_LeavesDocumentUnchanged)
	{
		using namespace Metasound::Test::CookTransformTests;

		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		const FMetaSoundBuilderNodeOutputHandle GraphInput = AddGraphInput();
		const FMetaSoundNodeHandle Sink = AddNode(FSinkOperator::GetNodeInfo());
		const FMetaSoundBuilderNodeInputHandle SinkInput = FindInput(Sink);
		Builder->ConnectNodes(GraphInput, SinkInput, Result);
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));

		FMetaSoundFrontendDocumentBuilder& DocBuilder = Builder->GetBuilder();
		ASSERT_THAT(IsFalse(DocBuilder.ApplyCookTransforms()));

		ASSERT_THAT(IsNotNull(DocBuilder.FindNode(Sink.NodeID)));
		ASSERT_THAT(IsTrue(DocBuilder.IsNodeInputConnected(SinkInput.NodeID, SinkInput.VertexID)));
	}

	TEST_METHOD(Registry_HoldsOneTransformPerClassAndUnregisters)
	{
		using namespace Metasound::Frontend;
		using namespace Metasound::Test::CookTransformTests;

		INodeCookTransformRegistry& CookTransforms = INodeCookTransformRegistry::Get();
		const FMetasoundFrontendClassName RemovedClassName = GetClassName(FRemovedOperator::GetNodeInfo());

		ASSERT_THAT(IsFalse(CookTransforms.RegisterCookTransform(RemovedClassName, 1, MakeShared<const FRemoveNodeCookTransform>())));
		ASSERT_THAT(IsTrue(CookTransforms.FindCookTransform(RemovedClassName, 1).IsValid()));
		ASSERT_THAT(IsFalse(CookTransforms.FindCookTransform(RemovedClassName, 2).IsValid()));

		ASSERT_THAT(IsTrue(CookTransforms.UnregisterCookTransform(RemovedClassName, 1)));
		ASSERT_THAT(IsFalse(CookTransforms.FindCookTransform(RemovedClassName, 1).IsValid()));
	}

	TEST_METHOD(PrintLog_OffersSeverityAndBuildsConfiguration)
	{
		using namespace Metasound;
		using namespace Metasound::Frontend;

		const FMetasoundFrontendClassName PrintLogClassName("Print Log", "Print Log", GetMetasoundDataTypeName<float>());
		const TInstancedStruct<FMetaSoundFrontendNodeConfiguration> Configuration = INodeClassRegistry::GetChecked().CreateFrontendNodeConfiguration(FNodeClassRegistryKey(EMetasoundFrontendClassType::External, PrintLogClassName, 1, 0));
		const FMetaSoundPrintLogNodeConfiguration* PrintLogConfiguration = Configuration.GetPtr<FMetaSoundPrintLogNodeConfiguration>();
		ASSERT_THAT(IsNotNull(PrintLogConfiguration));
		ASSERT_THAT(IsTrue(PrintLogConfiguration->Severity == EMetaSoundPrintLogSeverity::Display));
		ASSERT_THAT(IsTrue(PrintLogConfiguration->Builds == static_cast<int32>(EMetaSoundPrintLogBuilds::Debug | EMetaSoundPrintLogBuilds::Development)));
		ASSERT_THAT(IsTrue(PrintLogConfiguration->GetOperatorData().IsValid()));
	}

	TEST_METHOD(PrintLog_IsDevelopmentAndRemovedInCook)
	{
		using namespace Metasound;
		using namespace Metasound::Frontend;

		const FMetasoundFrontendClassName PrintLogClassName("Print Log", "Print Log", GetMetasoundDataTypeName<float>());
		FMetasoundFrontendClass PrintLogClass;
		ASSERT_THAT(IsTrue(INodeClassRegistry::GetFrontendClassFromRegistered(FNodeClassRegistryKey(EMetasoundFrontendClassType::External, PrintLogClassName, 1, 0), PrintLogClass)));
		ASSERT_THAT(IsTrue(EnumHasAnyFlags(PrintLogClass.Metadata.GetAccessFlags(), EMetasoundFrontendClassAccessFlags::Development)));
		ASSERT_THAT(IsTrue(INodeCookTransformRegistry::Get().FindCookTransform(PrintLogClassName, 1).IsValid()));

		EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
		const FMetaSoundNodeHandle PrintLog = Builder->AddNodeByClassName(PrintLogClassName, Result);
		ASSERT_THAT(IsTrue(Result == EMetaSoundBuilderResult::Succeeded));

		FMetaSoundFrontendDocumentBuilder& DocBuilder = Builder->GetBuilder();
		ASSERT_THAT(IsTrue(DocBuilder.ApplyCookTransforms()));
		ASSERT_THAT(IsNull(DocBuilder.FindNode(PrintLog.NodeID)));
	}
};

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITORONLY_DATA
