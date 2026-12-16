// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "MetasoundFrontendNodeBuilderTransform.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "UObject/NameTypes.h"

#define UE_API METASOUNDFRONTEND_API

struct FMetasoundFrontendClassName;

#if WITH_EDITORONLY_DATA
namespace Metasound::Frontend
{
	/** Cook transforms: what cooking does to the nodes of a native node class, such as removing them. The cook
	 * applies a class's transform to each of its nodes, except nodes set to Include in Cook. Register in the
	 * owning module's StartupModule and unregister in its ShutdownModule. */
	class INodeCookTransformRegistry
	{
	public:
		static UE_API INodeCookTransformRegistry& Get();

		virtual ~INodeCookTransformRegistry() = default;

		/** Registers the transform for a class name and major version, which hold one transform each. Returns
		 * false, registering nothing, if that class and major version already have one. */
		virtual bool RegisterCookTransform(const FMetasoundFrontendClassName& InClassName, int32 InMajorVersion, TSharedRef<const INodeBuilderTransform> InTransform) = 0;

		/** Returns false if the class and major version have no transform. */
		virtual bool UnregisterCookTransform(const FMetasoundFrontendClassName& InClassName, int32 InMajorVersion) = 0;

		/** Null if the class and major version have no transform. */
		virtual TSharedPtr<const INodeBuilderTransform> FindCookTransform(const FMetasoundFrontendClassName& InClassName, int32 InMajorVersion) const = 0;
	};

	/** Removes the node and its edges. */
	class FRemoveNodeCookTransform : public INodeBuilderTransform
	{
	public:
		UE_API virtual bool Transform(const FGuid& InPageID, const FGuid& InNodeID, FMetaSoundFrontendDocumentBuilder& OutBuilder) const override;
	};

	/** Hands each listed input's source, or its default, to the destinations of its paired output, then removes
	 * the node. For a node whose outputs pass their inputs through unchanged. */
	class FBypassNodeCookTransform : public INodeBuilderTransform
	{
	public:
		/** Each pair is an input name and the output of the same data type it passes through to. */
		UE_API explicit FBypassNodeCookTransform(TArray<TPair<FName, FName>> InInputToOutputNames);

		UE_API virtual bool Transform(const FGuid& InPageID, const FGuid& InNodeID, FMetaSoundFrontendDocumentBuilder& OutBuilder) const override;

	private:
		TArray<TPair<FName, FName>> InputToOutputNames;
	};
} // namespace Metasound::Frontend
#endif // WITH_EDITORONLY_DATA

#undef UE_API
