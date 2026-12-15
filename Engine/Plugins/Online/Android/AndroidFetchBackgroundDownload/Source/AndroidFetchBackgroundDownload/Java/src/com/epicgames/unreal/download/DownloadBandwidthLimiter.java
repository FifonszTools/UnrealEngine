// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

package com.epicgames.unreal.download;

import android.content.Context;
import androidx.annotation.Keep;
import com.epicgames.unreal.GameApplication;
import java.io.IOException;
import java.io.InterruptedIOException;
import java.lang.ref.WeakReference;
import java.time.Duration;
import java.util.List;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicLong;
import java.util.function.BooleanSupplier;
import okhttp3.Interceptor;
import okhttp3.MediaType;
import okhttp3.OkHttpClient;
import okhttp3.Protocol;
import okhttp3.Response;
import okhttp3.ResponseBody;
import okio.Buffer;
import okio.BufferedSource;
import okio.ForwardingSource;
import okio.Okio;
import okio.Timeout;

/**
 * Shared HTTP/1.1 receive bandwidth limiter for background downloads.
 * -1 removes the cap (unlimited mode); 0 suspends new reads and new requests without cancelling them.
 * Callers keep their normal HTTP/2 transport while unlimited and switch active downloads onto the
 * throttled HTTP/1.1 transport only while a finite limit (>= 0) is active.
 */
@Keep
public final class DownloadBandwidthLimiter
{
	public interface ModeListener
	{
		/** Invoked when the limiter changes between unlimited (-1), throttled (> 0), and suspended (0), or when enabled state changes. */
		void OnBandwidthLimitModeChanged(boolean bLimited, boolean bSuspended);
	}

	private static final String PREFS_NAME = "BackgroundDownload";
	private static final String PREF_ENABLED = "Http1BandwidthLimiting";

	// Okio RealBufferedSource refills in 8192-byte segments on empty-buffer reads.
	private static final int OKIO_SEGMENT_SIZE = 8192;
	private static final int MAX_BURST_BYTES = 65536;
	// Match AsyncDownloader's 5-minute per-read socket timeout so throttled transfers tolerate the same
	// slow network stalls as unlimited transfers (applied only during active reads, never while at 0 budget).
	private static final int DEFAULT_READ_TIMEOUT_MS = 300_000;

	private static final Object StateLock = new Object();
	private static final AtomicLong TotalReceivedBytes = new AtomicLong();
	private static final CopyOnWriteArrayList<WeakReference<ModeListener>> ModeListeners = new CopyOnWriteArrayList<>();

	private static boolean bInitialized;
	private static boolean bEnabled;
	private static long BytesPerSecond = -1L;
	private static double Tokens = MAX_BURST_BYTES;
	private static long LastRefillNanos = System.nanoTime();
	private static long LimitEpoch = 0L;
	private static long TotalZeroBudgetNanos = 0L;
	private static long ZeroBudgetStartNanos = 0L;
	private static volatile int ReadTimeoutMs = DEFAULT_READ_TIMEOUT_MS;
	private static int MaxDebtBytes = MAX_BURST_BYTES;

	private DownloadBandwidthLimiter() {}

	/** Called before native download requests start. Enabling requires an application restart. */
	@Keep
	public static void Configure(boolean bEnable, long InitialBytesPerSecond)
	{
		if (InitialBytesPerSecond < -1L)
		{
			throw new IllegalArgumentException("InitialBytesPerSecond < -1");
		}
		boolean bShouldNotify;
		boolean bNowLimited;
		boolean bNowSuspended;
		synchronized (StateLock)
		{
			final boolean bWasLimitedEffective = bEnabled && BytesPerSecond >= 0L;
			final boolean bWasSuspendedEffective = bEnabled && BytesPerSecond == 0L;
			bEnabled = bEnable;
			bInitialized = true;
			SetLimitLocked(InitialBytesPerSecond);
			bNowLimited = bEnabled && BytesPerSecond >= 0L;
			bNowSuspended = bEnabled && BytesPerSecond == 0L;
			bShouldNotify = (bWasLimitedEffective != bNowLimited) || (bWasSuspendedEffective != bNowSuspended);
		}
		GameApplication.getAppContext().getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
			.edit().putBoolean(PREF_ENABLED, bEnable).apply();
		if (bShouldNotify)
		{
			NotifyModeListeners(bNowLimited, bNowSuspended);
		}
	}

	/** -1 removes the cap; 0 suspends downloads without charging retries. */
	@Keep
	public static void SetLimit(long NewBytesPerSecond)
	{
		if (NewBytesPerSecond < -1L)
		{
			throw new IllegalArgumentException("NewBytesPerSecond < -1");
		}
		boolean bModeChanged;
		boolean bNowLimited;
		boolean bNowSuspended;
		synchronized (StateLock)
		{
			bModeChanged = SetLimitLocked(NewBytesPerSecond);
			bNowLimited = bEnabled && BytesPerSecond >= 0L;
			bNowSuspended = bEnabled && BytesPerSecond == 0L;
		}
		if (bModeChanged)
		{
			NotifyModeListeners(bNowLimited, bNowSuspended);
		}
	}

	/** Package-private test hook for exercising read timeouts quickly on host loopback tests. */
	static void SetReadTimeoutMsForTests(int TimeoutMs)
	{
		ReadTimeoutMs = Math.max(1_000, TimeoutMs);
	}

	/** Records the max concurrent connections so aggregate unpaid-segment debt is never forgiven across concurrent closes. */
	public static void NoteMaxConcurrentDownloads(int MaxConcurrent)
	{
		final int CandidateDebt = Math.max(MAX_BURST_BYTES, OKIO_SEGMENT_SIZE * Math.max(1, MaxConcurrent));
		synchronized (StateLock)
		{
			if (CandidateDebt > MaxDebtBytes)
			{
				MaxDebtBytes = CandidateDebt;
			}
		}
	}

	/** Monotonic network body bytes received across all background downloads in this process. */
	@Keep
	public static long GetTotalReceivedBytes()
	{
		return TotalReceivedBytes.get();
	}

	/** Monotonic nanoseconds spent with the bandwidth budget suspended at 0. */
	public static long GetCumulativeZeroBudgetNanos()
	{
		synchronized (StateLock)
		{
			if (BytesPerSecond == 0L)
			{
				return TotalZeroBudgetNanos + Math.max(0L, System.nanoTime() - ZeroBudgetStartNanos);
			}
			return TotalZeroBudgetNanos;
		}
	}

	public static boolean IsEnabled()
	{
		synchronized (StateLock)
		{
			EnsureInitializedLocked();
			return bEnabled;
		}
	}

	/** True when limiting is enabled and a finite budget (>= 0) is currently active. */
	public static boolean IsLimited()
	{
		synchronized (StateLock)
		{
			EnsureInitializedLocked();
			return bEnabled && BytesPerSecond >= 0L;
		}
	}

	/** True when limiting is enabled and the budget is currently 0 (downloads should be parked, not holding sockets open). */
	public static boolean IsSuspended()
	{
		synchronized (StateLock)
		{
			EnsureInitializedLocked();
			return bEnabled && BytesPerSecond == 0L;
		}
	}

	public static void AddModeListener(ModeListener Listener)
	{
		if (Listener == null)
		{
			return;
		}
		for (WeakReference<ModeListener> Ref : ModeListeners)
		{
			ModeListener Existing = Ref.get();
			if (Existing == null)
			{
				ModeListeners.remove(Ref);
			}
			else if (Existing == Listener)
			{
				return;
			}
		}
		ModeListeners.add(new WeakReference<>(Listener));
	}

	public static void RemoveModeListener(ModeListener Listener)
	{
		if (Listener == null)
		{
			return;
		}
		for (WeakReference<ModeListener> Ref : ModeListeners)
		{
			ModeListener Existing = Ref.get();
			if (Existing == null || Existing == Listener)
			{
				ModeListeners.remove(Ref);
			}
		}
	}

	/**
	 * Installs lightweight network-byte counting on unlimited clients so GetTotalReceivedBytes()
	 * reports compressed wire body bytes consistently across both unlimited and throttled modes.
	 */
	public static void ConfigureUnlimitedByteCounting(OkHttpClient.Builder Builder)
	{
		Builder.addNetworkInterceptor(CreateUnlimitedCountingInterceptor());
	}

	/**
	 * Configures an OkHttpClient.Builder exclusively for throttled HTTP/1.1 transfers.
	 * The unlimited client is never throttled by this class.
	 */
	public static void ConfigureThrottledClient(OkHttpClient.Builder Builder)
	{
		// Stock OkHttp HTTP/2 runs a connection reader ahead of body reads, so the throttled pool uses HTTP/1.1.
		Builder.protocols(List.of(Protocol.HTTP_1_1));
		// Application interceptor applies the current per-read timeout before Exchange creation.
		Builder.addInterceptor(CreateReadTimeoutInterceptor());
		// Network interceptor runs per wire exchange (including redirect follow-ups) and below BridgeInterceptor's
		// transparent gzip decompression, so metering and byte counting see compressed wire bytes.
		Builder.addNetworkInterceptor(CreateNetworkThrottleInterceptor());
		// Disable whole-call timeout so intentional budget suspension or slow pacing does not abort the request.
		Builder.callTimeout(Duration.ZERO);
		Builder.readTimeout(Duration.ofMillis(ReadTimeoutMs));
	}

	static Interceptor CreateUnlimitedCountingInterceptor()
	{
		return Chain ->
		{
			Response Response = Chain.proceed(Chain.request());
			ResponseBody Body = Response.body();
			if (Body == null)
			{
				return Response;
			}
			final long ExpectedContentLength = Body.contentLength();
			final boolean bIsHttp1 = (Response.protocol() == Protocol.HTTP_1_1 || Response.protocol() == Protocol.HTTP_1_0);
			final BufferedSource RawSource = Body.source();
			BufferedSource Source = Okio.buffer(new ForwardingSource(RawSource)
			{
				private long RemainingKnownBytes = ExpectedContentLength;
				private boolean bEofReached = (ExpectedContentLength == 0L);
				private boolean bClosed = false;

				@Override
				public long read(Buffer Sink, long ByteCount) throws IOException
				{
					long BytesRead = super.read(Sink, ByteCount);
					if (BytesRead == -1L)
					{
						bEofReached = true;
					}
					else if (BytesRead > 0L)
					{
						if (RemainingKnownBytes > 0L)
						{
							RemainingKnownBytes = Math.max(0L, RemainingKnownBytes - BytesRead);
							if (RemainingKnownBytes == 0L)
							{
								bEofReached = true;
							}
						}
						TotalReceivedBytes.addAndGet(BytesRead);
					}
					return BytesRead;
				}

				@Override
				public void close() throws IOException
				{
					if (bClosed)
					{
						return;
					}
					bClosed = true;
					if (bIsHttp1 && !bEofReached)
					{
						Timeout UnderlyingTimeout = delegate().timeout();
						if (!Chain.call().isCanceled())
						{
							// Drain small unread HTTP/1.1 bodies here (bounded to 100ms like OkHttp's
							// Http1ExchangeCodec.close) so bytes received for connection reuse are counted.
							final long DeadlineNanos = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(100L);
							final boolean bHadDeadline = UnderlyingTimeout.hasDeadline();
							final long PrevDeadline = bHadDeadline ? UnderlyingTimeout.deadlineNanoTime() : 0L;
							UnderlyingTimeout.deadlineNanoTime(DeadlineNanos);
							try
							{
								Buffer Discard = new Buffer();
								while (!bEofReached && System.nanoTime() - DeadlineNanos < 0L)
								{
									long Drained = super.read(Discard, OKIO_SEGMENT_SIZE);
									if (Drained <= 0L)
									{
										bEofReached = true;
										break;
									}
									TotalReceivedBytes.addAndGet(Drained);
									Discard.clear();
								}
							}
							catch (IOException Ignored)
							{
							}
							finally
							{
								if (!bEofReached)
								{
									// Prevent super.close() from performing a second uncounted drain.
									UnderlyingTimeout.deadlineNanoTime(System.nanoTime());
								}
								else if (bHadDeadline)
								{
									UnderlyingTimeout.deadlineNanoTime(PrevDeadline);
								}
								else
								{
									UnderlyingTimeout.clearDeadline();
								}
							}
						}
						else
						{
							// Cancelled HTTP/1.1 call: prevent uncounted discard in FixedLengthSource.close().
							UnderlyingTimeout.deadlineNanoTime(System.nanoTime());
						}
					}
					super.close();
				}
			});
			return Response.newBuilder().body(new ResponseBody()
			{
				@Override
				public MediaType contentType()
				{
					return Body.contentType();
				}

				@Override
				public long contentLength()
				{
					return Body.contentLength();
				}

				@Override
				public BufferedSource source()
				{
					return Source;
				}
			}).build();
		};
	}

	static Interceptor CreateReadTimeoutInterceptor()
	{
		return Chain ->
		{
			// Gate initial request before connection setup when budget is 0 so we don't open idle sockets.
			AwaitRequestStart(Chain.call()::isCanceled);
			Interceptor.Chain TimedChain = Chain.withReadTimeout(ReadTimeoutMs, TimeUnit.MILLISECONDS);
			return TimedChain.proceed(TimedChain.request());
		};
	}

	static Interceptor CreateNetworkThrottleInterceptor()
	{
		return Chain ->
		{
			// Re-check before every wire request (including redirect follow-ups after a mid-call drop to 0).
			AwaitRequestStart(Chain.call()::isCanceled);
			Response Response = Chain.proceed(Chain.request());
			ResponseBody Body = Response.body();
			if (Body == null)
			{
				return Response;
			}
			final long ExpectedContentLength = Body.contentLength();
			final BufferedSource RawSource = Body.source();
			BufferedSource Source = Okio.buffer(new ForwardingSource(RawSource)
			{
				private long RemainingKnownBytes = ExpectedContentLength;
				private boolean bEofReached = (ExpectedContentLength == 0L);
				private boolean bAccountedInitialBuffer = false;
				private long UnchargedBufferedBytes = 0L;
				private boolean bClosed = false;

				@Override
				public long read(Buffer Sink, long ByteCount) throws IOException
				{
					if (ByteCount == 0L)
					{
						return 0L;
					}
					if (bEofReached)
					{
						// Drain the underlying source immediately at EOF (e.g., Content-Length already satisfied)
						// without waiting for another bandwidth grant.
						return super.read(Sink, 1L);
					}

					// Check whether RawSource already holds buffered wire bytes (either leftover bytes from a prior
					// refill already paid for, or initial body bytes read in the same TCP segment as HTTP/1.1 headers).
					final long BufferedNow = RawSource.getBuffer().size();
					if (!bAccountedInitialBuffer)
					{
						bAccountedInitialBuffer = true;
						if (BufferedNow > 0L)
						{
							final long InitialBodyBytes = (RemainingKnownBytes > 0L)
								? Math.min(BufferedNow, RemainingKnownBytes)
								: BufferedNow;
							TotalReceivedBytes.addAndGet(InitialBodyBytes);
							UnchargedBufferedBytes = InitialBodyBytes;
						}
					}
					if (BufferedNow > 0L)
					{
						long FromBuffer = Math.min(ByteCount, BufferedNow);
						if (RemainingKnownBytes > 0L && RemainingKnownBytes < FromBuffer)
						{
							FromBuffer = RemainingKnownBytes;
						}
						if (UnchargedBufferedBytes > 0L)
						{
							// Pace uncharged buffered bytes (initial header-coalesced body or low-rate refill tail)
							// incrementally rather than waiting for the entire buffer upfront.
							final long ToCharge = Math.min(FromBuffer, UnchargedBufferedBytes);
							final long[] IgnoredEpoch = new long[1];
							final long Granted = TakeForWireRefill(ToCharge, Chain.call()::isCanceled, IgnoredEpoch);
							UnchargedBufferedBytes -= Granted;
							FromBuffer = Granted;
						}
						long BytesRead = super.read(Sink, FromBuffer);
						if (BytesRead == -1L)
						{
							bEofReached = true;
						}
						else if (BytesRead > 0L && RemainingKnownBytes > 0L)
						{
							RemainingKnownBytes = Math.max(0L, RemainingKnownBytes - BytesRead);
							if (RemainingKnownBytes == 0L)
							{
								bEofReached = true;
							}
						}
						return BytesRead;
					}

					// RawSource's buffer is empty, so one super.read() will trigger at most one Okio refill of
					// min(8192, RemainingKnownBytes) bytes from the socket. Reserve the refill size (or at least
					// ~250ms of budget at very low rates so progress continues instead of stalling across 0-budget pauses),
					// and settle any extra wire bytes pulled by Okio's 8 KiB refill against Tokens in finally.
					final long MaxWireRefill = (RemainingKnownBytes > 0L)
						? Math.min(OKIO_SEGMENT_SIZE, RemainingKnownBytes)
						: OKIO_SEGMENT_SIZE;
					final long[] GrantEpoch = new long[1];
					final long Reserved = TakeForWireRefill(MaxWireRefill, Chain.call()::isCanceled, GrantEpoch);
					final long ReadLimit = Math.min(ByteCount, Reserved);

					Timeout UnderlyingTimeout = delegate().timeout();
					UnderlyingTimeout.timeout(ReadTimeoutMs, TimeUnit.MILLISECONDS);
					long BytesRead = -1L;
					try
					{
						BytesRead = super.read(Sink, ReadLimit);
						if (BytesRead == -1L)
						{
							bEofReached = true;
						}
						else if (RemainingKnownBytes > 0L)
						{
							RemainingKnownBytes = Math.max(0L, RemainingKnownBytes - BytesRead);
							if (RemainingKnownBytes == 0L)
							{
								bEofReached = true;
							}
						}
						return BytesRead;
					}
					finally
					{
						final long ActualBytes = Math.max(0L, BytesRead);
						final long BufferedAfter = RawSource.getBuffer().size();
						// Total bytes pulled off the wire in this refill. Leftover bytes in RawSource.getBuffer()
						// are counted and settled against Tokens here so subsequent buffered reads do not double-charge.
						final long WireReceived = ActualBytes + BufferedAfter;
						if (WireReceived > 0L)
						{
							TotalReceivedBytes.addAndGet(WireReceived);
						}
						// If Okio's 8 KiB refill pulled more bytes than Reserved (low-rate path), charge the
						// already-buffered tail incrementally on subsequent buffered reads as well as debiting
						// Tokens so even single-segment small responses are paced to the configured rate.
						final long UnpaidWire = Math.max(0L, WireReceived - Reserved);
						final long UnpaidInBuffer = Math.min(BufferedAfter, UnpaidWire);
						if (UnpaidInBuffer > 0L)
						{
							UnchargedBufferedBytes += UnpaidInBuffer;
						}
						SettleWireRead(Reserved, WireReceived - UnpaidInBuffer, GrantEpoch[0]);
					}
				}

				@Override
				public void close() throws IOException
				{
					if (bClosed)
					{
						return;
					}
					bClosed = true;
					if (!bEofReached)
					{
						// Account for any initial header-coalesced body bytes already buffered in RawSource when a
						// response (e.g. redirect/error) is closed without ever calling read().
						if (!bAccountedInitialBuffer)
						{
							bAccountedInitialBuffer = true;
							final long BufferedNow = RawSource.getBuffer().size();
							if (BufferedNow > 0L)
							{
								final long InitialBodyBytes = (RemainingKnownBytes > 0L)
									? Math.min(BufferedNow, RemainingKnownBytes)
									: BufferedNow;
								TotalReceivedBytes.addAndGet(InitialBodyBytes);
								UnchargedBufferedBytes += InitialBodyBytes;
							}
						}
					}
					// If an unread response is closed while UnchargedBufferedBytes remain (e.g. cancelled before
					// reading the tail of a low-rate refill, or unread redirect/error body), debit them against
					// Tokens so aborted/unread responses don't evade the budget.
					if (UnchargedBufferedBytes > 0L)
					{
						DebitWireBytes(UnchargedBufferedBytes);
						UnchargedBufferedBytes = 0L;
					}
					// Prevent Http1ExchangeCodec.FixedLengthSource.close() from draining unread body bytes
					// outside the wrapper (both while limited and after returning to unlimited, so neither
					// throttling nor TotalReceivedBytes is bypassed).
					if (!bEofReached)
					{
						delegate().timeout().deadlineNanoTime(System.nanoTime());
					}
					super.close();
				}
			});
			return Response.newBuilder().body(new ResponseBody()
			{
				@Override
				public MediaType contentType()
				{
					return Body.contentType();
				}

				@Override
				public long contentLength()
				{
					return Body.contentLength();
				}

				@Override
				public BufferedSource source()
				{
					return Source;
				}
			}).build();
		};
	}

	private static void NotifyModeListeners(boolean bLimited, boolean bSuspended)
	{
		for (WeakReference<ModeListener> Ref : ModeListeners)
		{
			ModeListener Listener = Ref.get();
			if (Listener == null)
			{
				ModeListeners.remove(Ref);
			}
			else
			{
				Listener.OnBandwidthLimitModeChanged(bLimited, bSuspended);
			}
		}
	}

	private static void EnsureInitializedLocked()
	{
		if (!bInitialized)
		{
			bEnabled = GameApplication.getAppContext().getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
				.getBoolean(PREF_ENABLED, false);
			bInitialized = true;
			// A Java-only worker restart must not inherit a stale gameplay budget, especially zero.
			SetLimitLocked(-1L);
		}
	}

	private static boolean SetLimitLocked(long NewBytesPerSecond)
	{
		final boolean bWasLimited = BytesPerSecond >= 0L;
		final boolean bWasSuspended = BytesPerSecond == 0L;
		final long NowNanos = System.nanoTime();
		if (BytesPerSecond == 0L && NewBytesPerSecond != 0L)
		{
			TotalZeroBudgetNanos += Math.max(0L, NowNanos - ZeroBudgetStartNanos);
		}
		else if (BytesPerSecond != 0L && NewBytesPerSecond == 0L)
		{
			ZeroBudgetStartNanos = NowNanos;
		}
		RefillLocked();
		if (NewBytesPerSecond == 0L)
		{
			if (BytesPerSecond < 0L)
			{
				// Entering 0-budget directly from unlimited clears saved unlimited burst credit
				// while preserving any negative debt.
				Tokens = Math.min(0.0, Tokens);
			}
			else if (BytesPerSecond > 0L)
			{
				// Drop burst credit above one Okio refill segment, but preserve sub-segment credit (and negative debt)
				// so small positive allocations alternating with 0-budget pauses still accrue toward a read grant
				// instead of starving indefinitely, while preventing large bursts from spilling across a pause.
				final double MaxRetainedAtZero = Math.min(OKIO_SEGMENT_SIZE, Math.max(1.0, (double) BytesPerSecond / 4.0));
				Tokens = Math.min(MaxRetainedAtZero, Tokens);
			}
			// Repeated SetLimit(0) calls leave retained fractional credit / debt unchanged.
			++LimitEpoch;
		}
		else if (NewBytesPerSecond > 0L)
		{
			if (BytesPerSecond < 0L)
			{
				// Entering limited mode from unlimited clears the unlimited burst so lobby credit cannot spill into gameplay.
				Tokens = Math.min(0.0, Tokens);
				++LimitEpoch;
			}
			else if (NewBytesPerSecond < BytesPerSecond)
			{
				// Clamp burst to at most one refill window (~1s of the new rate, at least one 8 KiB Okio segment)
				// rather than zeroing Tokens, so repeated small rate adjustments (e.g. allocator jitter) cannot starve downloads.
				final double MaxRetainedBurst = Math.min(MAX_BURST_BYTES, Math.max(OKIO_SEGMENT_SIZE, (double) NewBytesPerSecond));
				Tokens = Math.min(Tokens, MaxRetainedBurst);
			}
		}
		else
		{
			Tokens = MAX_BURST_BYTES;
			++LimitEpoch;
		}
		BytesPerSecond = NewBytesPerSecond;
		StateLock.notifyAll();
		final boolean bNowLimited = BytesPerSecond >= 0L;
		final boolean bNowSuspended = BytesPerSecond == 0L;
		return bEnabled && ((bWasLimited != bNowLimited) || (bWasSuspended != bNowSuspended));
	}

	private static void AwaitRequestStart(BooleanSupplier IsCanceled) throws IOException
	{
		synchronized (StateLock)
		{
			while (true)
			{
				CheckCanceled(IsCanceled);
				if (BytesPerSecond != 0L)
				{
					return;
				}
				AwaitBudgetLocked(100L);
			}
		}
	}

	/**
	 * Reserves bandwidth before an empty-buffer Okio refill (or an uncharged initial header-coalesced chunk).
	 * At normal rates (>= 32 KiB/s), BytesPerSecond / 4 >= 8 KiB so this reserves the full MaxWireRefill
	 * upfront and the wire read never exceeds granted tokens. At lower rates, caps the wait threshold at
	 * ~250ms of budget (min 1 byte) so reads make prompt progress and cannot starve across periodic
	 * zero-budget pauses; any extra wire bytes pulled by Okio's 8 KiB refill are debited in SettleWireRead()
	 * so the sustained rate holds.
	 */
	private static long TakeForWireRefill(long MaxWireRefill, BooleanSupplier IsCanceled, long[] OutEpoch) throws IOException
	{
		synchronized (StateLock)
		{
			while (true)
			{
				CheckCanceled(IsCanceled);
				RefillLocked();
				if (BytesPerSecond < 0L)
				{
					OutEpoch[0] = LimitEpoch;
					return MaxWireRefill;
				}
				if (BytesPerSecond > 0L)
				{
					// Wait up to ~250ms (max 8 KiB) for a refill grant, capped by MaxWireRefill.
					final long EffectiveThreshold = Math.max(1L, Math.min(MaxWireRefill, BytesPerSecond / 4L));
					if (Tokens >= EffectiveThreshold)
					{
						final long Grant = Math.min(MaxWireRefill, (long) Math.floor(Tokens));
						Tokens -= Grant;
						OutEpoch[0] = LimitEpoch;
						return Grant;
					}
					double MissingBytes = Math.max(1.0, EffectiveThreshold - Tokens);
					long NeededMs = (long) Math.ceil(MissingBytes * 1000.0 / (double) BytesPerSecond);
					long WaitMs = Math.max(1L, Math.min(100L, NeededMs));
					AwaitBudgetLocked(WaitMs);
				}
				else
				{
					AwaitBudgetLocked(100L);
				}
			}
		}
	}

	private static void DebitWireBytes(long Bytes)
	{
		if (Bytes <= 0L)
		{
			return;
		}
		synchronized (StateLock)
		{
			// Debit in any finite-limit state (including 0) so bytes received before a 0-budget drop are
			// still repaid once the limit becomes positive again.
			if (BytesPerSecond >= 0L)
			{
				Tokens = Math.max(-(double) MaxDebtBytes, Tokens - Bytes);
			}
		}
	}

	private static void SettleWireRead(long Reserved, long WireReceived, long Epoch)
	{
		final long Delta = Reserved - WireReceived;
		if (Delta == 0L)
		{
			return;
		}
		synchronized (StateLock)
		{
			if (Delta > 0L)
			{
				if (BytesPerSecond > 0L && Epoch == LimitEpoch)
				{
					// Cap refunds at the current rate's burst ceiling so an unused reservation from a higher rate
					// cannot restore burst above the new lowered rate while still preserving unused reservation credit.
					final double MaxBurstForCurrentRate = Math.min(MAX_BURST_BYTES, Math.max(OKIO_SEGMENT_SIZE, (double) BytesPerSecond));
					Tokens = Math.min(MaxBurstForCurrentRate, Tokens + Delta);
					StateLock.notifyAll();
				}
			}
			else if (BytesPerSecond >= 0L)
			{
				// Okio's 8 KiB segment refill pulled more wire bytes than Reserved (low-rate path).
				// Debit the excess even if budget just dropped to 0 so subsequent reads repay the overage.
				Tokens = Math.max(-(double) MaxDebtBytes, Tokens + Delta);
			}
		}
	}

	private static void RefillLocked()
	{
		long Now = System.nanoTime();
		long ElapsedNanos = Now - LastRefillNanos;
		if (BytesPerSecond > 0L && ElapsedNanos > 0L)
		{
			double Added = (double) ElapsedNanos * (double) BytesPerSecond / 1_000_000_000.0;
			Tokens = Math.min(MAX_BURST_BYTES, Tokens + Added);
		}
		LastRefillNanos = Now;
	}

	private static void CheckCanceled(BooleanSupplier IsCanceled) throws IOException
	{
		if (IsCanceled.getAsBoolean())
		{
			throw new IOException("Canceled");
		}
		if (Thread.currentThread().isInterrupted())
		{
			throw new InterruptedIOException("interrupted");
		}
	}

	private static void AwaitBudgetLocked(long WaitMs) throws InterruptedIOException
	{
		try
		{
			// Call.cancel() may not interrupt a blocked interceptor thread; bounded waits observe cancellation promptly.
			StateLock.wait(WaitMs);
		}
		catch (InterruptedException e)
		{
			Thread.currentThread().interrupt();
			throw new InterruptedIOException("interrupted");
		}
	}

	// Test hooks for standalone host verification without an Android Context.
	static void ConfigureForTests(boolean bEnable, long InitialBytesPerSecond)
	{
		boolean bShouldNotify;
		boolean bNowLimited;
		boolean bNowSuspended;
		synchronized (StateLock)
		{
			final boolean bWasLimitedEffective = bEnabled && BytesPerSecond >= 0L;
			final boolean bWasSuspendedEffective = bEnabled && BytesPerSecond == 0L;
			bEnabled = bEnable;
			bInitialized = true;
			TotalReceivedBytes.set(0L);
			final long NowNanos = System.nanoTime();
			LastRefillNanos = NowNanos;
			TotalZeroBudgetNanos = 0L;
			ZeroBudgetStartNanos = NowNanos;
			++LimitEpoch;
			Tokens = InitialBytesPerSecond == 0L ? 0.0 : MAX_BURST_BYTES;
			BytesPerSecond = InitialBytesPerSecond;
			bNowLimited = bEnabled && BytesPerSecond >= 0L;
			bNowSuspended = bEnabled && BytesPerSecond == 0L;
			bShouldNotify = (bWasLimitedEffective != bNowLimited) || (bWasSuspendedEffective != bNowSuspended);
			StateLock.notifyAll();
		}
		if (bShouldNotify)
		{
			NotifyModeListeners(bNowLimited, bNowSuspended);
		}
	}
}
