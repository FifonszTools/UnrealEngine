// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

using System.Threading.Tasks;

#nullable enable

namespace Gauntlet
{
	/// <summary>
	/// Android-specific portion of the <see cref="IMegazordService"/> contract.
	/// </summary>
	public partial interface IMegazordService
	{
		/// <summary>
		/// Enable the reverse-proxy network sharing route to an Android device via Megazord. Call at the start of a test run.
		/// </summary>
		/// <param name="Serial">Android device serial number</param>
		Task EnableReverseProxyAsync(string Serial);

		/// <summary>
		/// Disable the reverse-proxy network sharing route to an Android device via Megazord. Call at the end of a test run.
		/// </summary>
		/// <param name="Serial">Android device serial number</param>
		Task DisableReverseProxyAsync(string Serial);
	}
}
