// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#if WITH_EDITOR

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendNodeUpdateTransform.h"
#include "MetasoundFrontendRegistryKey.h"
#include "Misc/Optional.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

struct FMetaSoundFrontendDocumentBuilder;

// Updates an old node class to a configurable replacement. For FMetaSoundDynamicInterfaceNodeConfiguration
// replacements, see MetasoundDynamicInterfaceNodeUpdate.h.
//
// Specs are registered from FMetasoundExperimentalRuntimeModule::StartupModule, after the nodes they target.

PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS

namespace Metasound::Experimental::NodeUpdate
{
	// Maps one old node class and major version onto a replacement.
	struct FNodeUpdateSpec
	{
		FMetasoundFrontendClassName OldClassName;
		int32 OldMajorVersion = 1;

		// Minor version is resolved from the registry.
		FMetasoundFrontendClassName NewClassName;
		int32 NewMajorVersion = 1;

		// Sets up the replacement's configuration. Returns false if it is the wrong type.
		TFunction<bool(TInstancedStruct<FMetaSoundFrontendNodeConfiguration>&)> ConfigureReplacement;

		// Copies settings from the old node's configuration, the first argument, onto the replacement's. Runs after
		// ConfigureReplacement, and only for an old node that has a configuration. Returns false if either is the wrong type.
		TFunction<bool(const TInstancedStruct<FMetaSoundFrontendNodeConfiguration>&, TInstancedStruct<FMetaSoundFrontendNodeConfiguration>&)> CopyOldConfiguration;

		// Old vertex name -> new. Unlisted names are unchanged.
		TMap<FName, FName> InputVertexRemap;
		TMap<FName, FName> OutputVertexRemap;

		// If false, an update that leaves a vertex with no data type fails and keeps the old node.
		bool bAllowUnsetVertices = false;
	};

	// Applies one update spec.
	class FNodeUpdateTransform : public Metasound::Frontend::FBaseNodeUpdateTransform
	{
	public:
		METASOUNDEXPERIMENTALRUNTIME_API FNodeUpdateTransform(
			TSharedRef<const FNodeUpdateSpec> InSpec,
			const Metasound::Frontend::FNodeClassRegistryKey& InNewNodeClassKey);

		const FNodeUpdateSpec& GetSpec() const
		{
			return Spec.Get();
		}

		METASOUNDEXPERIMENTALRUNTIME_API virtual Metasound::Frontend::FNodeUpdateTransformData CreateNodeUpdateTransformData(
			const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, const FGuid* InPageID) const override;

		// Never auto-applied.
		METASOUNDEXPERIMENTALRUNTIME_API virtual bool ShouldAutoApply() const override;

		METASOUNDEXPERIMENTALRUNTIME_API virtual bool AllowsUnsetVertices() const override;

	protected:
		// Runs the spec's ConfigureReplacement.
		METASOUNDEXPERIMENTALRUNTIME_API virtual void ConfigureReplacement(
			TInstancedStruct<FMetaSoundFrontendNodeConfiguration>& InOutConfiguration) const;

		// Vertex name -> data type on the configured replacement.
		METASOUNDEXPERIMENTALRUNTIME_API virtual void GetReplacementVertexTypes(
			const TInstancedStruct<FMetaSoundFrontendNodeConfiguration>& InConfiguration,
			TMap<FName, FName>& OutInputTypes,
			TMap<FName, FName>& OutOutputTypes) const;

		// Logs problems with the spec's configuration.
		METASOUNDEXPERIMENTALRUNTIME_API virtual void ReportConfigurationProblems() const;

	private:
		// Logs connections and defaults the update will drop.
		void ReportNodeUpdateProblems(
			const Metasound::Frontend::NodeReplacement::FNodeInstanceReplacementData& InReplacementData,
			const FMetaSoundFrontendDocumentBuilder& InBuilder,
			const FGuid* InPageID) const;

		TSharedRef<const FNodeUpdateSpec> Spec;
	};

	// A registered transform, for UnregisterNodeUpdates.
	struct FNodeUpdateRegistration
	{
		FMetasoundFrontendClassName OldClassName;
		int32 OldMajorVersion = 1;
	};

	// Registers the transform InCreateTransform builds for InSpec. Unset if it could not be registered.
	METASOUNDEXPERIMENTALRUNTIME_API TOptional<FNodeUpdateRegistration> RegisterNodeUpdate(
		const FNodeUpdateSpec& InSpec,
		TFunctionRef<TSharedRef<const FNodeUpdateTransform>(const Metasound::Frontend::FNodeClassRegistryKey&)> InCreateTransform);

	// Registers one transform per spec and returns those that registered.
	METASOUNDEXPERIMENTALRUNTIME_API TArray<FNodeUpdateRegistration> RegisterNodeUpdates(TConstArrayView<FNodeUpdateSpec> InSpecs);

	METASOUNDEXPERIMENTALRUNTIME_API void UnregisterNodeUpdates(TConstArrayView<FNodeUpdateRegistration> InRegistrations);
} // namespace Metasound::Experimental::NodeUpdate

PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

#endif // WITH_EDITOR
