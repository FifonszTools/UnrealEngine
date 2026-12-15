// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AndroidDownloadBandwidthLimiter.h"

#include "HAL/IConsoleManager.h"

#if USE_ANDROID_JNI
#include "Android/AndroidJavaEnv.h"
#include "Containers/StringView.h"
#include "HAL/CriticalSection.h"
#include "Misc/CoreDelegates.h"
#include "Misc/ScopeLock.h"
#endif

namespace UE::Online::Download::Android::BandwidthLimiter
{
	namespace Private
	{
		static TAutoConsoleVariable<bool> CVarHttp1BandwidthLimiting(
			TEXT("bgdl.Http1BandwidthLimiting"),
			false,
			TEXT("Enable dual-mode Android background download bandwidth limiting (HTTP/2 while unlimited, stock OkHttp HTTP/1.1 while limited). Requires an application restart."),
			ECVF_ReadOnly);

#if USE_ANDROID_JNI
		struct FDownloadBandwidthLimiterJni : UE::Jni::Java::Lang::FObject
		{
			static constexpr FAnsiStringView ClassName = "com/epicgames/unreal/download/DownloadBandwidthLimiter";
			inline static UE::Jni::TMember<FDownloadBandwidthLimiterJni, void(jboolean bEnable, jlong InitialBytesPerSecond)> Configure;
			inline static UE::Jni::TMember<FDownloadBandwidthLimiterJni, void(jlong NewBytesPerSecond)> SetLimit;
			inline static UE::Jni::TMember<FDownloadBandwidthLimiterJni, jlong()> GetTotalReceivedBytes;
			static constexpr UE::Jni::FMember Members[]
			{
				UE_JNI_MEMBER(Configure),
				UE_JNI_MEMBER(SetLimit),
				UE_JNI_MEMBER(GetTotalReceivedBytes)
			};
		};

		static FCriticalSection StateLock;
		static bool bJniRegistered = false;
		static bool bInitialized = false;
		static bool bEnabledAtInitialize = false;
		static bool bInBackground = false;
		static int64 LastRequestedLimitBytesPerSecond = -1;
		static FDelegateHandle EnterBackgroundHandle;
		static FDelegateHandle EnterForegroundHandle;

		static void OnApplicationWillEnterBackground()
		{
			bool bShouldPush = false;
			{
				FScopeLock Lock(&StateLock);
				if (!bInitialized || !bEnabledAtInitialize || bInBackground)
				{
					return;
				}
				bInBackground = true;
				bShouldPush = (LastRequestedLimitBytesPerSecond >= 0);
			}
			if (bShouldPush)
			{
				FDownloadBandwidthLimiterJni::SetLimit(UE::Jni::Class<FDownloadBandwidthLimiterJni>, -1);
			}
		}

		static void OnApplicationHasEnteredForeground()
		{
			int64 LimitToRestore = -1;
			bool bShouldPush = false;
			{
				FScopeLock Lock(&StateLock);
				if (!bInitialized || !bEnabledAtInitialize || !bInBackground)
				{
					return;
				}
				bInBackground = false;
				LimitToRestore = LastRequestedLimitBytesPerSecond;
				bShouldPush = (LimitToRestore >= 0);
			}
			if (bShouldPush)
			{
				FDownloadBandwidthLimiterJni::SetLimit(UE::Jni::Class<FDownloadBandwidthLimiterJni>, LimitToRestore);
			}
		}
#endif
	}

#if USE_ANDROID_JNI
	void Initialize()
	{
		using namespace Private;
		bool bEnable = false;
		{
			FScopeLock Lock(&StateLock);
			if (bInitialized)
			{
				return;
			}

			if (!bJniRegistered)
			{
				UE::Jni::Env.Initialize<FDownloadBandwidthLimiterJni>();
				bJniRegistered = true;
			}
			bInitialized = true;
			bInBackground = false;
			LastRequestedLimitBytesPerSecond = -1;
			bEnabledAtInitialize = CVarHttp1BandwidthLimiting.GetValueOnAnyThread();
			bEnable = bEnabledAtInitialize;
		}

		FDownloadBandwidthLimiterJni::Configure(UE::Jni::Class<FDownloadBandwidthLimiterJni>, bEnable, -1);

		if (bEnable)
		{
			EnterBackgroundHandle = FCoreDelegates::ApplicationWillEnterBackgroundDelegate.AddStatic(&OnApplicationWillEnterBackground);
			EnterForegroundHandle = FCoreDelegates::ApplicationHasEnteredForegroundDelegate.AddStatic(&OnApplicationHasEnteredForeground);
		}
	}

	void Shutdown()
	{
		using namespace Private;
		FDelegateHandle BackgroundHandleToRemove;
		FDelegateHandle ForegroundHandleToRemove;
		bool bWasEnabled = false;
		{
			FScopeLock Lock(&StateLock);
			if (!bInitialized)
			{
				return;
			}
			bWasEnabled = bEnabledAtInitialize;
			BackgroundHandleToRemove = EnterBackgroundHandle;
			ForegroundHandleToRemove = EnterForegroundHandle;
			EnterBackgroundHandle.Reset();
			EnterForegroundHandle.Reset();
			LastRequestedLimitBytesPerSecond = -1;
			bInBackground = false;
			bEnabledAtInitialize = false;
			bInitialized = false;
		}

		if (BackgroundHandleToRemove.IsValid())
		{
			FCoreDelegates::ApplicationWillEnterBackgroundDelegate.Remove(BackgroundHandleToRemove);
		}
		if (ForegroundHandleToRemove.IsValid())
		{
			FCoreDelegates::ApplicationHasEnteredForegroundDelegate.Remove(ForegroundHandleToRemove);
		}
		if (bWasEnabled)
		{
			FDownloadBandwidthLimiterJni::SetLimit(UE::Jni::Class<FDownloadBandwidthLimiterJni>, -1);
		}
	}

	bool IsEnabled()
	{
		FScopeLock Lock(&Private::StateLock);
		return Private::bInitialized && Private::bEnabledAtInitialize;
	}

	bool SetLimitBytesPerSecond(int64 BytesPerSecond)
	{
		using namespace Private;
		if (BytesPerSecond < -1)
		{
			return false;
		}

		bool bShouldPush = false;
		{
			FScopeLock Lock(&StateLock);
			if (!bInitialized || !bEnabledAtInitialize)
			{
				return false;
			}
			LastRequestedLimitBytesPerSecond = BytesPerSecond;
			// While backgrounded, keep Java unlimited (-1) and restore LastRequestedLimitBytesPerSecond on foreground.
			bShouldPush = !bInBackground;
		}

		if (bShouldPush)
		{
			FDownloadBandwidthLimiterJni::SetLimit(UE::Jni::Class<FDownloadBandwidthLimiterJni>, BytesPerSecond);
		}
		return true;
	}

	int64 GetLimitBytesPerSecond()
	{
		using namespace Private;
		FScopeLock Lock(&StateLock);
		if (!bInitialized || !bEnabledAtInitialize || bInBackground)
		{
			return -1;
		}
		return LastRequestedLimitBytesPerSecond;
	}

	uint64 GetTotalReceivedBytes()
	{
		using namespace Private;
		{
			FScopeLock Lock(&StateLock);
			if (!bInitialized || !bEnabledAtInitialize)
			{
				return 0;
			}
		}

		const int64 ReceivedBytes = FDownloadBandwidthLimiterJni::GetTotalReceivedBytes(UE::Jni::Class<FDownloadBandwidthLimiterJni>);
		return ReceivedBytes > 0 ? static_cast<uint64>(ReceivedBytes) : 0;
	}
#else
	void Initialize()
	{
	}

	void Shutdown()
	{
	}

	bool IsEnabled()
	{
		return false;
	}

	bool SetLimitBytesPerSecond(int64)
	{
		return false;
	}

	int64 GetLimitBytesPerSecond()
	{
		return -1;
	}

	uint64 GetTotalReceivedBytes()
	{
		return 0;
	}
#endif
}
