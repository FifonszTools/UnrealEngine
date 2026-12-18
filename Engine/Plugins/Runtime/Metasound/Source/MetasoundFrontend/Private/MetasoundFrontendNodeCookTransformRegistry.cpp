// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MetasoundFrontendNodeCookTransformRegistry.h"

#if WITH_EDITORONLY_DATA
#include "Containers/Map.h"
#include "HAL/CriticalSection.h"
#include "MetasoundFrontendDocument.h"
#include "Misc/ScopeLock.h"
#include "Templates/Tuple.h"

namespace Metasound::Frontend
{
	namespace NodeCookTransformRegistryPrivate
	{
		using FCookTransformKey = TTuple<FMetasoundFrontendClassName, int32>;

		class FNodeCookTransformRegistry : public INodeCookTransformRegistry
		{
		public:
			virtual bool RegisterCookTransform(const FMetasoundFrontendClassName& InClassName, int32 InMajorVersion, TSharedRef<const INodeCookTransform> InTransform) override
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

			virtual TSharedPtr<const INodeCookTransform> FindCookTransform(const FMetasoundFrontendClassName& InClassName, int32 InMajorVersion) const override
			{
				FScopeLock Lock(&CriticalSection);
				if (const TSharedRef<const INodeCookTransform>* Transform = Transforms.Find(FCookTransformKey(InClassName, InMajorVersion)))
				{
					return *Transform;
				}
				return nullptr;
			}

		private:
			mutable FCriticalSection CriticalSection;
			TMap<FCookTransformKey, TSharedRef<const INodeCookTransform>> Transforms;
		};
	} // namespace NodeCookTransformRegistryPrivate

	INodeCookTransformRegistry& INodeCookTransformRegistry::Get()
	{
		static NodeCookTransformRegistryPrivate::FNodeCookTransformRegistry Registry;
		return Registry;
	}

	FNodeCookTransformData FRemoveNodeCookTransform::CreateCookTransformData(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, const FGuid& InPageID) const
	{
		return {};
	}

	FBypassNodeCookTransform::FBypassNodeCookTransform(TArray<FNodeCookPassThrough> InPassThroughs)
		: PassThroughs(MoveTemp(InPassThroughs))
	{
	}

	FNodeCookTransformData FBypassNodeCookTransform::CreateCookTransformData(const FMetaSoundFrontendDocumentBuilder& InBuilder, const FGuid& InNodeID, const FGuid& InPageID) const
	{
		return { PassThroughs };
	}
} // namespace Metasound::Frontend
#endif // WITH_EDITORONLY_DATA
