// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Rack/AudioToolkitAnalyzerRackUnit.h"

#include "Algo/Find.h"

namespace UE::Audio::WidgetToolkit
{
	TSharedPtr<IAudioDataProviderHandle> FAudioToolkitAnalyzerRackUnitType::FindAcceptedProvider(TConstArrayView<TSharedRef<IAudioDataProviderHandle>> InProviders) const
	{
		for (const FAudioToolkitAnalyzerRackAcceptedData& Accepted : AcceptedData)
		{
			const TSharedRef<IAudioDataProviderHandle>* const Provider = Algo::FindByPredicate(InProviders, [&Accepted](const TSharedRef<IAudioDataProviderHandle>& InProvider)
			{
				return Accepted.Matches(*InProvider);
			});

			if (Provider)
			{
				return *Provider;
			}
		}

		return nullptr;
	}
}
