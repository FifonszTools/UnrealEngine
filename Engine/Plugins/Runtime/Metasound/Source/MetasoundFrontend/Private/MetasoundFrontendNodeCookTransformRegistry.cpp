// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetasoundFrontendNodeCookTransformRegistry.h"

#if WITH_EDITORONLY_DATA
#include "Containers/Map.h"
#include "HAL/CriticalSection.h"
#include "MetasoundFrontendDocument.h"
#include "MetasoundFrontendDocumentBuilder.h"
#include "MetasoundLog.h"
#include "Misc/ScopeLock.h"

namespace Metasound::Frontend
{
	namespace NodeCookTransformRegistryPrivate
	{
		using FCookTransformKey = TTuple<FMetasoundFrontendClassName, int32>;

		class FNodeCookTransformRegistry : public INodeCookTransformRegistry
		{
		public:
			virtual bool RegisterCookTransform(const FMetasoundFrontendClassName& InClassName, int32 InMajorVersion, TSharedRef<const INodeBuilderTransform> InTransform) override
			{
				FScopeLock Lock(&CriticalSection);
				const FCookTransformKey Key(InClassName, InMajorVersion);
				if (Transforms.Contains(Key))
				{
					return false;
				}

				Transforms.Add(Key, MoveTemp(InTransform));
				return true;
			}

			virtual bool UnregisterCookTransform(const FMetasoundFrontendClassName& InClassName, int32 InMajorVersion) override
			{
				FScopeLock Lock(&CriticalSection);
				return Transforms.Remove(FCookTransformKey(InClassName, InMajorVersion)) > 0;
			}

			virtual TSharedPtr<const INodeBuilderTransform> FindCookTransform(const FMetasoundFrontendClassName& InClassName, int32 InMajorVersion) const override
			{
				FScopeLock Lock(&CriticalSection);
				if (const TSharedRef<const INodeBuilderTransform>* Transform = Transforms.Find(FCookTransformKey(InClassName, InMajorVersion)))
				{
					return *Transform;
				}
				return nullptr;
			}

		private:
			mutable FCriticalSection CriticalSection;
			TMap<FCookTransformKey, TSharedRef<const INodeBuilderTransform>> Transforms;
		};
	} // namespace NodeCookTransformRegistryPrivate

	INodeCookTransformRegistry& INodeCookTransformRegistry::Get()
	{
		static NodeCookTransformRegistryPrivate::FNodeCookTransformRegistry Registry;
		return Registry;
	}

	bool FRemoveNodeCookTransform::Transform(const FGuid& InPageID, const FGuid& InNodeID, FMetaSoundFrontendDocumentBuilder& OutBuilder) const
	{
		return OutBuilder.RemoveNode(InNodeID, &InPageID);
	}

	FBypassNodeCookTransform::FBypassNodeCookTransform(TArray<TPair<FName, FName>> InInputToOutputNames)
		: InputToOutputNames(MoveTemp(InInputToOutputNames))
	{
	}

	bool FBypassNodeCookTransform::Transform(const FGuid& InPageID, const FGuid& InNodeID, FMetaSoundFrontendDocumentBuilder& OutBuilder) const
	{
		// Check every pair before changing anything: removing a node whose pairs don't match its pins would cut its
		// destinations off, so such a node is kept as authored instead.
		for (const TPair<FName, FName>& Names : InputToOutputNames)
		{
			const FMetasoundFrontendVertex* Input = OutBuilder.FindNodeInput(InNodeID, Names.Key, &InPageID);
			const FMetasoundFrontendVertex* Output = OutBuilder.FindNodeOutput(InNodeID, Names.Value, &InPageID);
			if (!Input || !Output || Input->TypeName != Output->TypeName)
			{
				UE_LOGF(LogMetaSound, Warning, "Kept node '%ls' in MetaSound '%ls' at cook: its bypass cook transform pairs input '%ls' with output '%ls', which the node doesn't have with matching data types.",
					*InNodeID.ToString(), *OutBuilder.GetDebugName(), *Names.Key.ToString(), *Names.Value.ToString());
				return false;
			}
		}

		for (const TPair<FName, FName>& Names : InputToOutputNames)
		{
			if (!OutBuilder.BypassNodeVertices(InNodeID, Names.Key, Names.Value, &InPageID))
			{
				UE_LOGF(LogMetaSound, Warning, "Not every destination of output '%ls' on node '%ls' in MetaSound '%ls' could take what fed input '%ls' when the node was removed at cook.",
					*Names.Value.ToString(), *InNodeID.ToString(), *OutBuilder.GetDebugName(), *Names.Key.ToString());
			}
		}
		return OutBuilder.RemoveNode(InNodeID, &InPageID);
	}
} // namespace Metasound::Frontend
#endif // WITH_EDITORONLY_DATA
