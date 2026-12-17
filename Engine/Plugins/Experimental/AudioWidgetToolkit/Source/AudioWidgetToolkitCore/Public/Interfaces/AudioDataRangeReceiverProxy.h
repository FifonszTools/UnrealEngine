// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Interfaces/IAudioDataRangeReceiver.h"
#include "Templates/SharedPointer.h"

namespace UE::Audio::WidgetToolkit
{
	/**
	 * Stands in for a long-lived range receiver as a provider's registered receiver, forwarding data and view request changes to it.
	 * Register one per attachment and release it right after RemoveReceiver.
	 * The provider holds receivers weakly, so its deferred removal then finds the proxy expired and never clears data set on the target since.
	 */
	template <typename T>
	class TAudioDataRangeReceiverProxy : public IAudioDataRangeReceiver<T>, public TSharedFromThis<TAudioDataRangeReceiverProxy<T>>
	{
	public:
		// Makes a proxy that forwards InTarget's view request changes.
		static TSharedRef<TAudioDataRangeReceiverProxy> Make(const TSharedRef<IAudioDataRangeReceiver<T>>& InTarget)
		{
			const TSharedRef<TAudioDataRangeReceiverProxy> Proxy = MakeShareable(new TAudioDataRangeReceiverProxy(InTarget));
			Proxy->TargetViewRequestHandle = InTarget->OnViewRequestChanged().AddSP(Proxy, &TAudioDataRangeReceiverProxy::ForwardViewRequest);

			return Proxy;
		}

		virtual ~TAudioDataRangeReceiverProxy() override
		{
			Target->OnViewRequestChanged().Remove(TargetViewRequestHandle);
		}

		// IAudioDataReceiver interface overrides
		virtual void SetData(const T& InData) override
		{
			Target->SetData(InData);
		}

		// IAudioDataRangeReceiver interface overrides
		virtual typename IAudioDataRangeReceiver<T>::FOnViewRequestChanged& OnViewRequestChanged() override
		{
			return ViewRequestChangedDelegate;
		}

	private:
		explicit TAudioDataRangeReceiverProxy(const TSharedRef<IAudioDataRangeReceiver<T>>& InTarget)
			: Target(InTarget)
		{
		}

		void ForwardViewRequest(const FAudioToolkitViewRequest& InViewRequest)
		{
			ViewRequestChangedDelegate.Broadcast(InViewRequest);
		}

		// Held strongly, so the provider's calls always reach a live target.
		TSharedRef<IAudioDataRangeReceiver<T>> Target;

		typename IAudioDataRangeReceiver<T>::FOnViewRequestChanged ViewRequestChangedDelegate;
		FDelegateHandle TargetViewRequestHandle;
	};
}
