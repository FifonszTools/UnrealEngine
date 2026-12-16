// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.download.asyncdownloader;

import androidx.annotation.Nullable;

import java.io.File;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.Objects;

final public class AsyncDownloadRequest {
    public final String Id;								// internal unique Id used for tracking
    public final String RequestId;						// optional request Id used for deduplication
    public final String[] Urls;							// cycle through these on failure
    public final int MaxRetries;						// total retry attempts across all URLs
    public final File TargetFile;
    public final boolean bResumeIfPossible;				// use Range: bytes=<currentLen>- if file exists, enabled by default
    public final @Nullable Map<String, String> Headers; // optional request headers per attempt
	public final int GroupID;
	public long TotalSize;
	public final long RangeOffset;						// remote offset of local byte 0 when bIsRanged
	public final boolean bIsRanged;						// download only TotalSize bytes starting at RangeOffset

    private AsyncDownloadRequest(Builder b) {
        this.Id = Objects.requireNonNull(b.Id, "id");
        this.RequestId = b.RequestId;
        this.Urls = b.Urls;
        if (this.Urls.length == 0) 
			throw new IllegalArgumentException("urls must not be empty");
        this.MaxRetries = Math.max(0, b.MaxRetries);
        this.TargetFile = Objects.requireNonNull(b.TargetFile, "targetFile");
        this.bResumeIfPossible = b.bResumeIfPossible;
        this.Headers = (b.Headers == null || b.Headers.isEmpty()) ? null : Map.copyOf(b.Headers);
		this.GroupID = b.GroupID;
		this.TotalSize = b.bIsRanged ? b.RangeSize : b.TotalSize;
		this.RangeOffset = b.RangeOffset;
		this.bIsRanged = b.bIsRanged;
    }

    public static class Builder {
		private String Id;
		private String RequestId;
		private String[] Urls = new String[0];
		private int MaxRetries = 3;
		private File TargetFile;
		private boolean bResumeIfPossible = true;
		private Map<String, String> Headers;
		private int GroupID = 0;
		private long TotalSize = -1L;
		private long RangeOffset = 0L;
		private long RangeSize = 0L;
		private boolean bIsRanged = false;

        public Builder SetId(String Id) { 
			this.Id = Id; 
			return this; 
		}
        public Builder SetRequestId(String RequestId) { 
			this.RequestId = RequestId; 
			return this; 
		}
        public Builder SetUrls(String[] Urls) { 
			this.Urls = Urls; 
			return this; 
		}

        public Builder SetMaxRetries(int MaxRetries) { 
			this.MaxRetries = MaxRetries; 
			return this; 
		}
        public Builder SetTargetFile(File TargetFile) { 
			this.TargetFile = TargetFile; 
			return this; 
		}
        public Builder SetResumeIfPossible(boolean bResume) { 
			this.bResumeIfPossible = bResume; 
			return this; 
		}
        public Builder SetHeaders(Map<String, String> Headers) { 
			this.Headers = Headers; 
			return this; 
		}
		public Builder SetGroupID(int GroupID) {
			this.GroupID = GroupID;
			return this;
		}
		public Builder SetTotalSize(long TotalSize) {
			this.TotalSize = TotalSize;
			return this;
		}
		// A Size of 0 leaves the request as a whole-file download. A range's size takes precedence over SetTotalSize.
		public Builder SetRange(long Offset, long Size) {
			if (Size > 0) {
				this.RangeOffset = Offset;
				this.RangeSize = Size;
				this.bIsRanged = true;
			}
			return this;
		}
        public AsyncDownloadRequest Build() { 
			return new AsyncDownloadRequest(this); 
		}
    }
}
