This plugin uses GPU hardware accelerated video decoding on Windows via Direct3D 12 Video.
See: https://learn.microsoft.com/en-us/windows/win32/medfound/direct3d-12-video-overview

At present this plugin supports the following codecs, provided there is support by your GPU
(via vendor provided extensions) with some limitations:

H.264 / AVC
- Only Baseline, Main and High profiles are supported
- Constrained Baseline profile can be used (no FMO, ASO and RS)
- PAFF and MBAFF are not supported (interlaced video)


H.265 / HEVC
- Only Main and Main10 profiles up to level 6.3 are supported




NOTE on usage:
==============

By default on Windows, ElectraDecoders.D3D12Video.Mode is set to 1 (Auto), which selects the
D3D12 decoder only on allowlisted GPU vendor/driver combinations.
To override via CVar / .ini file, add
	[ConsoleVariables]
	ElectraDecoders.D3D12Video.Mode=2
(or 0 to disable) to the respective platform's ini file.

ElectraDecoders.D3D12Video.Mode is read when a decoder is selected and applies at the next media open:
	0 = Off, never use the D3D12 decoder.
	1 = Auto (default on Windows), use it only if NVDEC does not take the stream, the adapter used
	    by the renderer supports the stream and the vendor/driver is on the allowlist in VideoDecoder_D3D12.cpp.
	2 = On, use it whenever the adapter supports the stream.

To default to Mode 2 at compile time, override the method
		protected virtual bool bIsDefaultIgnoredOnPlatform
		{
			get
			{
				return false;
			}
		}
from the base D3D12VideoDecodersElectra.Build.cs build script in the platform build
scripts where you want it enabled.



To disable the plugin right at Startup() you can use the CVar / ini setting:
	[ConsoleVariables]
	ElectraDecoders.D3D12Video.EnableAtStartup=false

This acts as a global switch and requires a restart. When disabled `ElectraDecoders.D3D12Video.Mode` has no effect.

The deprecated `ElectraDecoders.bDoNotUseD3D12Video` (1 = Mode 0, 0 = Mode 2) and `ElectraDecoders.bDisableD3D12Video`
(1 = EnableAtStartup false, 0 = EnableAtStartup true) are still honored when set explicitly, unless the new name is also set.
