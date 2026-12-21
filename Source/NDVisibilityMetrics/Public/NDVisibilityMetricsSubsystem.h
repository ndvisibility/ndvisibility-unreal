#pragma once

#include "CoreMinimal.h"
#include "Subsystems/GameInstanceSubsystem.h"
#include "Interfaces/IHttpRequest.h"
#include "NDVisibilityMetricsSubsystem.generated.h"

UENUM(BlueprintType)
enum class ENDVisibilityMetricUnit : uint8
{
	None         UMETA(DisplayName = "None"),
	Count        UMETA(DisplayName = "Count"),
	Percent      UMETA(DisplayName = "Percent"),
	Seconds      UMETA(DisplayName = "Seconds"),
	Milliseconds UMETA(DisplayName = "Milliseconds"),
	Bytes        UMETA(DisplayName = "Bytes"),
	Usd          UMETA(DisplayName = "USD"),
	Eur          UMETA(DisplayName = "EUR"),
	Gbp          UMETA(DisplayName = "GBP"),
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(
	FNDVisibilityFlushSucceeded,
	int32, Accepted,
	int32, Duplicates,
	int32, Rejected);

DECLARE_DYNAMIC_MULTICAST_DELEGATE_TwoParams(
	FNDVisibilityFlushFailed,
	int32, StatusCode,
	const FString&, ErrorMessage);

struct FNDVisibilityMetricPoint
{
	FString Id;
	FString Name;
	double Value = 0.0;
	FString Unit;
	FString Timestamp;
	TMap<FString, FString> Dimensions;
};

/**
 * Official NDVisibility Custom Metrics SDK for Unreal Engine 5 (C++ and Blueprints).
 *
 * Batches custom gameplay and funnel metrics asynchronously to
 * POST https://api.ndvisibility.com/v1/custom-metrics with automatic
 * idempotency keys, UTC ISO 8601 timestamps, Retry-After handling on HTTP 429,
 * and exponential backoff on 5xx/network failures.
 *
 * Security notice: Anything shipped in a game client can be extracted by players.
 * Always use a write-only API key scoped to a single game for client telemetry.
 */
UCLASS(BlueprintType)
class NDVISIBILITYMETRICS_API UNDVisibilityMetricsSubsystem : public UGameInstanceSubsystem
{
	GENERATED_BODY()

public:
	static constexpr int32 MaxBatchSizeLimit = 100;
	static constexpr int32 MaxQueueSize = 1000;
	static constexpr int32 MaxDimensionsPerPoint = 5;
	static constexpr int32 MaxDimensionValueLength = 64;
	static constexpr double MaxAbsValue = 1e15;

	UPROPERTY(BlueprintAssignable, Category = "NDVisibility|Metrics")
	FNDVisibilityFlushSucceeded OnFlushSucceeded;

	UPROPERTY(BlueprintAssignable, Category = "NDVisibility|Metrics")
	FNDVisibilityFlushFailed OnFlushFailed;

	virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	virtual void Deinitialize() override;

	/** Configure credentials and optional default dimensions merged into every metric point. */
	UFUNCTION(BlueprintCallable, Category = "NDVisibility|Metrics", meta = (AutoCreateRefTerm = "DefaultDimensions"))
	void Configure(
		const FString& InGameId,
		const FString& InApiKey,
		const TMap<FString, FString>& DefaultDimensions,
		const FString& InBaseUrl = TEXT("https://api.ndvisibility.com"));

	/** Replace the default dimensions merged into every metric point. */
	UFUNCTION(BlueprintCallable, Category = "NDVisibility|Metrics")
	void SetDefaultDimensions(const TMap<FString, FString>& DefaultDimensions);

	/** Enable or disable metric collection (e.g. for player telemetry opt-out). */
	UFUNCTION(BlueprintCallable, Category = "NDVisibility|Metrics")
	void SetEnabled(bool bInEnabled);

	/** Enable or disable verbose logging to LogNDVisibilityMetrics. */
	UFUNCTION(BlueprintCallable, Category = "NDVisibility|Metrics")
	void SetDebugLogging(bool bInDebugLogging);

	/** Configure seconds between automatic periodic flushes (minimum 1.0s). */
	UFUNCTION(BlueprintCallable, Category = "NDVisibility|Metrics")
	void SetFlushIntervalSeconds(float InIntervalSeconds);

	/** Configure maximum points sent per HTTP request (clamped 1..100). */
	UFUNCTION(BlueprintCallable, Category = "NDVisibility|Metrics")
	void SetMaxBatchSize(int32 InMaxBatchSize);

	/** Queue a custom numeric metric point. Returns true if valid and queued. */
	UFUNCTION(BlueprintCallable, Category = "NDVisibility|Metrics", meta = (AutoCreateRefTerm = "Dimensions"))
	bool TrackMetric(
		const FString& MetricName,
		double Value,
		ENDVisibilityMetricUnit Unit,
		const TMap<FString, FString>& Dimensions,
		const FString& EventId = TEXT(""));

	/** Convenience helper for count metrics (e.g., tutorial_completed, boss_defeated). */
	UFUNCTION(BlueprintCallable, Category = "NDVisibility|Metrics", meta = (AutoCreateRefTerm = "Dimensions"))
	bool IncrementMetric(
		const FString& MetricName,
		double Amount,
		const TMap<FString, FString>& Dimensions,
		const FString& EventId = TEXT(""));

	/** C++ convenience overload for IncrementMetric with no per-point dimensions. */
	FORCEINLINE bool IncrementMetric(const FString& MetricName, double Amount = 1.0)
	{
		return IncrementMetric(MetricName, Amount, TMap<FString, FString>());
	}

	/** Convenience helper for millisecond timings (e.g., level_load_ms). */
	UFUNCTION(BlueprintCallable, Category = "NDVisibility|Metrics", meta = (AutoCreateRefTerm = "Dimensions"))
	bool TrackTimingMs(
		const FString& MetricName,
		double Milliseconds,
		const TMap<FString, FString>& Dimensions,
		const FString& EventId = TEXT(""));

	/** Convenience helper for durations in seconds (e.g., session_duration_s). */
	UFUNCTION(BlueprintCallable, Category = "NDVisibility|Metrics", meta = (AutoCreateRefTerm = "Dimensions"))
	bool TrackTimingSeconds(
		const FString& MetricName,
		double Seconds,
		const TMap<FString, FString>& Dimensions,
		const FString& EventId = TEXT(""));

	/** Immediately send up to MaxBatchSize queued points asynchronously. */
	UFUNCTION(BlueprintCallable, Category = "NDVisibility|Metrics")
	void Flush();

	/** Discard all unsent points currently in memory. */
	UFUNCTION(BlueprintCallable, Category = "NDVisibility|Metrics")
	void ClearQueue();

	/** Returns the number of queued metric points waiting to be sent. */
	UFUNCTION(BlueprintPure, Category = "NDVisibility|Metrics")
	int32 GetQueuedCount() const { return Queue.Num(); }

private:
	static FString UnitToApiString(ENDVisibilityMetricUnit Unit);
	static bool IsValidMetricName(const FString& Name);
	static bool IsValidDimensionKey(const FString& Key);
	static bool IsValidEventId(const FString& Id);
	static FString StripControlChars(const FString& Input);
	static TMap<FString, FString> SanitizeDimensions(const TMap<FString, FString>& Raw, bool bDebugLog);

	void RestartFlushTimer();
	void HandleHttpResponse(
		FHttpRequestPtr Request,
		FHttpResponsePtr Response,
		bool bConnectedSuccessfully,
		TArray<FNDVisibilityMetricPoint> SentBatch);
	void RequeueFront(const TArray<FNDVisibilityMetricPoint>& Batch);
	void ScheduleTransientRetry(const TArray<FNDVisibilityMetricPoint>& Batch, int32 StatusCode, const FString& Reason);

	FString GameId;
	FString ApiKey;
	FString BaseUrl = TEXT("https://api.ndvisibility.com");
	bool bEnabled = true;
	bool bDebugLogging = false;
	float FlushIntervalSeconds = 10.0f;
	int32 MaxBatchSize = MaxBatchSizeLimit;

	TMap<FString, FString> DefaultDimensionsMap;
	TArray<FNDVisibilityMetricPoint> Queue;

	bool bIsFlushing = false;
	int32 RetryCount = 0;
	double BlockedUntilSeconds = 0.0;
	FTimerHandle FlushTimerHandle;
};
