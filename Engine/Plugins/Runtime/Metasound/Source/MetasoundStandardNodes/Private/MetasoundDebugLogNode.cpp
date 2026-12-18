// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetasoundDebugLogNode.h"

#include "Interfaces/MetasoundFrontendSourceInterface.h"
#include "MetasoundExecutableOperator.h"
#include "MetasoundFacade.h"
#include "MetasoundFrontendNodeCookTransformRegistry.h"
#include "MetasoundLog.h"
#include "MetasoundNodeRegistrationMacro.h"
#include "MetasoundOperatorData.h"
#include "MetasoundParamHelper.h"
#include "MetasoundPrimitives.h"
#include "MetasoundPrintLogNodeConfiguration.h"
#include "MetasoundStandardNodesCategories.h"
#include "MetasoundStandardNodesNames.h"
#include "MetasoundTrigger.h"
#include "Misc/EnumClassFlags.h"


#define LOCTEXT_NAMESPACE "MetasoundStandardNodes_DebugLogNode"

namespace Metasound
{
	namespace MetasoundPrintLogNodePrivate
	{
		//Creates Metadata for the Print Log Node
		FNodeClassMetadata CreateNodeClassMetadata(const FName& InDataTypeName, const FName& InOperatorName, const FText& InDisplayName, const FText& InDescription, const FVertexInterface& InDefaultInterface)
		{
			FNodeClassMetadata Metadata
			{
				FNodeClassName { "Print Log", InOperatorName, InDataTypeName },
				1, // Major Version
				0, // Minor Version
				InDisplayName,
				InDescription,
				PluginAuthor,
				PluginNodeMissingPrompt,
				InDefaultInterface,
				{ NodeCategories::Debug },
				{ },
				FNodeDisplayStyle()
			};

			EnumAddFlags(Metadata.AccessFlags, ENodeClassAccessFlags::Development);
			return Metadata;
		}

		class FPrintLogOperatorData final : public TOperatorData<FPrintLogOperatorData>
		{
		public:
			static const FLazyName OperatorDataTypeName;

			FPrintLogOperatorData(EMetaSoundPrintLogSeverity InSeverity, EMetaSoundPrintLogBuilds InBuilds)
				: Severity(InSeverity)
				, Builds(InBuilds)
			{
			}

			EMetaSoundPrintLogSeverity Severity;
			EMetaSoundPrintLogBuilds Builds;
		};

		const FLazyName FPrintLogOperatorData::OperatorDataTypeName = "PrintLogOperatorData";

#if UE_BUILD_DEBUG
		constexpr EMetaSoundPrintLogBuilds CurrentBuild = EMetaSoundPrintLogBuilds::Debug;
#elif UE_BUILD_DEVELOPMENT
		constexpr EMetaSoundPrintLogBuilds CurrentBuild = EMetaSoundPrintLogBuilds::Development;
#elif UE_BUILD_TEST
		constexpr EMetaSoundPrintLogBuilds CurrentBuild = EMetaSoundPrintLogBuilds::Test;
#else
		constexpr EMetaSoundPrintLogBuilds CurrentBuild = EMetaSoundPrintLogBuilds::Shipping;
#endif
	}

	//Getters for the name of each parameter used in Print Log
	namespace PrintLogVertexNames
	{
		METASOUND_PARAM(InputTrigger, "Trigger", "Trigger to write the set value to the log.")
		METASOUND_PARAM(InputLabel, "Label", "The label to attach to the value that will be logged.")
		METASOUND_PARAM(InputValueToLog, "Value To Log", "The value to record to the log when triggered.")
	}


	template<typename PrintLogType>
	class TPrintLogOperator : public TExecutableOperator<TPrintLogOperator<PrintLogType>>
	{
		public:
			using FArrayDataReadReference = TDataReadReference<PrintLogType>;

			static const FVertexInterface& GetDefaultInterface()
			{
				using namespace PrintLogVertexNames;
				static const FVertexInterface DefaultInterface(
					FInputVertexInterface(

						TInputDataVertex<FTrigger>(METASOUND_GET_PARAM_NAME_AND_METADATA(InputTrigger)),
						TInputDataVertex<FString>(METASOUND_GET_PARAM_NAME_AND_METADATA(InputLabel)),
						TInputDataVertex<PrintLogType>(METASOUND_GET_PARAM_NAME_AND_METADATA(InputValueToLog))
					),
					FOutputVertexInterface(
					)
				);

				return DefaultInterface;
			}

			static const FNodeClassMetadata& GetNodeInfo()
			{
				auto CreateNodeClassMetadata = []() -> FNodeClassMetadata
				{
					FName DataTypeName = GetMetasoundDataTypeName<PrintLogType>();
					FName OperatorName = TEXT("Print Log");
					FText NodeDisplayName = METASOUND_LOCTEXT_FORMAT("PrintLogDisplayNamePattern", "Print Log ({0})", GetMetasoundDataTypeDisplayText<PrintLogType>());
					const FText NodeDescription = METASOUND_LOCTEXT("PrintLogOpDescription", "Used to record values to the log, on trigger. Its details set the severity and the builds it logs in. Development only: removed when cooked unless set to Include in Cook.");
					FVertexInterface NodeInterface = GetDefaultInterface();

					return MetasoundPrintLogNodePrivate::CreateNodeClassMetadata(DataTypeName, OperatorName, NodeDisplayName, NodeDescription, NodeInterface);
				};

				static const FNodeClassMetadata Metadata = CreateNodeClassMetadata();
				return Metadata;
			}

			static TUniquePtr<IOperator> CreateOperator(const FBuildOperatorParams& InParams, FBuildResults& OutResults)
			{
				using namespace MetasoundPrintLogNodePrivate;
				using namespace PrintLogVertexNames;

				// A node with no configuration, such as one saved before Print Log had options, uses the option defaults.
				const FMetaSoundPrintLogNodeConfiguration Defaults;
				const FPrintLogOperatorData* Options = CastOperatorData<const FPrintLogOperatorData>(InParams.Node.GetOperatorData().Get());
				const EMetaSoundPrintLogBuilds Builds = Options ? Options->Builds : static_cast<EMetaSoundPrintLogBuilds>(Defaults.Builds);
				if (!EnumHasAnyFlags(Builds, CurrentBuild))
				{
					// The empty bind overrides mark the operator as holding no vertex state, which keeps the base IOperator implementations from logging a missing-override warning.
					class FPrintLogNoOpOperator : public FNoOpOperator
					{
						public:
							virtual void BindInputs (FInputVertexInterfaceData&) override  {}
							virtual void BindOutputs(FOutputVertexInterfaceData&) override {}
					};

					// The operator has no outputs and no execute function, so the builder drops it from the execution stack entirely.
					return MakeUnique<FPrintLogNoOpOperator>();
				}

				const EMetaSoundPrintLogSeverity Severity = Options ? Options->Severity : Defaults.Severity;
				const FInputVertexInterfaceData& InputData = InParams.InputData;

				FTriggerReadRef Trigger = InputData.GetOrCreateDefaultDataReadReference<FTrigger>(METASOUND_GET_PARAM_NAME(InputTrigger), InParams.OperatorSettings);

				TDataReadReference<FString> Label = InputData.GetOrCreateDefaultDataReadReference<FString>(METASOUND_GET_PARAM_NAME(InputLabel), InParams.OperatorSettings);
				TDataReadReference<PrintLogType> ValueToLog = InputData.GetOrCreateDefaultDataReadReference<PrintLogType>(METASOUND_GET_PARAM_NAME(InputValueToLog), InParams.OperatorSettings);

				return MakeUnique<TPrintLogOperator<PrintLogType>>(InParams, Trigger, Label, ValueToLog, Severity);
			}


			TPrintLogOperator(const FBuildOperatorParams& InParams, TDataReadReference<FTrigger> InTrigger, TDataReadReference<FString> InLabelPrintLog, TDataReadReference<PrintLogType> InValueToLogPrintLog, EMetaSoundPrintLogSeverity InSeverity)
				: Trigger(InTrigger)
				, Label(InLabelPrintLog)
				, ValueToLog(InValueToLogPrintLog)
				, Severity(InSeverity)
			{
				Reset(InParams);
			}

			virtual ~TPrintLogOperator() = default;

			virtual void BindInputs(FInputVertexInterfaceData& InOutVertexData) override
			{
				using namespace PrintLogVertexNames;
				InOutVertexData.BindReadVertex(METASOUND_GET_PARAM_NAME(InputTrigger), Trigger);
				InOutVertexData.BindReadVertex(METASOUND_GET_PARAM_NAME(InputLabel), Label);
				InOutVertexData.BindReadVertex(METASOUND_GET_PARAM_NAME(InputValueToLog), ValueToLog);
			}

			virtual void BindOutputs(FOutputVertexInterfaceData&) override
			{
			}

			void Reset(const IOperator::FResetParams& InParams)
			{
				GraphName = TEXT("");
				InstanceID = INDEX_NONE;
				
				if (InParams.Environment.Contains<FString>(Frontend::SourceInterface::Environment::GraphName))
				{
					FString GraphNameFull = InParams.Environment.GetValue<FString>(Frontend::SourceInterface::Environment::GraphName);
					TArray<FString> ParsedString;
					GraphNameFull.ParseIntoArray(ParsedString, TEXT("."), true);
					if (ParsedString.Num() > 0)
					{
						GraphName = ParsedString.Last();
					}
				}
				
				if (InParams.Environment.Contains<uint64>(Frontend::SourceInterface::Environment::TransmitterID))
				{
					InstanceID = InParams.Environment.GetValue<uint64>(Frontend::SourceInterface::Environment::TransmitterID);
				}
			}

			void Execute()
			{
				if (*Trigger)
				{
					// If LogMetaSound suppresses the severity, then UE_LOGF skips its arguments, so the message is only built when it is logged.
					auto MakeMessage = [this]() { return FString::Printf(TEXT("[%s:%llu]: %s %s"), *GraphName, InstanceID, *(*Label), *LexToString(*ValueToLog)); };
					switch (Severity)
					{
						case EMetaSoundPrintLogSeverity::Verbose:
							UE_LOGF(LogMetaSound, Verbose, "%ls", *MakeMessage());
							break;

						case EMetaSoundPrintLogSeverity::Log:
							UE_LOGF(LogMetaSound, Log, "%ls", *MakeMessage());
							break;

						case EMetaSoundPrintLogSeverity::Warning:
							UE_LOGF(LogMetaSound, Warning, "%ls", *MakeMessage());
							break;

						case EMetaSoundPrintLogSeverity::Error:
							UE_LOGF(LogMetaSound, Error, "%ls", *MakeMessage());
							break;

						default:
							UE_LOGF(LogMetaSound, Display, "%ls", *MakeMessage());
							break;
					}
				}
			}

		private:

			TDataReadReference<FTrigger> Trigger;
			TDataReadReference<FString> Label;
			TDataReadReference<PrintLogType> ValueToLog;
			EMetaSoundPrintLogSeverity Severity = EMetaSoundPrintLogSeverity::Display;

			FString GraphName;
			uint64 InstanceID = INDEX_NONE;
	};

	/** TPrintLogNode
	 *
	 *  Records a value to the log when triggered
	 */
	template<typename PrintLogType>
	using TPrintLogNode = TNodeFacade<TPrintLogOperator<PrintLogType>>;

	using FPrintLogNodeInt32 = TPrintLogNode<int32>;
	METASOUND_REGISTER_NODE_AND_CONFIGURATION(FPrintLogNodeInt32, FMetaSoundPrintLogNodeConfiguration)

	using FPrintLogNodeFloat = TPrintLogNode<float>;
	METASOUND_REGISTER_NODE_AND_CONFIGURATION(FPrintLogNodeFloat, FMetaSoundPrintLogNodeConfiguration)

	using FPrintLogNodeBool = TPrintLogNode<bool>;
	METASOUND_REGISTER_NODE_AND_CONFIGURATION(FPrintLogNodeBool, FMetaSoundPrintLogNodeConfiguration)

	using FPrintLogNodeString = TPrintLogNode<FString>;
	METASOUND_REGISTER_NODE_AND_CONFIGURATION(FPrintLogNodeString, FMetaSoundPrintLogNodeConfiguration)

#if WITH_EDITORONLY_DATA
	namespace MetasoundPrintLogNodePrivate
	{
		TArray<const FNodeClassMetadata*, TFixedAllocator<4>> GetAllNodeInfo()
		{
			return { &TPrintLogOperator<int32>::GetNodeInfo(), &TPrintLogOperator<float>::GetNodeInfo(), &TPrintLogOperator<bool>::GetNodeInfo(), &TPrintLogOperator<FString>::GetNodeInfo() };
		}
	}

	void RegisterPrintLogCookTransforms()
	{
		using namespace Frontend;

		const TSharedRef<const INodeCookTransform> RemoveTransform = MakeShared<const FRemoveNodeCookTransform>();
		for (const FNodeClassMetadata* Metadata : MetasoundPrintLogNodePrivate::GetAllNodeInfo())
		{
			INodeCookTransformRegistry::Get().RegisterCookTransform(FMetasoundFrontendClassName(Metadata->ClassName), Metadata->MajorVersion, RemoveTransform);
		}
	}

	void UnregisterPrintLogCookTransforms()
	{
		using namespace Frontend;

		for (const FNodeClassMetadata* Metadata : MetasoundPrintLogNodePrivate::GetAllNodeInfo())
		{
			INodeCookTransformRegistry::Get().UnregisterCookTransform(FMetasoundFrontendClassName(Metadata->ClassName), Metadata->MajorVersion);
		}
	}
#endif // WITH_EDITORONLY_DATA
}

TSharedPtr<const Metasound::IOperatorData> FMetaSoundPrintLogNodeConfiguration::GetOperatorData() const
{
	using namespace Metasound::MetasoundPrintLogNodePrivate;
	return MakeShared<FPrintLogOperatorData>(Severity, static_cast<EMetaSoundPrintLogBuilds>(Builds));
}

#undef LOCTEXT_NAMESPACE
