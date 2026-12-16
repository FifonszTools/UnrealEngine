// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "CQTest.h"

#include "Editor.h"
#include "HAL/FileManager.h"
#include "Metasound.h"
#include "MetaSoundEditorTestUtils.h"
#include "MetasoundAssetBase.h"
#include "MetasoundBuilderSubsystem.h"
#include "MetasoundDocumentInterface.h"
#include "MetasoundDynamicInterfaceNodeConfiguration.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendDocumentBuilder.h"
#include "MetasoundFrontendDocumentBuilderRegistry.h"
#include "MetasoundFrontendLiteral.h"
#include "MetasoundFrontendNodeClassRegistry.h"
#include "MetasoundNodeConfigInlineTestNode.h"
#include "MetasoundPrimitives.h"
#include "MetasoundVertex.h"
#include "Misc/PackageName.h"
#include "Misc/ScopeExit.h"
#include "ScopedTransaction.h"
#include "StructUtils/InstancedStruct.h"
#include "UObject/Linker.h"
#include "UObject/Package.h"
#include "UObject/SavePackage.h"
#include "UObject/UnrealType.h"

// Covers the sub-interface count edits of FMetaSoundDynamicInterfaceNodeConfiguration applied through
// FMetaSoundFrontendDocumentBuilder::SetNodeConfiguration, and the GraphCore sub-interface queries they read.
// Instances are appended and removed from the end only, so no vertex is renamed.

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS

namespace Metasound::Test::NodeSubInterfaceCount
{
	using namespace Metasound::Test::NodeConfigInline;

	// Owns a transient patch builder, and releases its document from the builder registry when it goes out of scope.
	class FScopedPatchBuilder
	{
	public:
		explicit FScopedPatchBuilder(FName InBuilderName)
		{
			EMetaSoundBuilderResult Result = EMetaSoundBuilderResult::Failed;
			UMetaSoundPatchBuilder* NewBuilder = UMetaSoundBuilderSubsystem::GetChecked().CreatePatchBuilder(InBuilderName, Result);
			if (NewBuilder && Result == EMetaSoundBuilderResult::Succeeded)
			{
				PatchBuilder = NewBuilder;
				ClassName = NewBuilder->GetConstBuilder().GetConstDocumentChecked().RootGraph.Metadata.GetClassName();
			}
		}

		~FScopedPatchBuilder()
		{
			if (PatchBuilder)
			{
				Frontend::IDocumentBuilderRegistry::GetChecked().FinishBuilding(ClassName);
			}
		}

		bool IsValid() const
		{
			return PatchBuilder != nullptr;
		}

		FMetaSoundFrontendDocumentBuilder& Get() const
		{
			return PatchBuilder->GetBuilder();
		}

		UMetaSoundPatchBuilder& GetPatchBuilder() const
		{
			return *PatchBuilder;
		}

	private:
		TObjectPtr<UMetaSoundPatchBuilder> PatchBuilder;
		FMetasoundFrontendClassName ClassName;
	};

	TInstancedStruct<FMetaSoundFrontendNodeConfiguration> MakeConfiguration(uint32 InChannels, FName InType)
	{
		TInstancedStruct<FMetaSoundFrontendNodeConfiguration> Configuration = TInstancedStruct<FMetaSoundFrontendNodeConfiguration>::Make<FMetaSoundDynamicInterfaceNodeConfiguration>();
		FMetaSoundDynamicInterfaceNodeConfiguration& DynamicConfiguration = Configuration.GetMutable<FMetaSoundDynamicInterfaceNodeConfiguration>();
		DynamicConfiguration.VariantSelections.Add(TestNode::TypeVariantName, InType);
		DynamicConfiguration.SubInterfaceCounts.Add(TestNode::ChannelsName, InChannels);
		return Configuration;
	}

	// Adds a test node with the given configuration. Returns an invalid ID on failure.
	FGuid AddTestNode(FMetaSoundFrontendDocumentBuilder& InBuilder, uint32 InChannels, FName InType)
	{
		const FMetasoundFrontendNode* Node = InBuilder.AddNodeByClassName(TestNode::ClassName, 1);
		if (!Node)
		{
			return { };
		}
		const FGuid NodeID = Node->GetID();
		return InBuilder.SetNodeConfiguration(NodeID, MakeConfiguration(InChannels, InType)) ? NodeID : FGuid();
	}

	FGuid FindInputID(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, FName InName)
	{
		const FMetasoundFrontendVertex* Vertex = InBuilder.FindNodeInput(InNodeID, InName);
		return Vertex ? Vertex->VertexID : FGuid();
	}

	FGuid FindOutputID(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, FName InName)
	{
		const FMetasoundFrontendVertex* Vertex = InBuilder.FindNodeOutput(InNodeID, InName);
		return Vertex ? Vertex->VertexID : FGuid();
	}

	bool TryConnect(FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InFromNodeID, FName InOutputName, const FGuid& InToNodeID, FName InInputName)
	{
		FMetasoundFrontendEdge Edge;
		Edge.FromNodeID = InFromNodeID;
		Edge.FromVertexID = FindOutputID(InBuilder, InFromNodeID, InOutputName);
		Edge.ToNodeID = InToNodeID;
		Edge.ToVertexID = FindInputID(InBuilder, InToNodeID, InInputName);
		if (!InBuilder.CanAddEdge(Edge))
		{
			return false;
		}
		InBuilder.AddEdge(MoveTemp(Edge));
		return true;
	}

	int32 NumEdges(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, const FGuid& InVertexID)
	{
		return InVertexID.IsValid() ? InBuilder.FindEdges(InNodeID, InVertexID).Num() : 0;
	}

	TInstancedStruct<FMetaSoundFrontendNodeConfiguration> CopyConfiguration(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID)
	{
		return TInstancedStruct<FMetaSoundFrontendNodeConfiguration>(InBuilder.FindNodeConfiguration(InNodeID));
	}

	// Names the properties of InStruct that differ between the two values. Transient properties are skipped, because a load does
	// not restore them. A value that Identical rejects but that exports to the same text, such as an equal FText, counts as equal.
	TArray<FString> FindChangedSavedProperties(const UScriptStruct& InStruct, const void* InSaved, const void* InLoaded)
	{
		TArray<FString> Changed;
		for (TFieldIterator<FProperty> It(&InStruct); It; ++It)
		{
			if (It->HasAnyPropertyFlags(CPF_Transient) || It->Identical_InContainer(InSaved, InLoaded, 0, PPF_None))
			{
				continue;
			}

			FString SavedText;
			FString LoadedText;
			It->ExportText_InContainer(0, SavedText, InSaved, nullptr, nullptr, PPF_None);
			It->ExportText_InContainer(0, LoadedText, InLoaded, nullptr, nullptr, PPF_None);
			if (SavedText != LoadedText)
			{
				Changed.Add(It->GetName());
			}
		}
		return Changed;
	}

	const FMetasoundFrontendClass* FindClass(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID)
	{
		const FMetasoundFrontendNode* Node = InBuilder.FindNode(InNodeID);
		return Node ? InBuilder.FindDependency(Node->ClassID) : nullptr;
	}

	// Sets the channel count on a copy of the node's configuration and applies it. Returns false if either step fails.
	bool SetChannelCount(FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, uint32 InCount)
	{
		const FMetasoundFrontendClass* Class = FindClass(InBuilder, InNodeID);
		TInstancedStruct<FMetaSoundFrontendNodeConfiguration> Configuration = CopyConfiguration(InBuilder, InNodeID);
		FMetaSoundDynamicInterfaceNodeConfiguration* Dynamic = Configuration.GetMutablePtr<FMetaSoundDynamicInterfaceNodeConfiguration>();
		return Class && Dynamic && Dynamic->TrySetSubInterfaceCount(*Class, TestNode::ChannelsName, InCount)
			&& InBuilder.SetNodeConfiguration(InNodeID, MoveTemp(Configuration));
	}

	bool HasUniqueVertexIDs(const TArray<FMetasoundFrontendVertex>& InVertices)
	{
		TSet<FGuid> IDs;
		for (const FMetasoundFrontendVertex& Vertex : InVertices)
		{
			bool bAlreadyInSet = false;
			IDs.Add(Vertex.VertexID, &bAlreadyInSet);
			if (bAlreadyInSet)
			{
				return false;
			}
		}
		return true;
	}

	// Returns the display name of a vertex in a core vertex interface, or "<missing>" if the vertex does not exist.
	template<typename InterfaceType>
	FString GetCoreDisplayName(const InterfaceType& InInterface, const FVertexName& InVertexName)
	{
		const auto* Vertex = InInterface.Find(InVertexName);
		return Vertex ? Vertex->Metadata.DisplayName.ToString() : FString(TEXT("<missing>"));
	}

	// Returns the display name of a node input in the node's configured class interface (what the editor shows on the pin),
	// or "<missing>" if the input does not exist.
	FString GetNodeInputDisplayName(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, FName InVertexName)
	{
		const FMetasoundFrontendNode* Node = InBuilder.FindNode(InNodeID);
		const FMetasoundFrontendClass* Class = FindClass(InBuilder, InNodeID);
		if (!Node || !Class)
		{
			return TEXT("<missing>");
		}
		const FMetasoundFrontendClassInput* Input = Class->GetInterfaceForNode(*Node).Inputs.FindByPredicate(
			[InVertexName](const FMetasoundFrontendClassInput& InInput) { return InInput.Name == InVertexName; });
		return Input ? Input->Metadata.GetDisplayName().ToString() : FString(TEXT("<missing>"));
	}

	// Returns the display name of a node output in the node's configured class interface, or "<missing>" if the output does not exist.
	FString GetNodeOutputDisplayName(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, FName InVertexName)
	{
		const FMetasoundFrontendNode* Node = InBuilder.FindNode(InNodeID);
		const FMetasoundFrontendClass* Class = FindClass(InBuilder, InNodeID);
		if (!Node || !Class)
		{
			return TEXT("<missing>");
		}
		const FMetasoundFrontendClassOutput* Output = Class->GetInterfaceForNode(*Node).Outputs.FindByPredicate(
			[InVertexName](const FMetasoundFrontendClassOutput& InOutput) { return InOutput.Name == InVertexName; });
		return Output ? Output->Metadata.GetDisplayName().ToString() : FString(TEXT("<missing>"));
	}

	// Lists the node's vertices in order: the node interface's names and IDs, and the class interface override's names and data
	// types. Two calls return the same text only if the node's structure did not change between them.
	FString DescribeNodeStructure(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID)
	{
		const FMetasoundFrontendNode* Node = InBuilder.FindNode(InNodeID);
		if (!Node)
		{
			return TEXT("<missing>");
		}

		TArray<FString> Parts;
		for (const FMetasoundFrontendVertex& Input : Node->Interface.Inputs)
		{
			Parts.Add(FString::Printf(TEXT("in %s %s"), *Input.Name.ToString(), *Input.VertexID.ToString()));
		}
		for (const FMetasoundFrontendVertex& Output : Node->Interface.Outputs)
		{
			Parts.Add(FString::Printf(TEXT("out %s %s"), *Output.Name.ToString(), *Output.VertexID.ToString()));
		}
		if (const FMetasoundFrontendClassInterface* Override = Node->ClassInterfaceOverride.GetPtr())
		{
			for (const FMetasoundFrontendClassInput& Input : Override->Inputs)
			{
				Parts.Add(FString::Printf(TEXT("override in %s %s"), *Input.Name.ToString(), *Input.TypeName.ToString()));
			}
			for (const FMetasoundFrontendClassOutput& Output : Override->Outputs)
			{
				Parts.Add(FString::Printf(TEXT("override out %s %s"), *Output.Name.ToString(), *Output.TypeName.ToString()));
			}
		}
		return FString::Join(Parts, TEXT(", "));
	}

	// Builds a patch builder's document into a patch in its own package under /Temp, which maps to a folder on disk. SaveAndReload
	// saves the patch and loads it back from the file. Going out of scope finishes the patch's builders and removes every package it
	// made and the file.
	class FScopedPatchPackage
	{
	public:
		FScopedPatchPackage(const FScopedPatchBuilder& InPatchBuilder, const FString& InBaseName, EObjectFlags InPatchFlags = RF_NoFlags)
			: PackageName(FString::Printf(TEXT("/Temp/%s_%s"), *InBaseName, *FGuid::NewGuid().ToString(EGuidFormats::Digits)))
			, AssetName(InBaseName + TEXT("Patch"))
		{
			Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
			UPackage* Package = CreatePackage(*PackageName);
			Packages.Add(Package);
			Patch = NewObject<UMetaSoundPatch>(Package, *AssetName, RF_Public | RF_Standalone | InPatchFlags);

			FMetaSoundBuilderOptions Options;
			Options.Name = FName(AssetName);
			Options.ExistingMetaSound = Patch;
			Options.bForceUniqueClassName = true;
			Options.bAddToRegistry = false;
			InPatchBuilder.GetPatchBuilder().Build(Options);
			ClassName = GetDocument().RootGraph.Metadata.GetClassName();
		}

		~FScopedPatchPackage()
		{
			Frontend::IDocumentBuilderRegistry::GetChecked().FinishBuilding(ClassName);
			for (UPackage* Package : Packages)
			{
				if (UMetaSoundPatch* PackagePatch = FindObject<UMetaSoundPatch>(Package, *AssetName))
				{
					FMetasoundAssetBase* Asset = static_cast<FMetasoundAssetBase*>(PackagePatch);
					if (Asset->IsRegistered())
					{
						Frontend::INodeClassRegistry::Get()->WaitForAsyncGraphRegistration(Asset->GetGraphRegistryKey());
						Asset->UnregisterGraphWithFrontend();
					}
					PackagePatch->ClearFlags(RF_Public | RF_Standalone);
					PackagePatch->MarkAsGarbage();
				}
				ResetLoaders(Package);
				Package->MarkAsGarbage();
			}
			IFileManager::Get().Delete(*Filename, false, true, true);
		}

		FScopedPatchPackage(const FScopedPatchPackage&) = delete;
		FScopedPatchPackage& operator=(const FScopedPatchPackage&) = delete;

		// The current patch: the one built in the constructor, or the one SaveAndReload loaded last.
		UMetaSoundPatch* Get() const
		{
			return Patch;
		}

		const FMetasoundFrontendDocument& GetDocument() const
		{
			return static_cast<const IMetaSoundDocumentInterface*>(Patch)->GetConstDocument();
		}

		// The builder of the current patch. Look it up again after a reload or an undo, which replace the builder.
		FMetaSoundFrontendDocumentBuilder& GetBuilder() const
		{
			return Frontend::IDocumentBuilderRegistry::GetChecked().FindOrBeginBuilding(Patch);
		}

		// Saves the current patch to the file, moves its package aside so the load reads the file instead of finding the package in
		// memory, and loads the file into a new package. The loaded patch becomes the current patch. Returns false on failure.
		bool SaveAndReload()
		{
			UPackage* SavedPackage = Patch->GetPackage();

			// A package loaded from the file keeps it open. Detaching the loader lets the save replace the file.
			ResetLoaders(SavedPackage);
			FSavePackageArgs SaveArgs;
			SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
			if (!UPackage::SavePackage(SavedPackage, Patch, *Filename, SaveArgs))
			{
				return false;
			}

			SavedPackage->Rename(*MakeUniqueObjectName(nullptr, UPackage::StaticClass(), "NodeSubInterfaceDisplayNameOld").ToString(), nullptr,
				REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);

			UPackage* LoadedPackage = LoadPackage(nullptr, *PackageName, LOAD_None);
			if (!LoadedPackage)
			{
				return false;
			}
			Packages.Add(LoadedPackage);

			UMetaSoundPatch* LoadedPatch = FindObject<UMetaSoundPatch>(LoadedPackage, *AssetName);
			if (!LoadedPatch || (LoadedPatch == Patch))
			{
				return false;
			}
			Patch = LoadedPatch;
			return true;
		}

	private:
		FString PackageName;
		FString AssetName;
		FString Filename;
		FMetasoundFrontendClassName ClassName;
		TArray<UPackage*> Packages;
		UMetaSoundPatch* Patch = nullptr;
	};

	// A class interface with one expandable and one single-instance sub-interface, both with authored display names.
	//   "Gates" (max 4): input "Gate"
	//   "Solo"  (max 1): input "Single"
	namespace DisplayNameInterface
	{
		inline const FName GatesName = "Gates";
		inline const FName SoloName = "Solo";
		inline const FVertexName GateInputName = "Gate";
		inline const FVertexName SingleInputName = "Single";

		inline FClassInterface CreateClassInterface()
		{
			return Metasound::CreateClassInterface(
				FSubInterfaceDescription{ GatesName, 1, 4, 2 },
				FSubInterface(FLazyName(GatesName),
					TInputDataVertex<float>(GateInputName, FDataVertexMetadata{ INVTEXT("Gate input"), INVTEXT("Gate") })),
				FSubInterfaceDescription{ SoloName, 1, 1, 1 },
				FSubInterface(FLazyName(SoloName),
					TInputDataVertex<float>(SingleInputName, FDataVertexMetadata{ INVTEXT("Single input"), INVTEXT("Single") })));
		}
	}
} // namespace Metasound::Test::NodeSubInterfaceCount

TEST_CLASS(MetasoundNodeSubInterfaceCountTests, "Audio.Metasound.Builder.NodeSubInterfaceCount")
{
	BEFORE_EACH()
	{
		Metasound::Test::NodeConfigInline::TestNode::Register();
	}

	AFTER_EACH()
	{
		Metasound::Test::NodeConfigInline::TestNode::Unregister();
	}

	// Removing the last of 3 instances drops its vertices with their edges. The earlier instances keep their vertex IDs, edges and
	// input defaults.
	TEST_METHOD(RemoveLastInstance_KeepsEarlierEdgesDefaultsAndIDs)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeSubInterfaceCount;

		FScopedPatchBuilder PatchBuilder("NodeSubInterfaceCountRemoveLast");
		ASSERT_THAT(IsTrue(PatchBuilder.IsValid(), TEXT("CreatePatchBuilder succeeded")));
		FMetaSoundFrontendDocumentBuilder& Builder = PatchBuilder.Get();

		const FName FloatName = GetMetasoundDataTypeName<float>();
		const FGuid SourceID = AddTestNode(Builder, 1, FloatName);
		const FGuid TargetID = AddTestNode(Builder, 3, FloatName);
		const FGuid SinkID = AddTestNode(Builder, 2, FloatName);
		ASSERT_THAT(IsTrue(SourceID.IsValid() && TargetID.IsValid() && SinkID.IsValid(), TEXT("The test nodes are added")));

		const FName In0 = TestNode::ChannelInputName;
		const FName In1 = GetInstanceName(TestNode::ChannelInputName, 1);
		const FName In2 = GetInstanceName(TestNode::ChannelInputName, 2);
		const FName Out1 = GetInstanceName(TestNode::ChannelOutputName, 1);
		const FName Out2 = GetInstanceName(TestNode::ChannelOutputName, 2);
		ASSERT_THAT(IsTrue(TryConnect(Builder, SourceID, TestNode::ChannelOutputName, TargetID, In0), TEXT("Instance 0 input is connected")));
		ASSERT_THAT(IsTrue(TryConnect(Builder, SourceID, TestNode::ChannelOutputName, TargetID, In2), TEXT("Instance 2 input is connected")));
		ASSERT_THAT(IsTrue(TryConnect(Builder, TargetID, Out1, SinkID, TestNode::ChannelInputName), TEXT("Instance 1 output is connected")));
		ASSERT_THAT(IsTrue(TryConnect(Builder, TargetID, Out2, SinkID, GetInstanceName(TestNode::ChannelInputName, 1)), TEXT("Instance 2 output is connected")));

		FMetasoundFrontendLiteral Default;
		Default.Set(0.5f);
		const FGuid In0ID = FindInputID(Builder, TargetID, In0);
		const FGuid In1ID = FindInputID(Builder, TargetID, In1);
		const FGuid Out1ID = FindOutputID(Builder, TargetID, Out1);
		const FGuid Out2ID = FindOutputID(Builder, TargetID, Out2);
		ASSERT_THAT(IsTrue(Builder.SetNodeInputDefault(TargetID, In1ID, Default), TEXT("Instance 1 input gets a default")));

		ASSERT_THAT(IsTrue(SetChannelCount(Builder, TargetID, 2), TEXT("The last instance is removed")));

		ASSERT_THAT(IsNull(Builder.FindNodeInput(TargetID, In2), TEXT("Input 2 is gone")));
		ASSERT_THAT(IsNull(Builder.FindNodeOutput(TargetID, Out2), TEXT("Output 2 is gone")));
		ASSERT_THAT(IsTrue(FindInputID(Builder, TargetID, In0) == In0ID && FindInputID(Builder, TargetID, In1) == In1ID, TEXT("The earlier inputs keep their IDs")));
		ASSERT_THAT(IsTrue(FindOutputID(Builder, TargetID, Out1) == Out1ID, TEXT("The earlier output keeps its ID")));
		ASSERT_THAT(AreEqual(NumEdges(Builder, TargetID, In0ID), 1, TEXT("Instance 0 keeps its edge")));
		ASSERT_THAT(AreEqual(NumEdges(Builder, TargetID, Out1ID), 1, TEXT("Instance 1 keeps its output edge")));
		ASSERT_THAT(AreEqual(NumEdges(Builder, TargetID, Out2ID), 0, TEXT("The removed output's edge is gone")));
		ASSERT_THAT(AreEqual(Builder.GetConstDocumentChecked().RootGraph.GetConstDefaultGraph().Edges.Num(), 2, TEXT("Only the two kept edges remain")));
		const FMetasoundFrontendVertexLiteral* KeptDefault = Builder.FindNodeInputDefault(TargetID, In1ID);
		float KeptValue = 0.0f;
		ASSERT_THAT(IsTrue(KeptDefault && KeptDefault->Value.TryGet(KeptValue) && KeptValue == 0.5f, TEXT("Instance 1 keeps its default")));
	}

	// Appending keeps the existing vertex IDs. Removing and appending again gives every vertex its own ID.
	TEST_METHOD(AppendAfterRemove_KeepsVertexIDsUnique)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeSubInterfaceCount;

		FScopedPatchBuilder PatchBuilder("NodeSubInterfaceCountAppend");
		ASSERT_THAT(IsTrue(PatchBuilder.IsValid(), TEXT("CreatePatchBuilder succeeded")));
		FMetaSoundFrontendDocumentBuilder& Builder = PatchBuilder.Get();

		const FGuid TargetID = AddTestNode(Builder, 2, GetMetasoundDataTypeName<float>());
		ASSERT_THAT(IsTrue(TargetID.IsValid(), TEXT("The test node is added")));
		const FName In1 = GetInstanceName(TestNode::ChannelInputName, 1);
		const FGuid In0ID = FindInputID(Builder, TargetID, TestNode::ChannelInputName);
		const FGuid In1ID = FindInputID(Builder, TargetID, In1);

		ASSERT_THAT(IsTrue(SetChannelCount(Builder, TargetID, 3), TEXT("An instance is appended")));
		ASSERT_THAT(IsTrue(FindInputID(Builder, TargetID, TestNode::ChannelInputName) == In0ID && FindInputID(Builder, TargetID, In1) == In1ID, TEXT("Appending keeps the existing IDs")));
		ASSERT_THAT(IsTrue(FindInputID(Builder, TargetID, GetInstanceName(TestNode::ChannelInputName, 2)).IsValid(), TEXT("The appended input exists")));

		ASSERT_THAT(IsTrue(SetChannelCount(Builder, TargetID, 1), TEXT("Two instances are removed")));
		ASSERT_THAT(IsTrue(SetChannelCount(Builder, TargetID, 3), TEXT("Two instances are appended again")));
		const FMetasoundFrontendNode* Node = Builder.FindNode(TargetID);
		ASSERT_THAT(IsNotNull(Node));
		ASSERT_THAT(IsTrue(HasUniqueVertexIDs(Node->Interface.Inputs), TEXT("Every input has its own vertex ID")));
		ASSERT_THAT(IsTrue(HasUniqueVertexIDs(Node->Interface.Outputs), TEXT("Every output has its own vertex ID")));
	}

	// The configuration's count edits respect the sub-interface's min and max.
	TEST_METHOD(SubInterfaceCountEdits_RespectMinAndMax)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeSubInterfaceCount;

		FScopedPatchBuilder PatchBuilder("NodeSubInterfaceCountCounts");
		ASSERT_THAT(IsTrue(PatchBuilder.IsValid(), TEXT("CreatePatchBuilder succeeded")));
		FMetaSoundFrontendDocumentBuilder& Builder = PatchBuilder.Get();

		const FGuid TargetID = AddTestNode(Builder, 2, GetMetasoundDataTypeName<float>());
		const FMetasoundFrontendClass* Class = FindClass(Builder, TargetID);
		ASSERT_THAT(IsNotNull(Class));

		TInstancedStruct<FMetaSoundFrontendNodeConfiguration> Configuration = CopyConfiguration(Builder, TargetID);
		FMetaSoundDynamicInterfaceNodeConfiguration& Dynamic = Configuration.GetMutable<FMetaSoundDynamicInterfaceNodeConfiguration>();
		ASSERT_THAT(AreEqual(Dynamic.GetSubInterfaceCount(*Class, TestNode::TapsName), 1u, TEXT("An unset count is the default")));
		ASSERT_THAT(IsFalse(Dynamic.CanSetSubInterfaceCount(*Class, TestNode::ChannelsName, 9), TEXT("Above max is refused")));
		ASSERT_THAT(IsFalse(Dynamic.CanSetSubInterfaceCount(*Class, TestNode::ChannelsName, 0), TEXT("Below min is refused")));
		ASSERT_THAT(IsFalse(Dynamic.TrySetSubInterfaceCount(*Class, TestNode::ChannelsName, 2), TEXT("The same count changes nothing")));
		ASSERT_THAT(IsFalse(Dynamic.CanSetSubInterfaceCount(*Class, FName("Missing"), 1), TEXT("An unknown sub-interface is refused")));
		ASSERT_THAT(IsTrue(Dynamic.TrySetSubInterfaceCount(*Class, TestNode::ChannelsName, 8)));
		ASSERT_THAT(AreEqual(Dynamic.GetSubInterfaceCount(*Class, TestNode::ChannelsName), 8u));

		ASSERT_THAT(IsTrue(Dynamic.TrySetSubInterfaceCount(*Class, TestNode::TapsName, 0), TEXT("The last tap is removed")));
		ASSERT_THAT(AreEqual(Dynamic.GetSubInterfaceCount(*Class, TestNode::TapsName), 0u, TEXT("Taps is at its minimum")));
	}

	// The vertex interface answers which instance holds a vertex, and how many instances a sub-interface has.
	TEST_METHOD(GraphCoreQueries_FindInstancesAndCounts)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeConfigInline;

		const FClassInterface ClassInterface = TestNode::CreateClassInterface();
		const TMap<FName, uint32> Counts { { TestNode::ChannelsName, 3 }, { TestNode::TapsName, 2 } };
		const TMap<FName, FName> Selections { { TestNode::TypeVariantName, GetMetasoundDataTypeName<float>() } };
		const FVertexInterface VertexInterface = ClassInterface.CreateVertexInterface(Counts, Selections);

		const FInputVertexInterface& Inputs = VertexInterface.GetInputInterface();
		const FOutputVertexInterface& Outputs = VertexInterface.GetOutputInterface();
		ASSERT_THAT(AreEqual(Inputs.FindSubInterfaceInstanceIndex(TestNode::ChannelsName, TestNode::ChannelInputName), 0));
		ASSERT_THAT(AreEqual(Inputs.FindSubInterfaceInstanceIndex(TestNode::ChannelsName, GetInstanceName(TestNode::ChannelInputName, 2)), 2));
		ASSERT_THAT(AreEqual(Outputs.FindSubInterfaceInstanceIndex(TestNode::ChannelsName, GetInstanceName(TestNode::ChannelOutputName, 1)), 1));
		ASSERT_THAT(AreEqual(Inputs.FindSubInterfaceInstanceIndex(TestNode::ChannelsName, TestNode::ValueInputName), INDEX_NONE,
			TEXT("A vertex outside the sub-interface has no instance")));
		ASSERT_THAT(AreEqual(Inputs.FindSubInterfaceInstanceIndex(TestNode::TapsName, GetInstanceName(TestNode::ChannelInputName, 1)), INDEX_NONE,
			TEXT("Another sub-interface's vertex has no instance")));
		ASSERT_THAT(AreEqual(Inputs.FindSubInterfaceInstanceIndex(TestNode::TapsName, GetInstanceName(TestNode::TapInputName, 1)), 1));

		ASSERT_THAT(AreEqual(Inputs.GetNumSubInterfaceInstances(TestNode::TapsName), 2));
		ASSERT_THAT(AreEqual(Outputs.GetNumSubInterfaceInstances(TestNode::TapsName), 0, TEXT("Taps has no outputs")));
		ASSERT_THAT(AreEqual(VertexInterface.GetNumSubInterfaceInstances(TestNode::TapsName), 2, TEXT("An inputs-only sub-interface counts its inputs")));
		ASSERT_THAT(AreEqual(VertexInterface.GetNumSubInterfaceInstances(TestNode::ChannelsName), 3));

		const FVertexInterface Clamped = ClassInterface.CreateVertexInterface(TMap<FName, uint32> { { TestNode::ChannelsName, 100 } }, Selections);
		ASSERT_THAT(AreEqual(Clamped.GetNumSubInterfaceInstances(TestNode::ChannelsName), 8, TEXT("The count is clamped to max")));
		ASSERT_THAT(AreEqual(Clamped.GetNumSubInterfaceInstances(TestNode::TapsName), 1, TEXT("An unset count is the default")));
	}

	// Removes the last of 4 instances, saves the patch to disk, and loads it into a fresh package. The loaded document matches
	// the saved one: every node, so the vertex names, vertex IDs, input defaults and configuration, and every edge.
	TEST_METHOD(RemoveLastInstance_SurvivesSaveAndReload)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeSubInterfaceCount;

		FScopedPatchBuilder PatchBuilder("NodeSubInterfaceCountSaveLoad");
		ASSERT_THAT(IsTrue(PatchBuilder.IsValid(), TEXT("CreatePatchBuilder succeeded")));
		FMetaSoundFrontendDocumentBuilder& Builder = PatchBuilder.Get();

		const FName FloatName = GetMetasoundDataTypeName<float>();
		const FGuid SourceID = AddTestNode(Builder, 1, FloatName);
		const FGuid TargetID = AddTestNode(Builder, 4, FloatName);
		const FGuid SinkID = AddTestNode(Builder, 1, FloatName);
		ASSERT_THAT(IsTrue(SourceID.IsValid() && TargetID.IsValid() && SinkID.IsValid(), TEXT("The test nodes are added")));

		const FName In0 = TestNode::ChannelInputName;
		const FName In1 = GetInstanceName(TestNode::ChannelInputName, 1);
		const FName In2 = GetInstanceName(TestNode::ChannelInputName, 2);
		const FName In3 = GetInstanceName(TestNode::ChannelInputName, 3);
		const FName Out3 = GetInstanceName(TestNode::ChannelOutputName, 3);
		ASSERT_THAT(IsTrue(TryConnect(Builder, SourceID, TestNode::ChannelOutputName, TargetID, In0), TEXT("Instance 0 input is connected")));
		ASSERT_THAT(IsTrue(TryConnect(Builder, SourceID, TestNode::ChannelOutputName, TargetID, In2), TEXT("Instance 2 input is connected")));
		ASSERT_THAT(IsTrue(TryConnect(Builder, TargetID, Out3, SinkID, TestNode::ChannelInputName), TEXT("Instance 3 output is connected")));
		FMetasoundFrontendLiteral KeptDefault;
		KeptDefault.Set(0.25f);
		FMetasoundFrontendLiteral RemovedDefault;
		RemovedDefault.Set(0.75f);
		ASSERT_THAT(IsTrue(Builder.SetNodeInputDefault(TargetID, FindInputID(Builder, TargetID, In1), KeptDefault), TEXT("Instance 1 input gets a default")));
		ASSERT_THAT(IsTrue(Builder.SetNodeInputDefault(TargetID, FindInputID(Builder, TargetID, In3), RemovedDefault), TEXT("Instance 3 input gets a default")));

		ASSERT_THAT(IsTrue(SetChannelCount(Builder, TargetID, 3), TEXT("The last instance is removed")));

		// The patch is built into a package under /Temp, which maps to a folder on disk.
		const FString PackageName = FString::Printf(TEXT("/Temp/NodeSubInterfaceCountSaveLoad_%s"), *FGuid::NewGuid().ToString(EGuidFormats::Digits));
		const FString Filename = FPackageName::LongPackageNameToFilename(PackageName, FPackageName::GetAssetPackageExtension());
		const FString AssetName = TEXT("NodeSubInterfaceCountSaveLoadPatch");
		UPackage* SavedPackage = CreatePackage(*PackageName);
		UMetaSoundPatch* SavedPatch = NewObject<UMetaSoundPatch>(SavedPackage, *AssetName, RF_Public | RF_Standalone);
		UPackage* LoadedPackage = nullptr;
		ON_SCOPE_EXIT
		{
			for (UPackage* Package : { SavedPackage, LoadedPackage })
			{
				if (!Package)
				{
					continue;
				}
				if (UMetaSoundPatch* Patch = FindObject<UMetaSoundPatch>(Package, *AssetName))
				{
					FMetasoundAssetBase* Asset = static_cast<FMetasoundAssetBase*>(Patch);
					if (Asset->IsRegistered())
					{
						Frontend::INodeClassRegistry::Get()->WaitForAsyncGraphRegistration(Asset->GetGraphRegistryKey());
						Asset->UnregisterGraphWithFrontend();
					}
					Patch->ClearFlags(RF_Public | RF_Standalone);
					Patch->MarkAsGarbage();
				}
				ResetLoaders(Package);
				Package->MarkAsGarbage();
			}
			IFileManager::Get().Delete(*Filename, false, true, true);
		};

		FMetaSoundBuilderOptions Options;
		Options.Name = FName(AssetName);
		Options.ExistingMetaSound = SavedPatch;
		Options.bForceUniqueClassName = true;
		Options.bAddToRegistry = false;
		PatchBuilder.GetPatchBuilder().Build(Options);
		const FMetasoundFrontendDocument SavedDocument = static_cast<const IMetaSoundDocumentInterface*>(SavedPatch)->GetConstDocument();

		FSavePackageArgs SaveArgs;
		SaveArgs.TopLevelFlags = RF_Public | RF_Standalone;
		ASSERT_THAT(IsTrue(UPackage::SavePackage(SavedPackage, SavedPatch, *Filename, SaveArgs), TEXT("The package saves to disk")));

		// Moves the saved package aside, so the load reads the file instead of finding the package in memory.
		SavedPackage->Rename(*MakeUniqueObjectName(nullptr, UPackage::StaticClass(), "NodeSubInterfaceCountSaveLoadOld").ToString(), nullptr,
			REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);

		LoadedPackage = LoadPackage(nullptr, *PackageName, LOAD_None);
		const UMetaSoundPatch* LoadedPatch = LoadedPackage ? FindObject<UMetaSoundPatch>(LoadedPackage, *AssetName) : nullptr;
		if (!LoadedPatch)
		{
			AddError(TEXT("The package does not load from disk"));
			return;
		}
		ASSERT_THAT(IsTrue(LoadedPatch != SavedPatch, TEXT("The load made a new object")));
		const FMetasoundFrontendDocument& LoadedDocument = static_cast<const IMetaSoundDocumentInterface*>(LoadedPatch)->GetConstDocument();

		const FMetasoundFrontendGraph& SavedGraph = SavedDocument.RootGraph.GetConstDefaultGraph();
		const FMetasoundFrontendGraph& LoadedGraph = LoadedDocument.RootGraph.GetConstDefaultGraph();
		ASSERT_THAT(AreEqual(LoadedGraph.Nodes.Num(), SavedGraph.Nodes.Num(), TEXT("The node count matches")));
		for (const FMetasoundFrontendNode& SavedNode : SavedGraph.Nodes)
		{
			const FMetasoundFrontendNode* LoadedNode = LoadedGraph.Nodes.FindByPredicate([&SavedNode](const FMetasoundFrontendNode& InNode) { return InNode.GetID() == SavedNode.GetID(); });
			ASSERT_THAT(IsNotNull(LoadedNode, TEXT("Every node loads")));
			TArray<FString> ChangedProperties = FindChangedSavedProperties(*FMetasoundFrontendNode::StaticStruct(), &SavedNode, LoadedNode);
			const FMetasoundFrontendClassInterface* SavedOverride = SavedNode.ClassInterfaceOverride.GetPtr();
			const FMetasoundFrontendClassInterface* LoadedOverride = LoadedNode->ClassInterfaceOverride.GetPtr();
			if (SavedOverride && LoadedOverride)
			{
				// The override holds a transient change ID, so it is compared by its saved properties.
				ChangedProperties.Remove(TEXT("ClassInterfaceOverride"));
				for (const FString& Name : FindChangedSavedProperties(*FMetasoundFrontendClassInterface::StaticStruct(), SavedOverride, LoadedOverride))
				{
					ChangedProperties.Add(TEXT("ClassInterfaceOverride.") + Name);
				}
			}
			ASSERT_THAT(IsTrue(ChangedProperties.IsEmpty(),
				*FString::Printf(TEXT("Node '%s' loads unchanged (changed: %s)"), *SavedNode.Name.ToString(), *FString::Join(ChangedProperties, TEXT(", ")))));
		}
		ASSERT_THAT(AreEqual(LoadedGraph.Edges.Num(), SavedGraph.Edges.Num(), TEXT("The edge count matches")));
		for (const FMetasoundFrontendEdge& SavedEdge : SavedGraph.Edges)
		{
			ASSERT_THAT(IsTrue(LoadedGraph.Edges.Contains(SavedEdge), TEXT("Every edge loads")));
		}

		// The loaded target node holds the removal: three instances, unique vertex IDs, and the kept edges and default.
		const FMetasoundFrontendNode* Target = LoadedGraph.Nodes.FindByPredicate([&TargetID](const FMetasoundFrontendNode& InNode) { return InNode.GetID() == TargetID; });
		ASSERT_THAT(IsNotNull(Target));
		const FMetaSoundDynamicInterfaceNodeConfiguration* LoadedConfiguration = Target->Configuration.GetPtr<FMetaSoundDynamicInterfaceNodeConfiguration>();
		ASSERT_THAT(IsTrue(LoadedConfiguration && LoadedConfiguration->SubInterfaceCounts.FindRef(TestNode::ChannelsName) == 3, TEXT("The loaded count is 3")));
		ASSERT_THAT(IsFalse(Target->Interface.Inputs.ContainsByPredicate([&In3](const FMetasoundFrontendVertex& InVertex) { return InVertex.Name == In3; }), TEXT("Instance 3 is gone")));
		ASSERT_THAT(IsTrue(HasUniqueVertexIDs(Target->Interface.Inputs), TEXT("Every loaded input has its own vertex ID")));

		auto FindLoadedInputID = [Target](FName InName)
		{
			const FMetasoundFrontendVertex* Vertex = Target->Interface.Inputs.FindByPredicate([InName](const FMetasoundFrontendVertex& InVertex) { return InVertex.Name == InName; });
			return Vertex ? Vertex->VertexID : FGuid();
		};
		auto HasLoadedEdgeTo = [&LoadedGraph, &TargetID](const FGuid& InVertexID)
		{
			return InVertexID.IsValid() && LoadedGraph.Edges.ContainsByPredicate([&TargetID, &InVertexID](const FMetasoundFrontendEdge& InEdge)
			{
				return InEdge.ToNodeID == TargetID && InEdge.ToVertexID == InVertexID;
			});
		};
		ASSERT_THAT(IsTrue(HasLoadedEdgeTo(FindLoadedInputID(In0)), TEXT("Instance 0 keeps its edge")));
		ASSERT_THAT(IsTrue(HasLoadedEdgeTo(FindLoadedInputID(In2)), TEXT("Instance 2 keeps its edge")));
		ASSERT_THAT(IsFalse(LoadedGraph.Edges.ContainsByPredicate([&TargetID](const FMetasoundFrontendEdge& InEdge) { return InEdge.FromNodeID == TargetID; }),
			TEXT("The removed output's edge stays gone")));

		const FGuid LoadedIn1ID = FindLoadedInputID(In1);
		const FMetasoundFrontendVertexLiteral* LoadedDefault = Target->InputLiterals.FindByPredicate([&LoadedIn1ID](const FMetasoundFrontendVertexLiteral& InLiteral) { return InLiteral.VertexID == LoadedIn1ID; });
		float LoadedValue = 0.0f;
		ASSERT_THAT(IsTrue(LoadedDefault && LoadedDefault->Value.TryGet(LoadedValue) && LoadedValue == 0.25f, TEXT("Instance 1's default survives the reload")));
	}

	// Each sub-interface instance gets a display name whose index matches its vertex name ("In" -> "In 0", "In_1" -> "In 1"),
	// while the vertex names stay unchanged. The test node authors no display names, so the declared vertex name is the base.
	TEST_METHOD(InstanceDisplayNames_MatchVertexNames)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeConfigInline;
		using namespace Metasound::Test::NodeSubInterfaceCount;

		const FClassInterface ClassInterface = TestNode::CreateClassInterface();
		const TMap<FName, uint32> Counts { { TestNode::ChannelsName, 3 }, { TestNode::TapsName, 2 } };
		const TMap<FName, FName> Selections { { TestNode::TypeVariantName, GetMetasoundDataTypeName<float>() } };
		const FVertexInterface VertexInterface = ClassInterface.CreateVertexInterface(Counts, Selections);
		const FInputVertexInterface& Inputs = VertexInterface.GetInputInterface();
		const FOutputVertexInterface& Outputs = VertexInterface.GetOutputInterface();

		ASSERT_THAT(AreEqual(GetCoreDisplayName(Inputs, TestNode::ChannelInputName), FString(TEXT("In 0")), TEXT("Instance 0 input")));
		ASSERT_THAT(AreEqual(GetCoreDisplayName(Inputs, GetInstanceName(TestNode::ChannelInputName, 1)), FString(TEXT("In 1")), TEXT("Instance 1 input")));
		ASSERT_THAT(AreEqual(GetCoreDisplayName(Inputs, GetInstanceName(TestNode::ChannelInputName, 2)), FString(TEXT("In 2")), TEXT("Instance 2 input")));
		ASSERT_THAT(AreEqual(GetCoreDisplayName(Outputs, TestNode::ChannelOutputName), FString(TEXT("Out 0")), TEXT("Instance 0 output")));
		ASSERT_THAT(AreEqual(GetCoreDisplayName(Outputs, GetInstanceName(TestNode::ChannelOutputName, 2)), FString(TEXT("Out 2")), TEXT("Instance 2 output")));
		ASSERT_THAT(AreEqual(GetCoreDisplayName(Inputs, GetInstanceName(TestNode::TapInputName, 1)), FString(TEXT("Tap 1")), TEXT("Another sub-interface is numbered independently")));
		ASSERT_THAT(IsTrue(GetCoreDisplayName(Inputs, TestNode::ValueInputName).IsEmpty(), TEXT("A vertex outside any sub-interface is not decorated")));

		ASSERT_THAT(IsNotNull(Inputs.Find(TestNode::ChannelInputName), TEXT("Instance 0 keeps the declared vertex name")));
		ASSERT_THAT(IsNotNull(Inputs.Find(FVertexName(TEXT("In_2"))), TEXT("Instance 2 keeps its numbered vertex name")));

		// The class default interface goes through the same builder.
		const FVertexInterface DefaultInterface = ClassInterface.CreateVertexInterface();
		ASSERT_THAT(AreEqual(GetCoreDisplayName(DefaultInterface.GetInputInterface(), GetInstanceName(TestNode::ChannelInputName, 1)), FString(TEXT("In 1")),
			TEXT("The default interface is decorated")));
	}

	// Changing the instance count relabels the node's pins in its configured class interface, and keeps the vertex IDs.
	TEST_METHOD(InstanceDisplayNames_FollowCountEdits)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeSubInterfaceCount;

		FScopedPatchBuilder PatchBuilder("NodeSubInterfaceCountDisplayNames");
		ASSERT_THAT(IsTrue(PatchBuilder.IsValid(), TEXT("CreatePatchBuilder succeeded")));
		FMetaSoundFrontendDocumentBuilder& Builder = PatchBuilder.Get();

		const FGuid TargetID = AddTestNode(Builder, 3, GetMetasoundDataTypeName<float>());
		ASSERT_THAT(IsTrue(TargetID.IsValid(), TEXT("The test node is added")));

		const FName In1 = GetInstanceName(TestNode::ChannelInputName, 1);
		const FName In4 = GetInstanceName(TestNode::ChannelInputName, 4);
		const FGuid In1ID = FindInputID(Builder, TargetID, In1);
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, TestNode::ChannelInputName), FString(TEXT("In 0"))));
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In1), FString(TEXT("In 1"))));

		ASSERT_THAT(IsTrue(SetChannelCount(Builder, TargetID, 5), TEXT("Two instances are appended")));
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In4), FString(TEXT("In 4")), TEXT("The appended instance is labeled")));
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In1), FString(TEXT("In 1")), TEXT("The existing instance keeps its label")));
		ASSERT_THAT(IsTrue(FindInputID(Builder, TargetID, In1) == In1ID, TEXT("Relabeling keeps the vertex ID")));

		ASSERT_THAT(IsTrue(SetChannelCount(Builder, TargetID, 2), TEXT("Three instances are removed")));
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In4), FString(TEXT("<missing>")), TEXT("The removed instance is gone")));
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In1), FString(TEXT("In 1")), TEXT("The kept instance keeps its label")));
		ASSERT_THAT(IsTrue(FindInputID(Builder, TargetID, In1) == In1ID, TEXT("The kept instance keeps its vertex ID")));
	}

	// Only a sub-interface that can have more than one instance is numbered. Authored display names are used as the base.
	TEST_METHOD(InstanceDisplayNames_OnlyWhenExpandable)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeSubInterfaceCount;
		using namespace Metasound::Test::NodeSubInterfaceCount::DisplayNameInterface;

		const FClassInterface ClassInterface = Metasound::Test::NodeSubInterfaceCount::DisplayNameInterface::CreateClassInterface();
		const TMap<FName, uint32> Counts { { GatesName, 3 } };
		const FVertexInterface VertexInterface = ClassInterface.CreateVertexInterface(Counts, TMap<FName, FName>());
		const FInputVertexInterface& Inputs = VertexInterface.GetInputInterface();

		ASSERT_THAT(AreEqual(GetCoreDisplayName(Inputs, GateInputName), FString(TEXT("Gate 0")), TEXT("Max > 1 numbers the authored name")));
		ASSERT_THAT(AreEqual(GetCoreDisplayName(Inputs, GetInstanceName(GateInputName, 2)), FString(TEXT("Gate 2")), TEXT("Max > 1 numbers every instance")));
		ASSERT_THAT(AreEqual(GetCoreDisplayName(Inputs, SingleInputName), FString(TEXT("Single")), TEXT("Max 1 is not numbered")));

		// The query that restores the labels after a load follows the same rules.
		ASSERT_THAT(AreEqual(ClassInterface.FindSubInterfaceInstanceDisplayName(GateInputName, EVertexDirection::Input).ToString(), FString(TEXT("Gate 0")),
			TEXT("The query numbers the authored name")));
		ASSERT_THAT(AreEqual(ClassInterface.FindSubInterfaceInstanceDisplayName(GetInstanceName(GateInputName, 2), EVertexDirection::Input).ToString(), FString(TEXT("Gate 2")),
			TEXT("The query numbers every instance")));
		ASSERT_THAT(IsTrue(ClassInterface.FindSubInterfaceInstanceDisplayName(SingleInputName, EVertexDirection::Input).IsEmpty(),
			TEXT("The query returns nothing for Max 1, so the authored text is kept")));
		ASSERT_THAT(IsTrue(ClassInterface.FindSubInterfaceInstanceDisplayName(GetInstanceName(GateInputName, 4), EVertexDirection::Input).IsEmpty(),
			TEXT("The query returns nothing past the maximum")));
	}

	// The GraphCore query gives every vertex the same display name that CreateVertexInterface gives it, and nothing for names
	// that are not an instance vertex.
	TEST_METHOD(InstanceDisplayNameQuery_MatchesTheVertexInterface)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeConfigInline;

		const FClassInterface ClassInterface = TestNode::CreateClassInterface();
		const TMap<FName, uint32> Counts { { TestNode::ChannelsName, 3 }, { TestNode::TapsName, 2 } };
		const TMap<FName, FName> Selections { { TestNode::TypeVariantName, GetMetasoundDataTypeName<float>() } };
		const FVertexInterface VertexInterface = ClassInterface.CreateVertexInterface(Counts, Selections);

		for (const FInputDataVertex& Input : VertexInterface.GetInputInterface())
		{
			ASSERT_THAT(AreEqual(ClassInterface.FindSubInterfaceInstanceDisplayName(Input.VertexName, EVertexDirection::Input).ToString(), Input.Metadata.DisplayName.ToString(),
				*FString::Printf(TEXT("Input '%s' gets the same label"), *Input.VertexName.ToString())));
		}
		for (const FOutputDataVertex& Output : VertexInterface.GetOutputInterface())
		{
			ASSERT_THAT(AreEqual(ClassInterface.FindSubInterfaceInstanceDisplayName(Output.VertexName, EVertexDirection::Output).ToString(), Output.Metadata.DisplayName.ToString(),
				*FString::Printf(TEXT("Output '%s' gets the same label"), *Output.VertexName.ToString())));
		}

		ASSERT_THAT(IsTrue(ClassInterface.FindSubInterfaceInstanceDisplayName(GetInstanceName(TestNode::ChannelInputName, 8), EVertexDirection::Input).IsEmpty(),
			TEXT("Nothing past the maximum")));
		ASSERT_THAT(IsTrue(ClassInterface.FindSubInterfaceInstanceDisplayName(FVertexName("Missing"), EVertexDirection::Input).IsEmpty(),
			TEXT("Nothing for an unknown name")));
		ASSERT_THAT(IsTrue(ClassInterface.FindSubInterfaceInstanceDisplayName(TestNode::ChannelInputName, EVertexDirection::Output).IsEmpty(),
			TEXT("Nothing for an input name looked up as an output")));
		ASSERT_THAT(IsTrue(ClassInterface.FindSubInterfaceInstanceDisplayName(TestNode::ValueInputName, EVertexDirection::Input).IsEmpty(),
			TEXT("Nothing for a vertex outside any sub-interface")));
	}

	// A node with 3 instances is saved and loaded from disk. After the registry metadata refresh that registration and the editor
	// run on load, the configured class interface shows "In 0", "In 1" and "In 2" again, not the bare vertex names. The node's
	// vertex names, IDs and data types are unchanged, and the vertex outside any sub-interface stays unlabeled.
	TEST_METHOD(InstanceDisplayNames_SurviveSaveAndReload)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeSubInterfaceCount;

		FScopedPatchBuilder PatchBuilder("NodeSubInterfaceLabelsReload");
		ASSERT_THAT(IsTrue(PatchBuilder.IsValid(), TEXT("CreatePatchBuilder succeeded")));
		const FGuid TargetID = AddTestNode(PatchBuilder.Get(), 3, GetMetasoundDataTypeName<float>());
		ASSERT_THAT(IsTrue(TargetID.IsValid(), TEXT("The test node is added")));
		const FString SavedStructure = DescribeNodeStructure(PatchBuilder.Get(), TargetID);

		FScopedPatchPackage Package(PatchBuilder, TEXT("NodeSubInterfaceLabelsReload"));
		ASSERT_THAT(IsTrue(Package.SaveAndReload(), TEXT("The patch saves and reloads")));

		FMetaSoundFrontendDocumentBuilder& Builder = Package.GetBuilder();
		Builder.CacheRegistryMetadata();

		const FName In1 = GetInstanceName(TestNode::ChannelInputName, 1);
		const FName In2 = GetInstanceName(TestNode::ChannelInputName, 2);
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, TestNode::ChannelInputName), FString(TEXT("In 0"))));
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In1), FString(TEXT("In 1"))));
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In2), FString(TEXT("In 2"))));
		ASSERT_THAT(AreEqual(GetNodeOutputDisplayName(Builder, TargetID, TestNode::ChannelOutputName), FString(TEXT("Out 0"))));
		ASSERT_THAT(AreEqual(GetNodeOutputDisplayName(Builder, TargetID, GetInstanceName(TestNode::ChannelOutputName, 2)), FString(TEXT("Out 2"))));
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, TestNode::TapInputName), FString(TEXT("Tap 0")), TEXT("Another sub-interface is labeled too")));
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, TestNode::ValueInputName), FString(),
			TEXT("A vertex outside any sub-interface gets no number")));
		ASSERT_THAT(AreEqual(DescribeNodeStructure(Builder, TargetID), SavedStructure, TEXT("The vertex names, IDs and data types are unchanged")));
	}

	// The count goes to 5 and the patch reloads, then to 2 and it reloads again. Each reload shows the labels of the instances
	// that exist, the removed instances stay gone, and the kept instances keep their vertex IDs.
	TEST_METHOD(InstanceDisplayNames_SurviveReloadAfterCountEdits)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeSubInterfaceCount;

		FScopedPatchBuilder PatchBuilder("NodeSubInterfaceLabelsCountReload");
		ASSERT_THAT(IsTrue(PatchBuilder.IsValid(), TEXT("CreatePatchBuilder succeeded")));
		const FGuid TargetID = AddTestNode(PatchBuilder.Get(), 3, GetMetasoundDataTypeName<float>());
		ASSERT_THAT(IsTrue(TargetID.IsValid(), TEXT("The test node is added")));

		FScopedPatchPackage Package(PatchBuilder, TEXT("NodeSubInterfaceLabelsCountReload"));
		const FName In1 = GetInstanceName(TestNode::ChannelInputName, 1);
		const FName In2 = GetInstanceName(TestNode::ChannelInputName, 2);
		const FName In4 = GetInstanceName(TestNode::ChannelInputName, 4);
		const FName Out1 = GetInstanceName(TestNode::ChannelOutputName, 1);
		const FName Out2 = GetInstanceName(TestNode::ChannelOutputName, 2);

		ASSERT_THAT(IsTrue(SetChannelCount(Package.GetBuilder(), TargetID, 5), TEXT("Two instances are appended")));
		const FGuid In1ID = FindInputID(Package.GetBuilder(), TargetID, In1);
		const FGuid In4ID = FindInputID(Package.GetBuilder(), TargetID, In4);
		ASSERT_THAT(IsTrue(In1ID.IsValid() && In4ID.IsValid(), TEXT("Instances 1 and 4 exist")));

		ASSERT_THAT(IsTrue(Package.SaveAndReload(), TEXT("The patch with 5 instances saves and reloads")));
		{
			FMetaSoundFrontendDocumentBuilder& Builder = Package.GetBuilder();
			Builder.CacheRegistryMetadata();
			ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In4), FString(TEXT("In 4")), TEXT("The appended instance is labeled after the reload")));
			ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In1), FString(TEXT("In 1")), TEXT("The existing instance keeps its label after the reload")));
			ASSERT_THAT(IsTrue(FindInputID(Builder, TargetID, In1) == In1ID && FindInputID(Builder, TargetID, In4) == In4ID, TEXT("The reload keeps the vertex IDs")));
		}

		ASSERT_THAT(IsTrue(SetChannelCount(Package.GetBuilder(), TargetID, 2), TEXT("Three instances are removed")));
		ASSERT_THAT(IsTrue(Package.SaveAndReload(), TEXT("The patch with 2 instances saves and reloads")));
		{
			FMetaSoundFrontendDocumentBuilder& Builder = Package.GetBuilder();
			Builder.CacheRegistryMetadata();
			ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In2), FString(TEXT("<missing>")), TEXT("Instance 2 stays removed")));
			ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In4), FString(TEXT("<missing>")), TEXT("Instance 4 stays removed")));
			ASSERT_THAT(AreEqual(GetNodeOutputDisplayName(Builder, TargetID, Out2), FString(TEXT("<missing>")), TEXT("Output 2 stays removed")));
			ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, TestNode::ChannelInputName), FString(TEXT("In 0"))));
			ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In1), FString(TEXT("In 1"))));
			ASSERT_THAT(AreEqual(GetNodeOutputDisplayName(Builder, TargetID, Out1), FString(TEXT("Out 1"))));
			ASSERT_THAT(IsTrue(FindInputID(Builder, TargetID, In1) == In1ID, TEXT("The kept instance keeps its vertex ID")));
		}
	}

	// Restoring the labels on a loaded asset changes only transient text: the package stays clean, the document is not marked
	// modified, no node is reported modified, and neither the graph's nor the override's change ID moves.
	TEST_METHOD(InstanceDisplayNameRefresh_DoesNotModifyTheAsset)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeSubInterfaceCount;

		FScopedPatchBuilder PatchBuilder("NodeSubInterfaceLabelsNoDirty");
		ASSERT_THAT(IsTrue(PatchBuilder.IsValid(), TEXT("CreatePatchBuilder succeeded")));
		const FGuid TargetID = AddTestNode(PatchBuilder.Get(), 3, GetMetasoundDataTypeName<float>());
		ASSERT_THAT(IsTrue(TargetID.IsValid(), TEXT("The test node is added")));

		FScopedPatchPackage Package(PatchBuilder, TEXT("NodeSubInterfaceLabelsNoDirty"));
		ASSERT_THAT(IsTrue(Package.SaveAndReload(), TEXT("The patch saves and reloads")));

		UMetaSoundPatch* Patch = Package.Get();
		FMetasoundAssetBase& Asset = *static_cast<FMetasoundAssetBase*>(Patch);
		FMetaSoundFrontendDocumentBuilder& Builder = Package.GetBuilder();
		Asset.GetModifyContext().ClearDocumentModified();
		Patch->GetPackage()->SetDirtyFlag(false);

		const FMetasoundFrontendNode* Node = Builder.FindNode(TargetID);
		ASSERT_THAT(IsNotNull(Node));
		const FMetasoundFrontendClassInterface* Override = Node->ClassInterfaceOverride.GetPtr();
		ASSERT_THAT(IsNotNull(Override, TEXT("The loaded node has a class interface override")));
		const FGuid GraphChangeID = Package.GetDocument().RootGraph.Metadata.GetChangeID();
		const FGuid OverrideChangeID = Override->GetChangeID();
		const FString Structure = DescribeNodeStructure(Builder, TargetID);

		Builder.CacheRegistryMetadata();

		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, GetInstanceName(TestNode::ChannelInputName, 1)), FString(TEXT("In 1")), TEXT("The refresh ran")));
		ASSERT_THAT(IsFalse(Patch->GetPackage()->IsDirty(), TEXT("The package is not dirtied")));
		ASSERT_THAT(IsFalse(Asset.GetModifyContext().GetDocumentModified(), TEXT("The document is not marked modified")));
		ASSERT_THAT(IsTrue(Asset.GetModifyContext().GetNodeIDsModified().IsEmpty(), TEXT("No node is marked modified")));
		ASSERT_THAT(IsTrue(Package.GetDocument().RootGraph.Metadata.GetChangeID() == GraphChangeID, TEXT("The graph's change ID is unchanged")));
		ASSERT_THAT(IsTrue(Override->GetChangeID() == OverrideChangeID, TEXT("The override's change ID is unchanged")));
		ASSERT_THAT(AreEqual(DescribeNodeStructure(Builder, TargetID), Structure, TEXT("The node's structure is unchanged")));
	}

	// With the override's display text cleared, the refresh writes the labels back and leaves the vertex count, order, names, IDs
	// and data types as they were.
	TEST_METHOD(InstanceDisplayNameRefresh_RestoresClearedText)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeSubInterfaceCount;

		FScopedPatchBuilder PatchBuilder("NodeSubInterfaceLabelsClear");
		ASSERT_THAT(IsTrue(PatchBuilder.IsValid(), TEXT("CreatePatchBuilder succeeded")));
		const FGuid TargetID = AddTestNode(PatchBuilder.Get(), 3, GetMetasoundDataTypeName<float>());
		ASSERT_THAT(IsTrue(TargetID.IsValid(), TEXT("The test node is added")));

		FScopedPatchPackage Package(PatchBuilder, TEXT("NodeSubInterfaceLabelsClear"));
		FMetaSoundFrontendDocumentBuilder& Builder = Package.GetBuilder();
		const FName In1 = GetInstanceName(TestNode::ChannelInputName, 1);
		const FName Out2 = GetInstanceName(TestNode::ChannelOutputName, 2);
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In1), FString(TEXT("In 1")), TEXT("The new node is labeled")));
		const FString Structure = DescribeNodeStructure(Builder, TargetID);

		// The builder only hands out a const document, so the text is cleared through the asset.
		FMetasoundFrontendDocument& Document = static_cast<FMetasoundAssetBase*>(Package.Get())->GetDocumentChecked();
		FMetasoundFrontendNode* Node = Document.RootGraph.GetDefaultGraph().Nodes.FindByPredicate(
			[&TargetID](const FMetasoundFrontendNode& InNode) { return InNode.GetID() == TargetID; });
		ASSERT_THAT(IsNotNull(Node));
		FMetasoundFrontendClassInterface* Override = Node->ClassInterfaceOverride.GetMutablePtr();
		ASSERT_THAT(IsNotNull(Override, TEXT("The node has a class interface override")));
		for (FMetasoundFrontendClassInput& Input : Override->Inputs)
		{
			Input.Metadata.SetDisplayName(FText::GetEmpty());
		}
		for (FMetasoundFrontendClassOutput& Output : Override->Outputs)
		{
			Output.Metadata.SetDisplayName(FText::GetEmpty());
		}
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In1), FString(), TEXT("The text is cleared")));

		Builder.CacheRegistryMetadata();

		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, TestNode::ChannelInputName), FString(TEXT("In 0"))));
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In1), FString(TEXT("In 1"))));
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, GetInstanceName(TestNode::ChannelInputName, 2)), FString(TEXT("In 2"))));
		ASSERT_THAT(AreEqual(GetNodeOutputDisplayName(Builder, TargetID, Out2), FString(TEXT("Out 2"))));
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, TestNode::ValueInputName), FString(), TEXT("The plain vertex stays unlabeled")));
		ASSERT_THAT(AreEqual(DescribeNodeStructure(Builder, TargetID), Structure, TEXT("The vertex count, order, names, IDs and data types are unchanged")));
	}
};

// Undo and redo restore the node's serialized override. The undo test runs the registry metadata refresh that the editor's
// graph sync runs after an undo, and checks the labels of the restored instances.
TEST_CLASS_WITH_FLAGS(MetasoundNodeSubInterfaceLabelUndoTests, "Audio.Metasound.Builder.NodeSubInterfaceCount.Undo",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::ProductFilter)
{
	BEFORE_EACH()
	{
		Metasound::Test::NodeConfigInline::TestNode::Register();
	}

	AFTER_EACH()
	{
		Metasound::Test::NodeConfigInline::TestNode::Unregister();
	}

	TEST_METHOD(InstanceDisplayNames_SurviveUndoAndRedo)
	{
		using namespace Metasound;
		using namespace Metasound::Test::NodeSubInterfaceCount;

		ASSERT_THAT(IsNotNull(GEditor, TEXT("The test needs the editor")));

		FScopedPatchBuilder PatchBuilder("NodeSubInterfaceLabelsUndo");
		ASSERT_THAT(IsTrue(PatchBuilder.IsValid(), TEXT("CreatePatchBuilder succeeded")));
		const FGuid TargetID = AddTestNode(PatchBuilder.Get(), 3, GetMetasoundDataTypeName<float>());
		ASSERT_THAT(IsTrue(TargetID.IsValid(), TEXT("The test node is added")));

		// The patch is RF_Transactional like a saved asset, so the transaction records it.
		FScopedPatchPackage Package(PatchBuilder, TEXT("NodeSubInterfaceLabelsUndo"), RF_Transactional);
		ON_SCOPE_EXIT
		{
			Test::EditorUtils::ResetTransactionsRecordingPackage(Package.Get()->GetPackage());
		};

		const FName In2 = GetInstanceName(TestNode::ChannelInputName, 2);
		const FName In3 = GetInstanceName(TestNode::ChannelInputName, 3);
		const FName In4 = GetInstanceName(TestNode::ChannelInputName, 4);
		{
			FScopedTransaction Transaction(INVTEXT("Set the channel count to 5"));
			Package.Get()->Modify();
			ASSERT_THAT(IsTrue(SetChannelCount(Package.GetBuilder(), TargetID, 5), TEXT("Two instances are appended")));
		}
		ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Package.GetBuilder(), TargetID, In4), FString(TEXT("In 4")), TEXT("The appended instance is labeled")));

		ASSERT_THAT(IsTrue(GEditor->UndoTransaction(), TEXT("Undo runs")));
		{
			FMetaSoundFrontendDocumentBuilder& Builder = Package.GetBuilder();
			Builder.CacheRegistryMetadata();
			ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, TestNode::ChannelInputName), FString(TEXT("In 0")), TEXT("Instance 0 is labeled after undo")));
			ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In2), FString(TEXT("In 2")), TEXT("Instance 2 is labeled after undo")));
			ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In3), FString(TEXT("<missing>")), TEXT("Instance 3 is gone after undo")));
			ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In4), FString(TEXT("<missing>")), TEXT("Instance 4 is gone after undo")));
		}

		ASSERT_THAT(IsTrue(GEditor->RedoTransaction(), TEXT("Redo runs")));
		{
			FMetaSoundFrontendDocumentBuilder& Builder = Package.GetBuilder();
			Builder.CacheRegistryMetadata();
			ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In2), FString(TEXT("In 2")), TEXT("Instance 2 is labeled after redo")));
			ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In3), FString(TEXT("In 3")), TEXT("Instance 3 is labeled after redo")));
			ASSERT_THAT(AreEqual(GetNodeInputDisplayName(Builder, TargetID, In4), FString(TEXT("In 4")), TEXT("Instance 4 is labeled after redo")));
		}
	}
};

PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
