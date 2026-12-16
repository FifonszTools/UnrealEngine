// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#include "AndroidPlatformBackgroundHttpManager.h"

namespace UE::Jni::Download
{
	struct FDownloadManager;
}

namespace UE::Online::Download::Android
{
	struct FDownloadManager: IBackgroundHttpManager
	{
		struct FRequest: FBackgroundHttpRequestImpl
		{
			virtual bool ProcessRequest() override;
			virtual void CancelRequest() override;
			virtual void PauseRequest() override;
			virtual void ResumeRequest() override;

#if !UE_BUILD_SHIPPING
			virtual void GetDebugText(TArray<FString>& Output) override;
#endif

			void RotateURLList();

		private:
			int GetPriorityAsAndroidPriority() const;

			FString DestinationLocation;

			TWeakPtr<FDownloadManager> Parent;

			bool bIsPaused = false;

			// Handed to the Java downloader and not cancelled or completed since
			bool bSubmitted = false;

			int64 DownloadedBytes = 0;
			double DownloadStartTime = 0.0;
#if !UE_BUILD_SHIPPING
			FString DebugString;
#endif
			int64 StartTimeUTC = 0;

			friend FDownloadManager;
		};

		FDownloadManager();
		
		virtual void Initialize(bool bClearPreExistingRequestsAtStartup) override;
		virtual void Shutdown() override;
		
		virtual void AddRequest(const FBackgroundHttpRequestPtr Request) override;
		virtual void AddRequests(TConstArrayView<FBackgroundHttpRequestPtr> Requests) override;
		virtual bool IsRangeSupported() const override { return true; }
		virtual void RemoveRequest(const FBackgroundHttpRequestPtr Request) override;
		virtual void RequeueRequest(const FBackgroundHttpRequestPtr Request) override;
		virtual void GetActiveDownloadRequestIDs(TSet<FString>& OutActiveIDs) const override;

		virtual void DeleteAllTemporaryFiles() override;
		virtual bool IsGenericImplementation() const override { return false; }
		
		virtual void SetCellularPreference(int32 Value) override;
		virtual void SetLimitedDataPreference(int32 Value) override;
		
		virtual int GetMaxActiveDownloads() const override { return MaxActiveDownloads; }
		virtual void SetMaxActiveDownloads(int32 MaxActiveDownloads) override;

		virtual FString GetTempFileLocationForURL(const FString& URL, const FString& RequestID) override { return {}; }
		
		virtual void CleanUpDataAfterCompletingRequest(const FBackgroundHttpRequestPtr Request) override;

		virtual bool SupportsDownloadBandwidthLimiting() const override;
		virtual bool SetDownloadBandwidthLimit(int64 BytesPerSecond) override;
		virtual int64 GetDownloadBandwidthLimit() const override;
		virtual uint64 GetTotalDownloadedBytes() const override;
		virtual bool HasDownloadRequests() const override;

#if !UE_BUILD_SHIPPING
		void RestartAllDownloads();
#endif

	private:
		virtual bool AssociateWithAnyExistingRequest(const FBackgroundHttpRequestPtr Request) override { return false; }
		
	private:
		void EnqueueRequest(FRequest& Request);
		// Assigns the temp file and tracks the request; false if it completed instead
		bool PrepareRequest(FRequest& Request);
		// Hands a prepared request to the Java downloader, once its URL mapping is saved
		void SubmitRequest(FRequest& Request);
		void CancelRequest(FRequest& Request);
		
		void OnProgress(const FString& DestinationLocation, int64 TotalBytesWritten, int64 BytesWrittenSinceLastCall) const;
		void OnComplete(const FString& DestinationLocation, bool bDidSucceed, int64 TotalBytesDownloaded, int64 DownloadDuration, int64 DownloadStartTimeUTC, int64 DownloadEndTimeUTC);
		void OnStart(const FString& DestinationLocation, const FString& DebugString, int64 StartTimeUTC) const;

	private:
		void DeleteStaleTempFiles() const;
		static void GatherTempFilesOlderThen(TArray<FString>& OutTimedOutTempFilenames,double SecondsToConsiderOld, const TArray<FString>* OptionalFileList = nullptr);
		void GatherTempFilesWithoutURLMappings(TArray<FString>& OutTempFilesMissingURLMappings, TArray<FString>* OptionalFileList = nullptr) const;
		static void GatherAllTempFilenames(TArray<FString>& OutAllTempFilenames, bool bOutputAsFullPaths = false);
		static void ConvertAllTempFilenamesToFullPaths(TArray<FString>& OutFilenamesAsFullPaths, const TArray<FString>& FilenamesToConvertToFullPaths);
		
	private:
		int MaxActiveDownloads;
		
		TMap<FStringView, TSharedPtr<FRequest>> Requests;

		BackgroundHttpFileHashHelperRef FileHashHelper;

		// Non-zero while AddRequests prepares a batch; cleanup then leaves saving the URL mappings to the batch
		int32 BatchDepth = 0;

		FAndroidPlatformBackgroundHttpManager::FAndroidBackgroundHTTPManagerDefaultLocalizedText AndroidBackgroundHTTPManagerDefaultLocalizedText;
		
		friend Jni::Download::FDownloadManager;
	};
}