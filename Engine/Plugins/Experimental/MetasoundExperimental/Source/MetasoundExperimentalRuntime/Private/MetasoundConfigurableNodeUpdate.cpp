// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetasoundConfigurableNodeUpdate.h"

#if WITH_EDITOR

#include "Algo/AnyOf.h"
#include "Containers/UnrealString.h"
#include "MetasoundFrontendDataTypeRegistry.h"
#include "MetasoundFrontendDocumentBuilder.h"
#include "MetasoundFrontendLiteral.h"
#include "MetasoundFrontendNodeClassRegistry.h"
#include "MetasoundFrontendQuery.h"
#include "MetasoundFrontendSearchEngine.h"
#include "MetasoundLog.h"
#include "MetasoundPolymorphic.h"
#include "MetasoundVertex.h"

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS

namespace Metasound::Experimental::NodeUpdate
{
	namespace NodeUpdatePrivate
	{
		// Renames connections per InRemap. If two land on one name, one is dropped.
		template <typename FConnectionInfoType>
		void RemapConnections(TMap<FName, FConnectionInfoType>& InOutConnections, const TMap<FName, FName>& InRemap,
			const TCHAR* InDirection, const Metasound::Frontend::FNodeClassRegistryKey& InNewClassKey)
		{
			if (InRemap.IsEmpty())
			{
				return;
			}

			// Sorted so collisions resolve deterministically.
			TArray<FName> SourceNames;
			InOutConnections.GenerateKeyArray(SourceNames);
			SourceNames.Sort([&InRemap](const FName& InLHS, const FName& InRHS)
			{
				const bool bIsLHSRemapped = InRemap.Contains(InLHS);
				if (bIsLHSRemapped != InRemap.Contains(InRHS))
				{
					return !bIsLHSRemapped;
				}

				return FNameLexicalLess()(InLHS, InRHS);
			});

			TMap<FName, FConnectionInfoType> Remapped;
			Remapped.Reserve(InOutConnections.Num());

			for (const FName& SourceName : SourceNames)
			{
				const FName* NewName = InRemap.Find(SourceName);
				const FName TargetName = NewName ? *NewName : SourceName;

				if (Remapped.Contains(TargetName))
				{
					UE_LOGF(LogMetaSound, Error,
						"MetaSound node update to '%ls' maps %ls vertex '%ls' onto '%ls', which another vertex "
						"already resolves to. '%ls' and anything connected to it will be dropped.",
						*InNewClassKey.ToString(), InDirection, *SourceName.ToString(), *TargetName.ToString(),
						*SourceName.ToString());

					continue;
				}

				FConnectionInfoType& Connection = InOutConnections[SourceName];
				Connection.Name = TargetName;
				Remapped.Add(TargetName, MoveTemp(Connection));
			}

			InOutConnections = MoveTemp(Remapped);
		}

		// Highest registered minor version of the replacement, or invalid.
		static Metasound::Frontend::FNodeClassRegistryKey ResolveNewNodeClassKey(const FNodeUpdateSpec& InSpec)
		{
			using namespace Metasound::Frontend;

			FMetaSoundClassInfo RegistryClassInfo;
			if (ISearchEngine::Get().FindRegisteredClass(InSpec.NewClassName, InSpec.NewMajorVersion, RegistryClassInfo))
			{
				return RegistryClassInfo.ToRegistryKey();
			}

			return FNodeClassRegistryKey::GetInvalid();
		}
	} // namespace NodeUpdatePrivate

	FNodeUpdateTransform::FNodeUpdateTransform(TSharedRef<const FNodeUpdateSpec> InSpec,
		const Metasound::Frontend::FNodeClassRegistryKey& InNewNodeClassKey)
		: FBaseNodeUpdateTransform(InNewNodeClassKey), Spec(MoveTemp(InSpec))
	{
	}

	Metasound::Frontend::FNodeUpdateTransformData FNodeUpdateTransform::CreateNodeUpdateTransformData(
		const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, const FGuid* InPageID) const
	{
		using namespace Metasound::Frontend;
		using namespace NodeUpdatePrivate;

		FNodeUpdateTransformData Data = FBaseNodeUpdateTransform::CreateNodeUpdateTransformData(InBuilder, InNodeID, InPageID);

		const FNodeClassRegistryKey NewClassKey = GetNewNodeClassKey();

		// Captured from the old node.
		const TInstancedStruct<FMetaSoundFrontendNodeConfiguration> OldConfiguration = MoveTemp(Data.NodeReplacementData.Configuration);

		// Must be the replacement's registered type, or the builder discards it.
		Data.NodeReplacementData.Configuration = INodeClassRegistry::GetChecked().CreateFrontendNodeConfiguration(NewClassKey);
		ConfigureReplacement(Data.NodeReplacementData.Configuration);

		// An old node saved before its class had a configuration has nothing to copy, so the replacement keeps its defaults.
		if (Spec->CopyOldConfiguration && OldConfiguration.IsValid()
			&& !Spec->CopyOldConfiguration(OldConfiguration, Data.NodeReplacementData.Configuration))
		{
			UE_LOGF(LogMetaSound, Error,
				"MetaSound node update to '%ls' could not copy the old node's configuration, so the replacement keeps its own "
				"defaults for those settings.",
				*NewClassKey.ToString());
		}

		RemapConnections(Data.NodeReplacementData.InputConnections, Spec->InputVertexRemap, TEXT("input"), NewClassKey);
		RemapConnections(Data.NodeReplacementData.OutputConnections, Spec->OutputVertexRemap, TEXT("output"), NewClassKey);

		ReportNodeUpdateProblems(Data.NodeReplacementData, InBuilder, InPageID);

		return Data;
	}

	bool FNodeUpdateTransform::ShouldAutoApply() const
	{
		// A rewrite on load can't be undone once saved.
		return false;
	}

	bool FNodeUpdateTransform::AllowsUnsetVertices() const
	{
		return Spec->bAllowUnsetVertices;
	}

	void FNodeUpdateTransform::ConfigureReplacement(TInstancedStruct<FMetaSoundFrontendNodeConfiguration>& InOutConfiguration) const
	{
		if (Spec->ConfigureReplacement && !Spec->ConfigureReplacement(InOutConfiguration))
		{
			UE_LOGF(LogMetaSound, Error,
				"MetaSound node update to '%ls' could not configure the replacement, so it keeps its default configuration.",
				*GetNewNodeClassKey().ToString());
		}
	}

	void FNodeUpdateTransform::GetReplacementVertexTypes(const TInstancedStruct<FMetaSoundFrontendNodeConfiguration>& InConfiguration,
		TMap<FName, FName>& OutInputTypes, TMap<FName, FName>& OutOutputTypes) const
	{
		using namespace Metasound::Frontend;

		FMetasoundFrontendClass NewClass;
		if (!INodeClassRegistry::GetChecked().FindFrontendClassFromRegistered(GetNewNodeClassKey(), NewClass))
		{
			return;
		}

		TInstancedStruct<FMetasoundFrontendClassInterface> InterfaceOverride;
		if (const FMetaSoundFrontendNodeConfiguration* Configuration = InConfiguration.GetPtr())
		{
			InterfaceOverride = Configuration->OverrideDefaultInterface(NewClass);
		}

		const FMetasoundFrontendClassInterface* Interface = InterfaceOverride.GetPtr();
		if (!Interface)
		{
			Interface = &NewClass.GetDefaultInterface();
		}

		for (const FMetasoundFrontendClassInput& Input : Interface->Inputs)
		{
			OutInputTypes.Add(Input.Name, Input.TypeName);
		}

		for (const FMetasoundFrontendClassOutput& Output : Interface->Outputs)
		{
			OutOutputTypes.Add(Output.Name, Output.TypeName);
		}
	}

	void FNodeUpdateTransform::ReportConfigurationProblems() const
	{
	}

	void FNodeUpdateTransform::ReportNodeUpdateProblems(
		const Metasound::Frontend::NodeReplacement::FNodeInstanceReplacementData& InReplacementData,
		const FMetaSoundFrontendDocumentBuilder& InBuilder,
		const FGuid* InPageID) const
	{
		using namespace Metasound::Frontend;

		// Registration checked this, so only fails if the replacement was unregistered since.
		if (!ensureMsgf(INodeClassRegistry::GetChecked().IsNodeRegistered(GetNewNodeClassKey()),
			TEXT("MetaSound node update from '%s' has lost its replacement class '%s'."),
			*Spec->OldClassName.ToString(), *GetNewNodeClassKey().ToString()))
		{
			return;
		}

		const FString NewClassString = GetNewNodeClassKey().ToString();

		ReportConfigurationProblems();

		TMap<FName, FName> NewInputTypes;
		TMap<FName, FName> NewOutputTypes;
		GetReplacementVertexTypes(InReplacementData.Configuration, NewInputTypes, NewOutputTypes);

		for (const TPair<FName, NodeReplacement::FInputConnectionInfo>& Connection : InReplacementData.InputConnections)
		{
			const FName& VertexName = Connection.Key;
			const NodeReplacement::FInputConnectionInfo& ConnectionInfo = Connection.Value;

			// Nothing to lose.
			const bool bIsConnected = ConnectionInfo.ConnectedOutput.IsSet();
			if (!bIsConnected && !ConnectionInfo.bLiteralSet)
			{
				continue;
			}

			const FName* NewDataTypeName = NewInputTypes.Find(VertexName);
			if (!NewDataTypeName)
			{
				UE_LOGF(LogMetaSound, Warning,
					"MetaSound node update to '%ls' has no input vertex '%ls', so %ls will be dropped. "
					"Add an InputVertexRemap entry if the replacement renamed it.",
					*NewClassString, *VertexName.ToString(),
					bIsConnected ? TEXT("a connection") : TEXT("an authored default"));

				continue;
			}

			if (bIsConnected)
			{
				if (*NewDataTypeName == GVariantDataTypeName)
				{
					UE_LOGF(LogMetaSound, Warning,
						"MetaSound node update to '%ls' leaves input vertex '%ls' untyped, so a connection will be "
						"dropped. Select a data type for the variant that vertex belongs to.",
						*NewClassString, *VertexName.ToString());
				}
				else if (const FMetasoundFrontendVertex* ConnectedOutput = InBuilder.FindNodeOutput(
					ConnectionInfo.ConnectedOutput.NodeID, ConnectionInfo.ConnectedOutput.VertexID, InPageID))
				{
					// A retyped vertex can keep its name and still drop the connection.
					if (!Metasound::IsCastable(ConnectedOutput->TypeName, *NewDataTypeName))
					{
						UE_LOGF(LogMetaSound, Warning,
							"MetaSound node update to '%ls' retypes input vertex '%ls' from '%ls' to '%ls', which "
							"cannot accept the connected output's '%ls', so a connection will be dropped.",
							*NewClassString, *VertexName.ToString(), *ConnectionInfo.DataType.ToString(),
							*NewDataTypeName->ToString(), *ConnectedOutput->TypeName.ToString());
					}
				}
			}

			// A retyped vertex keeps its default only if the literal suits the new type, as in the builder.
			if (ConnectionInfo.bLiteralSet && ConnectionInfo.DataType != *NewDataTypeName)
			{
				const ELiteralType PreferredLiteralType = IDataTypeRegistry::Get().GetDesiredLiteralType(*NewDataTypeName);
				if (ConnectionInfo.DefaultValue.GetType() != GetMetasoundFrontendLiteralType(PreferredLiteralType))
				{
					UE_LOGF(LogMetaSound, Warning,
						"MetaSound node update to '%ls' retypes input vertex '%ls' from '%ls' to '%ls', so its "
						"authored default will be dropped and the replacement's own default used instead.",
						*NewClassString, *VertexName.ToString(), *ConnectionInfo.DataType.ToString(),
						*NewDataTypeName->ToString());
				}
			}
		}

		for (const TPair<FName, NodeReplacement::FOutputConnectionInfo>& Connection : InReplacementData.OutputConnections)
		{
			const FName& VertexName = Connection.Key;
			const NodeReplacement::FOutputConnectionInfo& ConnectionInfo = Connection.Value;

			const bool bIsConnected = Algo::AnyOf(ConnectionInfo.ConnectedInputs,
				[](const FMetasoundFrontendVertexHandle& InHandle) { return InHandle.IsSet(); });

			if (!bIsConnected)
			{
				continue;
			}

			const FName* NewDataTypeName = NewOutputTypes.Find(VertexName);
			if (!NewDataTypeName)
			{
				UE_LOGF(LogMetaSound, Warning,
					"MetaSound node update to '%ls' has no output vertex '%ls', so a connection will be dropped. "
					"Add an OutputVertexRemap entry if the replacement renamed it.",
					*NewClassString, *VertexName.ToString());

				continue;
			}

			if (*NewDataTypeName == GVariantDataTypeName)
			{
				UE_LOGF(LogMetaSound, Warning,
					"MetaSound node update to '%ls' leaves output vertex '%ls' untyped, so its connections will be "
					"dropped. Select a data type for the variant that vertex belongs to.",
					*NewClassString, *VertexName.ToString());

				continue;
			}

			for (const FMetasoundFrontendVertexHandle& ConnectedInputHandle : ConnectionInfo.ConnectedInputs)
			{
				if (!ConnectedInputHandle.IsSet())
				{
					continue;
				}

				const FMetasoundFrontendVertex* ConnectedInput = InBuilder.FindNodeInput(
					ConnectedInputHandle.NodeID, ConnectedInputHandle.VertexID, InPageID);

				if (ConnectedInput && !Metasound::IsCastable(*NewDataTypeName, ConnectedInput->TypeName))
				{
					UE_LOGF(LogMetaSound, Warning,
						"MetaSound node update to '%ls' retypes output vertex '%ls' from '%ls' to '%ls', which the "
						"connected input's '%ls' cannot accept, so a connection will be dropped.",
						*NewClassString, *VertexName.ToString(), *ConnectionInfo.DataType.ToString(),
						*NewDataTypeName->ToString(), *ConnectedInput->TypeName.ToString());
				}
			}
		}
	}

	TOptional<FNodeUpdateRegistration> RegisterNodeUpdate(const FNodeUpdateSpec& InSpec,
		TFunctionRef<TSharedRef<const FNodeUpdateTransform>(const Metasound::Frontend::FNodeClassRegistryKey&)> InCreateTransform)
	{
		using namespace Metasound::Frontend;
		using namespace NodeUpdatePrivate;

		INodeClassRegistry& NodeClassRegistry = INodeClassRegistry::GetChecked();

		const FNodeClassRegistryKey NewNodeClassKey = ResolveNewNodeClassKey(InSpec);
		if (!NewNodeClassKey.IsValid())
		{
			UE_LOGF(LogMetaSound, Error,
				"Skipping MetaSound node update from '%ls' v%d: replacement class '%ls' v%d is not registered. "
				"Node updates register from StartupModule, after the nodes themselves.",
				*InSpec.OldClassName.ToString(), InSpec.OldMajorVersion, *InSpec.NewClassName.ToString(), InSpec.NewMajorVersion);

			return {};
		}

		if (NodeClassRegistry.FindCustomNodeUpdateTransform(InSpec.OldClassName, InSpec.OldMajorVersion).IsValid())
		{
			UE_LOGF(LogMetaSound, Error,
				"Skipping MetaSound node update from '%ls' v%d: that class and major version already has an "
				"update transform registered.",
				*InSpec.OldClassName.ToString(), InSpec.OldMajorVersion);

			return {};
		}

		// Mirrors IsCustomNodeUpdateTransformWellFormed, which otherwise rejects silently.
		const bool bTargetsDifferentClass = InSpec.OldClassName != NewNodeClassKey.ClassName;
		const bool bTargetsNextMajorVersion = NewNodeClassKey.Version.Major == (InSpec.OldMajorVersion + 1);
		if (!bTargetsDifferentClass && !bTargetsNextMajorVersion)
		{
			UE_LOGF(LogMetaSound, Error,
				"Skipping MetaSound node update from '%ls' v%d to '%ls' v%d: an update keeping the same class "
				"name must target the next major version.",
				*InSpec.OldClassName.ToString(), InSpec.OldMajorVersion, *NewNodeClassKey.ClassName.ToString(),
				NewNodeClassKey.Version.Major);

			return {};
		}

		const TSharedRef<const FNodeUpdateTransform> Transform = InCreateTransform(NewNodeClassKey);

		NodeClassRegistry.RegisterCustomNodeUpdateTransform(InSpec.OldClassName, InSpec.OldMajorVersion, Transform);

		// RegisterCustomNodeUpdateTransform can reject silently, so confirm this transform was stored.
		if (NodeClassRegistry.FindCustomNodeUpdateTransform(InSpec.OldClassName, InSpec.OldMajorVersion).Get() != &Transform.Get())
		{
			return {};
		}

		return FNodeUpdateRegistration{ InSpec.OldClassName, InSpec.OldMajorVersion };
	}

	TArray<FNodeUpdateRegistration> RegisterNodeUpdates(TConstArrayView<FNodeUpdateSpec> InSpecs)
	{
		TArray<FNodeUpdateRegistration> Registrations;
		Registrations.Reserve(InSpecs.Num());

		for (const FNodeUpdateSpec& Spec : InSpecs)
		{
			const TOptional<FNodeUpdateRegistration> Registration = RegisterNodeUpdate(Spec,
				[&Spec](const Metasound::Frontend::FNodeClassRegistryKey& InNewNodeClassKey)
				{
					return MakeShared<FNodeUpdateTransform>(MakeShared<FNodeUpdateSpec>(Spec), InNewNodeClassKey);
				});

			if (Registration.IsSet())
			{
				Registrations.Add(*Registration);
			}
		}

		return Registrations;
	}

	void UnregisterNodeUpdates(TConstArrayView<FNodeUpdateRegistration> InRegistrations)
	{
		using namespace Metasound::Frontend;

		INodeClassRegistry& NodeClassRegistry = INodeClassRegistry::GetChecked();

		for (const FNodeUpdateRegistration& Registration : InRegistrations)
		{
			NodeClassRegistry.UnregisterCustomNodeUpdateTransform(Registration.OldClassName, Registration.OldMajorVersion);
		}
	}
} // namespace Metasound::Experimental::NodeUpdate

PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#endif // WITH_EDITOR
