// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

namespace Gauntlet
{
	/// <summary>
	/// Optional integration contract for device-farm-specific handling of Android devices.
	/// <see cref="TargetDeviceAndroid"/> discovers implementations via
	/// <see cref="Gauntlet.Utils.InterfaceHelpers"/> and calls them at the matching lifecycle points.
	/// Licensees can implement this to integrate their own device farms. When no implementation is
	/// registered, <see cref="TargetDeviceAndroid"/> uses the baseline behaviour.
	/// </summary>
	public interface IAndroidDeviceFarmProvider
	{
		/// <summary>Called once the device is connected, at the start of a test run. Enable Megazord internet sharing for this device.</summary>
		void EnableNetworkSharing(string Serial);

		/// <summary>Called during Dispose(), at the end of a test run. Disable Megazord internet sharing for this device.</summary>
		void DisableNetworkSharing(string Serial);
	}
}
