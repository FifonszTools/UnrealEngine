// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MediaIOScriptTypes.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MediaIOScriptTypes)

bool FMediaIOConfigurationFilter::Matches(const FMediaIOConfiguration& InConfiguration) const
{
	const FMediaIOConnection& Connection = InConfiguration.MediaConnection;
	const FMediaIOMode& Mode = InConfiguration.MediaMode;

	if (DeviceName.IsSet() && DeviceName.GetValue() != Connection.Device.DeviceName)
	{
		return false;
	}
	if (DeviceIdentifier.IsSet() && DeviceIdentifier.GetValue() != Connection.Device.DeviceIdentifier)
	{
		return false;
	}
	if (TransportType.IsSet() && TransportType.GetValue() != Connection.TransportType)
	{
		return false;
	}
	if (QuadTransportType.IsSet() && Connection.TransportType == EMediaIOTransportType::QuadLink && QuadTransportType.GetValue() != Connection.QuadTransportType)
	{
		return false;
	}
	if (PortIdentifier.IsSet() && PortIdentifier.GetValue() != Connection.PortIdentifier)
	{
		return false;
	}
	if (Resolution.IsSet() && Resolution.GetValue() != Mode.Resolution)
	{
		return false;
	}
	if (Standard.IsSet() && Standard.GetValue() != Mode.Standard)
	{
		return false;
	}
	if (FrameRate.IsSet())
	{
		const FFrameRate& Rate = FrameRate.GetValue();
		// An invalid rate such as 0/0 would compare equal to every mode.
		if (!Rate.IsValid() || static_cast<int64>(Rate.Numerator) * Mode.FrameRate.Denominator != static_cast<int64>(Mode.FrameRate.Numerator) * Rate.Denominator)
		{
			return false;
		}
	}
	return true;
}
