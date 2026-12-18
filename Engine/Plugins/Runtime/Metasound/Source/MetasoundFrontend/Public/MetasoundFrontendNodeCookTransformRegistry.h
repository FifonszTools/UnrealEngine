// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "CoreTypes.h"
#include "Misc/Guid.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#define UE_API METASOUNDFRONTEND_API

struct FMetasoundFrontendClassName;
struct FMetaSoundFrontendDocumentBuilder;

#if WITH_EDITORONLY_DATA
namespace Metasound::Frontend
{
	/** An input whose source, or else its default, goes to the destinations of an output of the same data type
	 * when cooking removes the node. */
	struct FNodeCookPassThrough
	{
		FName InputName;
		FName OutputName;
	};

	/** What cooking does to one node: it hands each pass-through on, then removes the node and its edges. */
	struct FNodeCookTransformData
	{
		/** Empty for a node that is just removed. */
		TArray<FNodeCookPassThrough> PassThroughs;
	};

	/** What cooking does to the nodes of a native node class. A transform only describes the change, as data read
	 * from a const builder, and the builder makes the change. A transform must not edit the document by other means,
	 * such as through the builder's asset. */
	class INodeCookTransform
	{
	public:
		virtual ~INodeCookTransform() = default;

		/** The change for one node, which may depend on that node, such as pass-throughs for the pins its
		 * configuration gives it. */
		virtual FNodeCookTransformData CreateCookTransformData(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, const FGuid& InPageID) const = 0;
	};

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
		virtual bool RegisterCookTransform(const FMetasoundFrontendClassName& InClassName, int32 InMajorVersion, TSharedRef<const INodeCookTransform> InTransform) = 0;

		/** Returns false if the class and major version have no transform. */
		virtual bool UnregisterCookTransform(const FMetasoundFrontendClassName& InClassName, int32 InMajorVersion) = 0;

		/** Null if the class and major version have no transform. */
		virtual TSharedPtr<const INodeCookTransform> FindCookTransform(const FMetasoundFrontendClassName& InClassName, int32 InMajorVersion) const = 0;
	};

	/** Removes the node and its edges. */
	class FRemoveNodeCookTransform : public INodeCookTransform
	{
	public:
		UE_API virtual FNodeCookTransformData CreateCookTransformData(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, const FGuid& InPageID) const override;
	};

	/** Passes the same inputs through to the same outputs on every node of the class, then removes the node. For a
	 * node whose outputs pass their inputs through unchanged. */
	class FBypassNodeCookTransform : public INodeCookTransform
	{
	public:
		UE_API explicit FBypassNodeCookTransform(TArray<FNodeCookPassThrough> InPassThroughs);

		UE_API virtual FNodeCookTransformData CreateCookTransformData(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, const FGuid& InPageID) const override;

	private:
		TArray<FNodeCookPassThrough> PassThroughs;
	};
} // namespace Metasound::Frontend
#endif // WITH_EDITORONLY_DATA

#undef UE_API
