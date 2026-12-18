// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetasoundConfigurablePrintLogNode.h"

#include "Containers/UnrealString.h"
#include "Interfaces/MetasoundFrontendSourceInterface.h"
#include "Internationalization/Text.h"
#include "MetasoundDataReference.h"
#include "MetasoundDynamicInterfaceNodeUpdate.h"
#include "MetasoundExecutableOperator.h"
#include "MetasoundExperimentalNodeUpdates.h"
#include "MetasoundFrontendNodeCookTransformRegistry.h"
#include "MetasoundLog.h"
#include "MetasoundNodeRegistrationMacro.h"
#include "MetasoundOperatorData.h"
#include "MetasoundParamHelper.h"
#include "MetasoundPrimitives.h"
#include "MetasoundPrintLogNodeConfiguration.h"
#include "MetasoundStandardNodesCategories.h"
#include "MetasoundTrigger.h"
#include "MetasoundVariantNodeFacade.h"
#include "MetasoundVertex.h"
#include "MetasoundVertexData.h"
#include "Misc/EnumClassFlags.h"

#define LOCTEXT_NAMESPACE "MetasoundExperimental_ConfigurablePrintLogNode"

namespace Metasound::Experimental
{
	namespace ConfigurablePrintLogNodePrivate
	{
		METASOUND_PARAM(InputTrigger, "Trigger", "Trigger to write the set value to the log.");
		METASOUND_PARAM(InputLabel, "Label", "The label to attach to the value that will be logged.");
		METASOUND_PARAM(InputValueToLog, "Value To Log", "The value to record to the log when triggered.");

		const FLazyName VariantName{ "Type" };
		const FMetasoundFrontendClassName ClassName{ "UE", "Print Log", "" };
		constexpr int32 MajorVersion = 1;

		FNodeClassMetadata CreateConfigurablePrintLogNodeMetadata()
		{
			FClassInterface ClassInterface = CreateClassInterface(
				TInputDataVertex<FTrigger>(METASOUND_GET_PARAM_NAME_AND_METADATA(InputTrigger)),
				TInputDataVertex<FString>(METASOUND_GET_PARAM_NAME_AND_METADATA(InputLabel)),

				TInputVariantVertex<int32, float, bool, FString>
				{
					METASOUND_GET_PARAM_NAME(InputValueToLog),
					VariantName,
					METASOUND_GET_PARAM_METADATA(InputValueToLog)
				}
			);

			FNodeClassMetadata Metadata
			{
				ClassName.ToNodeClassName(),
				MajorVersion,
				0, // Minor version
				METASOUND_LOCTEXT("ConfigurablePrintLogNodeName", "Print Log"),
				METASOUND_LOCTEXT("ConfigurablePrintLogNodeDescription", "Used to record values to the log, on trigger. Its details set the severity and the builds it logs in. Development only: removed when cooked unless set to Include in Cook."),
				TEXT("UE"),
				METASOUND_LOCTEXT("ConfigurablePrintLogPromptIfMissing", "Enable the MetaSoundExperimental Plugin"),
				MoveTemp(ClassInterface),
				{ NodeCategories::Debug },
				{ METASOUND_LOCTEXT("ConfigurablePrintLogKeyword", "Debug") }
			};
			EnumAddFlags(Metadata.AccessFlags, ENodeClassAccessFlags::Development);
			return Metadata;
		}

		class FConfigurablePrintLogOperatorData final : public TOperatorData<FConfigurablePrintLogOperatorData>
		{
		public:
			static const FLazyName OperatorDataTypeName;

			FConfigurablePrintLogOperatorData(EMetaSoundPrintLogSeverity InSeverity, EMetaSoundPrintLogBuilds InBuilds)
				: Severity(InSeverity)
				, Builds(InBuilds)
			{
			}

			EMetaSoundPrintLogSeverity Severity;
			EMetaSoundPrintLogBuilds Builds;
		};

		const FLazyName FConfigurablePrintLogOperatorData::OperatorDataTypeName = "ConfigurablePrintLogOperatorData";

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

	// Collapses Print Log's four per-data-type registrations onto the Type variant on "Value To Log".
	template<typename ValueType>
	class TConfigurablePrintLogOperator : public TExecutableOperator<TConfigurablePrintLogOperator<ValueType>>
	{
	public:
		static TUniquePtr<IOperator> CreateOperator(const FBuildOperatorParams& InParams, FBuildResults& OutResults)
		{
			using namespace ConfigurablePrintLogNodePrivate;

			// A node with no options, such as one saved before Print Log had them, uses the option defaults.
			const FMetaSoundConfigurablePrintLogNodeConfiguration Defaults;
			const FConfigurablePrintLogOperatorData* Options = CastOperatorData<const FConfigurablePrintLogOperatorData>(InParams.Node.GetOperatorData().Get());
			const EMetaSoundPrintLogBuilds Builds = Options ? Options->Builds : static_cast<EMetaSoundPrintLogBuilds>(Defaults.Builds);
			if (!EnumHasAnyFlags(Builds, CurrentBuild))
			{
				// Empty binds mark the operator as stateless, so the IOperator defaults don't warn about missing overrides.
				class FPrintLogNoOpOperator : public FNoOpOperator
				{
				public:
					virtual void BindInputs(FInputVertexInterfaceData&) override {}
					virtual void BindOutputs(FOutputVertexInterfaceData&) override {}
				};

				// No outputs and no execute, so the builder drops it from the execution stack.
				return MakeUnique<FPrintLogNoOpOperator>();
			}

			const EMetaSoundPrintLogSeverity Severity = Options ? Options->Severity : Defaults.Severity;
			const FInputVertexInterfaceData& InputData = InParams.InputData;

			TDataReadReference<FTrigger> Trigger = InputData.GetOrCreateDefaultDataReadReference<FTrigger>(METASOUND_GET_PARAM_NAME(InputTrigger), InParams.OperatorSettings);
			TDataReadReference<FString> Label = InputData.GetOrCreateDefaultDataReadReference<FString>(METASOUND_GET_PARAM_NAME(InputLabel), InParams.OperatorSettings);
			TDataReadReference<ValueType> ValueToLog = InputData.GetOrCreateDefaultDataReadReference<ValueType>(METASOUND_GET_PARAM_NAME(InputValueToLog), InParams.OperatorSettings);

			return MakeUnique<TConfigurablePrintLogOperator>(InParams, Trigger, Label, ValueToLog, Severity);
		}

		TConfigurablePrintLogOperator(const FBuildOperatorParams& InParams,
			const TDataReadReference<FTrigger>& InTrigger,
			const TDataReadReference<FString>& InLabel,
			const TDataReadReference<ValueType>& InValueToLog,
			EMetaSoundPrintLogSeverity InSeverity)
			: Trigger(InTrigger)
			, Label(InLabel)
			, ValueToLog(InValueToLog)
			, Severity(InSeverity)
		{
			Reset(InParams);
		}

		virtual ~TConfigurablePrintLogOperator() = default;

		virtual void BindInputs(FInputVertexInterfaceData& InOutVertexData) override
		{
			using namespace ConfigurablePrintLogNodePrivate;

			InOutVertexData.BindReadVertex(METASOUND_GET_PARAM_NAME(InputTrigger), Trigger);
			InOutVertexData.BindReadVertex(METASOUND_GET_PARAM_NAME(InputLabel), Label);
			InOutVertexData.BindReadVertex(METASOUND_GET_PARAM_NAME(InputValueToLog), ValueToLog);
		}

		virtual void BindOutputs(FOutputVertexInterfaceData&) override
		{
		}

		void Reset(const IOperator::FResetParams& InParams)
		{
			GraphName.Reset();
			InstanceID = INDEX_NONE;

			// Logs the last segment of the graph's dotted path name.
			if (InParams.Environment.Contains<FString>(Frontend::SourceInterface::Environment::GraphName))
			{
				const FString& GraphNameFull = InParams.Environment.GetValue<FString>(Frontend::SourceInterface::Environment::GraphName);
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
				auto MakeMessage = [this]() { return FString::Printf(TEXT("[%s:%llu]: %s %s"), *GraphName, InstanceID, **Label, *LexToString(*ValueToLog)); };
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
		TDataReadReference<ValueType> ValueToLog;
		EMetaSoundPrintLogSeverity Severity = EMetaSoundPrintLogSeverity::Display;

		FString GraphName;
		uint64 InstanceID = INDEX_NONE;
	};

	using FConfigurablePrintLogNode = TVariantNodeFacade<
		TConfigurablePrintLogOperator,
		FVariantTypes<int32, float, bool, FString>,
		&ConfigurablePrintLogNodePrivate::CreateConfigurablePrintLogNodeMetadata>;

	METASOUND_REGISTER_NODE_AND_CONFIGURATION(FConfigurablePrintLogNode, FMetaSoundConfigurablePrintLogNodeConfiguration);

#if WITH_EDITOR
	namespace ConfigurablePrintLogNodePrivate
	{
		// A standard Print Log node holds its options in FMetaSoundPrintLogNodeConfiguration.
		bool CopyPrintLogOptions(const TInstancedStruct<FMetaSoundFrontendNodeConfiguration>& InOldConfiguration,
			TInstancedStruct<FMetaSoundFrontendNodeConfiguration>& InOutConfiguration)
		{
			const FMetaSoundPrintLogNodeConfiguration* OldOptions = InOldConfiguration.GetPtr<FMetaSoundPrintLogNodeConfiguration>();
			FMetaSoundConfigurablePrintLogNodeConfiguration* NewOptions = InOutConfiguration.GetMutablePtr<FMetaSoundConfigurablePrintLogNodeConfiguration>();
			if (!OldOptions || !NewOptions)
			{
				return false;
			}

			NewOptions->Severity = OldOptions->Severity;
			NewOptions->Builds = OldOptions->Builds;
			return true;
		}

		template<typename ValueType>
		DynamicInterface::FVariantNodeUpdateEntry MakePrintLogNodeUpdateEntry()
		{
			const FName DataTypeName = GetMetasoundDataTypeName<ValueType>();

			return DynamicInterface::FVariantNodeUpdateEntry
			{
				FMetasoundFrontendClassName{ "Print Log", "Print Log", DataTypeName },
				1, // Old major version
				{ { VariantName, DataTypeName } }
			};
		}
	}

	// Registered from FMetasoundExperimentalRuntimeModule::StartupModule, see MetasoundExperimentalNodeUpdates.h.
	namespace ConfigurablePrintLogNode
	{
		const TArray<DynamicInterface::FNodeUpdateSpec>& GetNodeUpdateSpecs()
		{
			using namespace ConfigurablePrintLogNodePrivate;

			// The replacement keeps every vertex name, so no remap is needed.
			static const TArray<DynamicInterface::FNodeUpdateSpec> Specs = []()
			{
				TArray<DynamicInterface::FNodeUpdateSpec> NewSpecs = DynamicInterface::MakeVariantNodeUpdateSpecs(
					ClassName, MajorVersion,
					{
						MakePrintLogNodeUpdateEntry<int32>(),
						MakePrintLogNodeUpdateEntry<float>(),
						MakePrintLogNodeUpdateEntry<bool>(),
						MakePrintLogNodeUpdateEntry<FString>()
					});

				for (DynamicInterface::FNodeUpdateSpec& Spec : NewSpecs)
				{
					Spec.CopyOldConfiguration = &CopyPrintLogOptions;
				}

				return NewSpecs;
			}();

			return Specs;
		}
	}
#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
	namespace ConfigurablePrintLogNode
	{
		void RegisterCookTransforms()
		{
			using namespace ConfigurablePrintLogNodePrivate;
			Frontend::INodeCookTransformRegistry::Get().RegisterCookTransform(ClassName, MajorVersion, MakeShared<const Frontend::FRemoveNodeCookTransform>());
		}

		void UnregisterCookTransforms()
		{
			using namespace ConfigurablePrintLogNodePrivate;
			Frontend::INodeCookTransformRegistry::Get().UnregisterCookTransform(ClassName, MajorVersion);
		}
	}
#endif // WITH_EDITORONLY_DATA
}

TSharedPtr<const Metasound::IOperatorData> FMetaSoundConfigurablePrintLogNodeConfiguration::GetOperatorData() const
{
	using namespace Metasound::Experimental::ConfigurablePrintLogNodePrivate;
	return MakeShared<FConfigurablePrintLogOperatorData>(Severity, static_cast<EMetaSoundPrintLogBuilds>(Builds));
}

#if WITH_DEV_AUTOMATION_TESTS
TArray<TInstancedStruct<FMetaSoundFrontendNodeConfiguration>> FMetaSoundConfigurablePrintLogNodeConfiguration::CreateTestConfigurations(const FMetasoundFrontendClass& InNodeClass) const
{
	// The base makes its own type, which the registry would not accept for this class.
	TArray<TInstancedStruct<FMetaSoundFrontendNodeConfiguration>> Configurations = Super::CreateTestConfigurations(InNodeClass);
	for (TInstancedStruct<FMetaSoundFrontendNodeConfiguration>& Configuration : Configurations)
	{
		if (const FMetaSoundDynamicInterfaceNodeConfiguration* DynamicConfiguration = Configuration.GetPtr<FMetaSoundDynamicInterfaceNodeConfiguration>())
		{
			FMetaSoundConfigurablePrintLogNodeConfiguration PrintLogConfiguration;
			PrintLogConfiguration.SubInterfaceCounts = DynamicConfiguration->SubInterfaceCounts;
			PrintLogConfiguration.VariantSelections = DynamicConfiguration->VariantSelections;
			Configuration.InitializeAs<FMetaSoundConfigurablePrintLogNodeConfiguration>(MoveTemp(PrintLogConfiguration));
		}
	}

	return Configurations;
}
#endif // WITH_DEV_AUTOMATION_TESTS

#undef LOCTEXT_NAMESPACE // MetasoundExperimental_ConfigurablePrintLogNode
