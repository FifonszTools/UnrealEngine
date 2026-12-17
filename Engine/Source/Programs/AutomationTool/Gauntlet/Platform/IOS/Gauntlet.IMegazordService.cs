// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Collections.Generic;
using System.Threading.Tasks;

#nullable enable

namespace Gauntlet
{
	/// <summary>
	/// Snapshot of an iOS device's battery state returned by Megazord. All values are last-known
	/// readings recorded by the device farm; freshness depends on the Megazord update cadence.
	/// </summary>
	public class IOSDeviceBatteryInfo
	{
		/// <summary>Battery cycle count (lifetime number of full charge cycles).</summary>
		public int CycleCount { get; set; }

		/// <summary>Battery design capacity in mAh.</summary>
		public int DesignCapacityMah { get; set; }

		/// <summary>True if the device is connected to an external power source.</summary>
		public bool ExternalConnected { get; set; }

		/// <summary>True if the battery is reported as fully charged.</summary>
		public bool FullyCharged { get; set; }

		/// <summary>True if the battery is currently charging.</summary>
		public bool IsCharging { get; set; }

		/// <summary>Battery level as a percentage (0-100).</summary>
		public int LevelPercent { get; set; }

		/// <summary>Battery temperature in Celsius.</summary>
		public int TemperatureCelsius { get; set; }
	}

	/// <summary>
	/// Fleet-health status for an iOS device as last reported by Megazord's own device monitor.
	/// </summary>
	public class IOSDeviceHealthInfo
	{
		/// <summary>True if Megazord's fleet monitor has flagged this device with an active problem.</summary>
		public bool HasProblem { get; set; }

		/// <summary>True if Megazord reports this device needs a cleanup pass before reuse.</summary>
		public bool CleanupRequired { get; set; }

		/// <summary>Free-form status tags reported by Megazord (e.g. "zord_horde_health": "offline").</summary>
		public Dictionary<string, string> Tags { get; set; } = new();
	}

	/// <summary>
	/// Bundle of host-side pairing artifacts for an iOS device returned by Megazord in a single lookup.
	/// </summary>
	public class IOSDevicePairingInfo
	{
		/// <summary>
		/// Base64-encoded lockdown pair record plist for the device.
		/// Decoded and written to <c>/var/db/lockdown/&lt;UDID&gt;.plist</c>.
		/// </summary>
		public string? LockdownKey { get; set; }

		/// <summary>
		/// Base64-encoded SystemConfiguration plist for the host that paired the device.
		/// Decoded and written to <c>/var/db/lockdown/SystemConfiguration.plist</c>.
		/// </summary>
		public string? SystemConfig { get; set; }

		/// <summary>
		/// Base64-encoded RemotePairing peer record plist for the device.
		/// Decoded and written to <c>/var/db/lockdown/RemotePairing/user_&lt;uid&gt;/peers/</c><see cref="PairingIdentifier"/><c>.plist</c>.
		/// </summary>
		public string? PairingData { get; set; }

		/// <summary>
		/// RemotePairing peer identifier assigned during pairing; unrelated to the device's UDID.
		/// This is the filename (without extension) under which <see cref="PairingData"/> must be written.
		/// </summary>
		public string? PairingIdentifier { get; set; }
	}

	/// <summary>
	/// iOS-specific portion of the <see cref="IMegazordService"/> contract.
	/// </summary>
	public partial interface IMegazordService
	{
		/// <summary>
		/// Get the host-side pairing artifacts (lockdown key, SystemConfiguration plist, RemotePairing peer
		/// record) for an iOS device by its UUID/serial in a single Megazord lookup.
		/// Returns null if the device is not found. Individual fields are null if not recorded for the device.
		/// </summary>
		/// <param name="Serial">iOS device UDID</param>
		Task<IOSDevicePairingInfo?> GetDevicePairingInfoAsync(string Serial);

		/// <summary>
		/// Get the latest known battery state for an iOS device (cycle count, level, charging status,
		/// battery temperature, etc.). Returns null if the device is not found or the call fails.
		/// </summary>
		/// <param name="Serial">iOS device UDID</param>
		Task<IOSDeviceBatteryInfo?> GetDeviceBatteryInfoAsync(string Serial);

		/// <summary>
		/// Get the latest fleet-health status for an iOS device from Megazord (problem/cleanup flags, status tags).
		/// Returns null if the device is not found or the call fails.
		/// </summary>
		/// <param name="Serial">iOS device UDID</param>
		Task<IOSDeviceHealthInfo?> GetDeviceHealthAsync(string Serial);

		/// <summary>
		/// Enable internet sharing to an iOS device via Megazord. Call at the start of a test run.
		/// </summary>
		/// <param name="Serial">iOS device UDID</param>
		Task EnableNetworkSharingAsync(string Serial);

		/// <summary>
		/// Disable internet sharing to an iOS device via Megazord. Call at the end of a test run.
		/// </summary>
		/// <param name="Serial">iOS device UDID</param>
		Task DisableNetworkSharingAsync(string Serial);
	}
}
