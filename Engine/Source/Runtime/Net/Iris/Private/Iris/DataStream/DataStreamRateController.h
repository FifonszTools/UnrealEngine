// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Net/Core/Misc/ResizableCircularQueue.h"

namespace UE::Net::Private
{

struct FDataStreamRateControllerConfig
{
	float InitialBytesPerSecond = 65536.0f;
	/** The floor, kept under the ceiling. */
	float MinBytesPerSecond = 32768.0f;
	/** The ceiling; 0 uses the connection's rate limit, and the starting rate while that isn't known. */
	float MaxBytesPerSecond = 0.0f;
	/** How fast the rate rises while the rate group wants to send more than its credit allows. */
	float IncreaseBytesPerSecondPerSecond = 65536.0f;
	/** The rate is multiplied by this on a packet loss while the connection shows no sign of congestion: a loss its queue didn't cause. */
	float MildDecreaseFactor = 0.97f;
	/** The rate is multiplied by this on a packet loss once the sustained loss ratio or the sustained round trip inflation reaches its severe level. */
	float SevereDecreaseFactor = 0.5f;
	/**
	 * Sustained packet loss ratio, 0 to 1, at which a loss gets the severe decrease even without round trip inflation, and the rate stops rising; from BackgroundLossRatio up to it, both grow in proportion.
	 * The sustained ratio is the lowest loss ratio the group's own packet outcomes over LossSustainSeconds support at 95% confidence; other traffic on the connection doesn't count.
	 */
	float SevereLossRatio = 0.2f;
	/**
	 * Sustained packet loss ratio, 0 to 1, a link may lose without it being put down to the group's own rate: a lossy route loses about as much whatever is sent.
	 * Only sustained loss above it slows the rise and makes a loss's decrease stronger than MildDecreaseFactor, reaching the severe decrease at SevereLossRatio.
	 */
	float BackgroundLossRatio = 0.05f;
	/** How far back the group's own packet outcomes count toward the sustained loss ratio, kept per frame; 0 turns the sustained loss ratio off, leaving every loss the mild decrease. */
	float LossSustainSeconds = 1.0f;
	/** The sustained round trip time, as a multiple of its recent lowest, at which the connection counts as congested: above it the rate rises slower, and a loss lowers it by more than MildDecreaseFactor. */
	float CongestionRoundTripInflation = 1.5f;
	/** The sustained round trip time, as a multiple of its recent lowest, at which the rate stops rising, a loss gets the severe decrease, and the delay decrease takes its full step. */
	float SevereRoundTripInflation = 2.0f;
	/**
	 * How long the smoothed round trip time must stay up to count as inflated: the sustained round trip time is its lowest over at least this long,
	 * so a ping spike or a short frame hitch doesn't move the rate. The smoothing stretches a hitch's rise, so a hitch counts once that stretch outlasts this. 0 takes the smoothed round trip time as it is.
	 * Kept to at most an eighth of RoundTripBaselineSeconds, so a sustained rise registers before the baseline follows it.
	 */
	float DelaySustainSeconds = 0.5f;
	/** Least rise of the sustained round trip time over its recent lowest that counts as congestion, so a short round trip's jitter doesn't. */
	float MinCongestionDelaySeconds = 0.02f;
	/**
	 * Multiples of the longest recent interval between refills that the sustained round trip time may also rise without counting as congestion.
	 * An acknowledgement waits for the next frame on both ends, so longer frames lengthen the round trip without any queue on the route.
	 */
	float CongestionFrameTimeAllowance = 2.0f;
	/** How long a lowest smoothed round trip time stays the baseline congestion is measured against, so a longer route sets a new one. While packets are lost the baseline keeps its lowest. */
	float RoundTripBaselineSeconds = 10.0f;
	/**
	 * Share of the gap between the rate and its floor closed once per round trip while the sustained round trip time is inflated, lost packets or not:
	 * all of this share at SevereRoundTripInflation, less below it. Delay is weaker evidence of a saturated route than loss, so the rate nears the floor gradually. 0 leaves it to the losses.
	 */
	float DelayDecreaseStep = 0.1f;
	/** The most credit the rate group can save while it has nothing to send, in seconds of its rate. */
	float BurstSeconds = 0.1f;
};

/**
 * The send rate of an independent data stream rate group: credit earned at the current rate, spent by what the group writes.
 * Additive increase while the group is held back by its credit, slowed as sustained loss or congestion grows and stopped at their severe levels.
 * Multiplicative decrease on packet loss, at most once per round trip, by a factor that goes from mild to severe as sustained loss and congestion grow.
 * Congestion is the round trip time staying above its recent lowest, for longer than a hitch, by more than frame time explains: a queue filling up somewhere on the route.
 * Congestion without loss only moves the rate a step toward its floor per round trip, in proportion to how inflated the round trip is.
 * Loss without congestion, on a lossy or jittery link, gets the mild decrease; only loss that holds up above the route's background level grows it toward the severe one.
 *
 * TEMP: independent bandwidth is an experiment for Verse <predicts> (SOL-10438), not the intended design for data stream rate control. Rate groups
 * are expected to get settings of their own and to work with the connection's congestion control rather than run a controller each.
 */
class FDataStreamRateController
{
public:
	void Init(const FDataStreamRateControllerConfig& InConfig);

	/**
	 * Adds the credit earned since the last refill, and raises the rate if the group wanted to send more than it could since then.
	 * RealTimeSeconds is the wall clock the round trip time is measured on, which times the frames the frame time allowance covers; 0 if unknown, which times them on NowSeconds.
	 * RoundTripTimeSeconds is the connection's, smoothed over its acknowledged packets; RoundTripSampleCount counts those acknowledgements,
	 * so a refill that saw new ones takes the round trip time as a new measurement.
	 */
	void Refill(double NowSeconds, double RealTimeSeconds, float RoundTripTimeSeconds, uint32 RoundTripSampleCount);

	/** The connection's configured rate limit in bytes per second, 0 if unknown. */
	void SetConnectionMaxBytesPerSecond(float InConnectionMaxBytesPerSecond);
	float GetMaxBytesPerSecond() const;
	float GetMinBytesPerSecond() const;

	uint32 GetCreditBits() const;
	uint32 GetCreditBytes() const;
	float GetBytesPerSecond() const { return BytesPerSecond; }

	/** Can take the credit below zero, a debt later refills pay back before the group writes again. */
	void Spend(uint32 Bits);

	/** The group had more to write than its credit allowed. */
	void NoteHeldBack() { bHeldBack = true; }
	/** NoteHeldBack was called since the last refill. */
	bool IsHeldBack() const { return bHeldBack; }

	/** Starts the frame that packet outcomes reported from now on count in, and drops frames older than LossSustainSeconds; a frame's delivery statuses arrive before its first refill. */
	void NoteLossFrame(double NowSeconds);
	void OnPacketDelivered(double NowSeconds);
	void OnPacketLost(double NowSeconds, float RoundTripTimeSeconds);

	/** The factor the rate would be multiplied by on a packet loss now. */
	float GetDecreaseFactor() const;

	/** The sustained round trip time is far enough above its recent lowest to show a queue building up. */
	bool IsCongested() const;
	/** 0 below congestion, rising to 1 at SevereRoundTripInflation. */
	float GetCongestionSeverity() const;
	/** 0 up to BackgroundLossRatio of sustained loss, rising to 1 at SevereLossRatio. */
	float GetLossSeverity() const;

	/** 0 until the connection has measured one. */
	float GetSmoothedRoundTripTimeSeconds() const { return SmoothedRoundTripTimeSeconds; }
	/** The lowest smoothed round trip time over the last DelaySustainSeconds or more; negative until a whole window has been measured. */
	float GetSustainedRoundTripTimeSeconds() const;
	/**
	 * The lowest loss ratio the group's packet outcomes reported over the last LossSustainSeconds support at 95% confidence (the Wilson score interval's lower bound):
	 * near 0 for a lone loss, near the measured ratio once there are many outcomes. 0 without a loss or with fewer than MinSustainedLossOutcomes outcomes.
	 */
	float GetSustainedLossRatio() const;
	/** The recent lowest smoothed round trip time, 0 until there is one. */
	float GetBaselineRoundTripTimeSeconds() const;
	/** How much of the sustained round trip time's rise over its baseline is put down to frame time instead of a queue. */
	float GetFrameTimeAllowanceSeconds() const;

	uint32 GetPacketsDelivered() const { return PacketsDelivered; }
	uint32 GetPacketsLost() const { return PacketsLost; }

private:
	double GetMaxCreditBytes() const;
	double GetRateChangeIntervalSeconds(float RoundTripTimeSeconds) const;
	void NoteRoundTrip(double NowSeconds, float SmoothedSeconds, uint32 SampleCount);
	void NoteSustainedRoundTrip(double NowSeconds);
	void NoteRefillInterval(double NowSeconds, double IntervalSeconds);
	void NoteDeliveryStatus(double NowSeconds, bool bLost);
	/** The sustained round trip time less the frame time allowance: what a queue on the route may account for. */
	float GetQueuedRoundTripTimeSeconds() const;
	void ApplyDelayDecrease(double NowSeconds);

	/** Credit a rate group can always save, so one record of a slow group isn't held back forever. */
	static constexpr double MinBurstBytes = 256.0;
	/** Shortest wait between two decreases, and after a decrease before increasing, when the round trip time is unknown or shorter. */
	static constexpr double MinRateChangeIntervalSeconds = 0.1;
	/** Acknowledgements before the connection's smoothed round trip time counts toward the baseline: its first sample's weight in it has then fallen under 5%. */
	static constexpr uint32 BaselineSettleSamples = 24U;
	/** Half of the window the longest refill interval is kept over. */
	static constexpr double RefillIntervalHalfWindowSeconds = 1.0;
	/** Standard normal quantile for the 95% confidence the sustained loss ratio is bounded at. */
	static constexpr double LossConfidenceZ = 1.96;
	/** Fewest outcomes in the window the sustained loss ratio is judged on: under it one loss would read as near-severe, such as one lost of one at 21%. */
	static constexpr uint32 MinSustainedLossOutcomes = 10U;
	/** Longest LossSustainSeconds, which bounds the frames kept: one per frame of the window. */
	static constexpr float MaxLossSustainSeconds = 10.0f;
	/**
	 * Longest DelaySustainSeconds as a share of RoundTripBaselineSeconds. A rise takes up to two sustain windows to register and the baseline follows it after half a baseline window at the earliest,
	 * so this keeps a sustained rise counted as congestion for at least a quarter of the baseline window instead of becoming the baseline unseen.
	 */
	static constexpr float MaxDelaySustainBaselineShare = 0.125f;

	/** The packet outcomes reported during one frame. */
	struct FLossFrame
	{
		double StartSeconds = 0.0;
		uint32 Delivered = 0U;
		uint32 Lost = 0U;
	};

	FDataStreamRateControllerConfig Config;
	float BytesPerSecond = 0.0f;
	float ConnectionMaxBytesPerSecond = 0.0f;
	double CreditBytes = 0.0;
	double LastRefillSeconds = -1.0;
	double LastRefillRealTimeSeconds = 0.0;
	/** The last loss decrease, after which the rate waits a round trip before rising again. */
	double LastDecreaseSeconds = -1.0;
	/** The last delay decrease, which spaces delay decreases a round trip apart without holding the rise back. */
	double LastDelayDecreaseSeconds = -1.0;
	float SmoothedRoundTripTimeSeconds = 0.0f;
	bool bHasRoundTripSample = false;
	uint32 LastRoundTripSampleCount = 0U;
	double LastRoundTripSeconds = -1.0;
	/** The lowest smoothed round trip time of the current half of the baseline window and of the one before, negative for none. */
	float LowestRoundTripTimeSeconds[2] = {-1.0f, -1.0f};
	double LowestRoundTripWindowStartSeconds = -1.0;
	/** The lowest smoothed round trip time of the current DelaySustainSeconds window and of the one before, negative for none. */
	float LowestSustainRoundTripTimeSeconds[2] = {-1.0f, -1.0f};
	double SustainWindowStartSeconds = -1.0;
	/** The longest refill interval of the current half window and of the one before. */
	float LongestRefillIntervalSeconds[2] = {0.0f, 0.0f};
	double RefillIntervalWindowStartSeconds = -1.0;
	/** The frames of the last LossSustainSeconds, oldest first, and their outcomes summed. */
	TResizableCircularQueue<FLossFrame> LossFrames;
	uint32 LossWindowDelivered = 0U;
	uint32 LossWindowLost = 0U;
	/** A packet of the group was lost since the current half of the baseline window began: the baseline then keeps its lowest instead of rising. */
	bool bLostSinceWindowStart = false;
	uint32 PacketsDelivered = 0U;
	uint32 PacketsLost = 0U;
	bool bHeldBack = false;
};

}
