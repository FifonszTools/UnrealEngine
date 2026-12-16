// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataProviders/AudioDataProviderBase.h"

namespace UE::Audio::WidgetToolkit
{
	/**
	 * Fans a published value out to registered receivers.
	 * Driven entirely by Publish with no polling of its own, so Start/Stop are no-ops.
	 * The publishing thread is the producer thread; receivers on other threads register through the cross-thread inbox path (see AudioDataProviderBase.h).
	 * T must specialize TAudioDataTypeId and TAudioDataChannelUsesDefault.
	 *
	 * Own this on the persistent side and inject it into a transient publisher, so registrations survive the publisher being rebuilt.
	 */
	template <typename T>
	class TAudioToolkitValueProvider : public TAudioDataValueProviderBase<T>
	{
	public:
		// IAudioDataProviderHandle interface overrides
		virtual void Start() override {}
		virtual void Stop() override  {}

		// IAudioDataValueProvider interface overrides
		virtual const T& GetLatestData() const override { return LatestValue; }

		// Producer thread only. Delivers to every live receiver; callers gate on actual value changes.
		void Publish(const T& InValue)
		{
			LatestValue = InValue;

			this->ForEachLiveReceiver([this](IAudioDataReceiver<T>& InReceiver, const TAudioDataReceiverEntry<T>& InEntry)
			{
				this->DeliverToReceiver(InReceiver, InEntry, LatestValue);
			});
		}

	private:
		T LatestValue{};
	};
}
