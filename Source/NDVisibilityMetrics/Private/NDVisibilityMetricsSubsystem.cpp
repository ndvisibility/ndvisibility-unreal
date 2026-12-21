#include "NDVisibilityMetricsSubsystem.h"
#include "NDVisibilityMetricsModule.h"

#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Engine/GameInstance.h"
#include "HttpModule.h"
#include "Interfaces/IHttpResponse.h"
#include "Misc/DateTime.h"
#include "Misc/Guid.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "TimerManager.h"

namespace
{
	constexpr int32 MaxRetryAttempts = 5;
	const TCHAR* IngestPath = TEXT("/v1/custom-metrics");
	const TCHAR* DefaultApiBaseUrl = TEXT("https://api.ndvisibility.com");
}

void UNDVisibilityMetricsSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);
	RestartFlushTimer();
}

void UNDVisibilityMetricsSubsystem::Deinitialize()
{
	if (UGameInstance* GI = GetGameInstance())
	{
		GI->GetTimerManager().ClearTimer(FlushTimerHandle);
	}
	Flush();
	Super::Deinitialize();
}

void UNDVisibilityMetricsSubsystem::Configure(
	const FString& InGameId,
	const FString& InApiKey,
	const TMap<FString, FString>& DefaultDimensions,
	const FString& InBaseUrl)
{
	GameId = InGameId.TrimStartAndEnd();
	ApiKey = InApiKey.TrimStartAndEnd();

	BaseUrl = InBaseUrl.TrimStartAndEnd();
	while (BaseUrl.EndsWith(TEXT("/")))
	{
		BaseUrl.LeftChopInline(1);
	}
	if (BaseUrl.IsEmpty())
	{
		BaseUrl = DefaultApiBaseUrl;
	}

	SetDefaultDimensions(DefaultDimensions);
	RestartFlushTimer();
}

void UNDVisibilityMetricsSubsystem::SetDefaultDimensions(const TMap<FString, FString>& DefaultDimensions)
{
	DefaultDimensionsMap = SanitizeDimensions(DefaultDimensions, bDebugLogging);
}

void UNDVisibilityMetricsSubsystem::SetEnabled(bool bInEnabled)
{
	bEnabled = bInEnabled;
}

void UNDVisibilityMetricsSubsystem::SetDebugLogging(bool bInDebugLogging)
{
	bDebugLogging = bInDebugLogging;
}

void UNDVisibilityMetricsSubsystem::SetFlushIntervalSeconds(float InIntervalSeconds)
{
	FlushIntervalSeconds = FMath::Max(1.0f, InIntervalSeconds);
	RestartFlushTimer();
}

void UNDVisibilityMetricsSubsystem::SetMaxBatchSize(int32 InMaxBatchSize)
{
	MaxBatchSize = FMath::Clamp(InMaxBatchSize, 1, MaxBatchSizeLimit);
}

bool UNDVisibilityMetricsSubsystem::TrackMetric(
	const FString& MetricName,
	double Value,
	ENDVisibilityMetricUnit Unit,
	const TMap<FString, FString>& Dimensions,
	const FString& EventId)
{
	if (!bEnabled)
	{
		return false;
	}

	const FString CleanName = MetricName.TrimStartAndEnd();
	if (!IsValidMetricName(CleanName))
	{
		if (bDebugLogging)
		{
			UE_LOG(LogNDVisibilityMetrics, Warning, TEXT("Invalid metric name '%s'. Must match ^[a-z][a-z0-9_.]{0,63}$ and not start with 'ndv.'."), *CleanName);
		}
		return false;
	}

	if (!FMath::IsFinite(Value) || FMath::Abs(Value) > MaxAbsValue)
	{
		if (bDebugLogging)
		{
			UE_LOG(LogNDVisibilityMetrics, Warning, TEXT("Invalid metric value for '%s': must be finite and within +/-1e15."), *CleanName);
		}
		return false;
	}

	TMap<FString, FString> MergedDimensions = DefaultDimensionsMap;
	for (const TPair<FString, FString>& Pair : Dimensions)
	{
		MergedDimensions.Add(Pair.Key, Pair.Value);
	}
	TMap<FString, FString> CleanDimensions = SanitizeDimensions(MergedDimensions, bDebugLogging);

	FString CleanId = EventId.TrimStartAndEnd();
	if (CleanId.IsEmpty() || !IsValidEventId(CleanId))
	{
		if (!CleanId.IsEmpty() && bDebugLogging)
		{
			UE_LOG(LogNDVisibilityMetrics, Warning, TEXT("Invalid EventId '%s'. Falling back to generated GUID."), *CleanId);
		}
		CleanId = FGuid::NewGuid().ToString(EGuidFormats::Digits);
	}

	FNDVisibilityMetricPoint Point;
	Point.Id = MoveTemp(CleanId);
	Point.Name = CleanName;
	Point.Value = Value;
	Point.Unit = UnitToApiString(Unit);
	Point.Timestamp = FDateTime::UtcNow().ToIso8601();
	Point.Dimensions = MoveTemp(CleanDimensions);

	if (Queue.Num() >= MaxQueueSize)
	{
		Queue.RemoveAt(0);
		if (bDebugLogging)
		{
			UE_LOG(LogNDVisibilityMetrics, Warning, TEXT("Queue full (%d). Dropped oldest point."), MaxQueueSize);
		}
	}

	Queue.Add(MoveTemp(Point));

	if (Queue.Num() >= MaxBatchSize)
	{
		Flush();
	}

	return true;
}

bool UNDVisibilityMetricsSubsystem::IncrementMetric(
	const FString& MetricName,
	double Amount,
	const TMap<FString, FString>& Dimensions,
	const FString& EventId)
{
	return TrackMetric(MetricName, Amount, ENDVisibilityMetricUnit::Count, Dimensions, EventId);
}

bool UNDVisibilityMetricsSubsystem::TrackTimingMs(
	const FString& MetricName,
	double Milliseconds,
	const TMap<FString, FString>& Dimensions,
	const FString& EventId)
{
	return TrackMetric(MetricName, Milliseconds, ENDVisibilityMetricUnit::Milliseconds, Dimensions, EventId);
}

bool UNDVisibilityMetricsSubsystem::TrackTimingSeconds(
	const FString& MetricName,
	double Seconds,
	const TMap<FString, FString>& Dimensions,
	const FString& EventId)
{
	return TrackMetric(MetricName, Seconds, ENDVisibilityMetricUnit::Seconds, Dimensions, EventId);
}

void UNDVisibilityMetricsSubsystem::ClearQueue()
{
	Queue.Empty();
}

void UNDVisibilityMetricsSubsystem::Flush()
{
	if (!bEnabled || bIsFlushing || Queue.Num() == 0)
	{
		return;
	}

	if (GameId.IsEmpty() || ApiKey.IsEmpty())
	{
		if (bDebugLogging)
		{
			UE_LOG(LogNDVisibilityMetrics, Warning, TEXT("Cannot flush metrics: call Configure(GameId, ApiKey) first."));
		}
		return;
	}

	const double Now = FPlatformTime::Seconds();
	if (Now < BlockedUntilSeconds)
	{
		if (bDebugLogging)
		{
			UE_LOG(LogNDVisibilityMetrics, Log, TEXT("Flush paused due to backoff/Retry-After (%.1fs remaining)."), BlockedUntilSeconds - Now);
		}
		return;
	}

	const int32 BatchCount = FMath::Min(Queue.Num(), MaxBatchSize);
	TArray<FNDVisibilityMetricPoint> Batch;
	Batch.Reserve(BatchCount);
	for (int32 i = 0; i < BatchCount; ++i)
	{
		Batch.Add(MoveTemp(Queue[i]));
	}
	Queue.RemoveAt(0, BatchCount);

	TSharedRef<FJsonObject> RootObj = MakeShared<FJsonObject>();
	RootObj->SetStringField(TEXT("gameId"), GameId);

	TArray<TSharedPtr<FJsonValue>> MetricsArray;
	MetricsArray.Reserve(Batch.Num());
	for (const FNDVisibilityMetricPoint& Point : Batch)
	{
		TSharedRef<FJsonObject> PointObj = MakeShared<FJsonObject>();
		PointObj->SetStringField(TEXT("id"), Point.Id);
		PointObj->SetStringField(TEXT("name"), Point.Name);
		PointObj->SetNumberField(TEXT("value"), Point.Value);
		PointObj->SetStringField(TEXT("unit"), Point.Unit);
		PointObj->SetStringField(TEXT("timestamp"), Point.Timestamp);

		if (Point.Dimensions.Num() > 0)
		{
			TSharedRef<FJsonObject> DimObj = MakeShared<FJsonObject>();
			for (const TPair<FString, FString>& Pair : Point.Dimensions)
			{
				DimObj->SetStringField(Pair.Key, Pair.Value);
			}
			PointObj->SetObjectField(TEXT("dimensions"), DimObj);
		}

		MetricsArray.Add(MakeShared<FJsonValueObject>(PointObj));
	}
	RootObj->SetArrayField(TEXT("metrics"), MetricsArray);

	FString Body;
	TSharedRef<TJsonWriter<>> Writer = TJsonWriterFactory<>::Create(&Body);
	FJsonSerializer::Serialize(RootObj, Writer);

	TSharedRef<IHttpRequest, ESPMode::ThreadSafe> Request = FHttpModule::Get().CreateRequest();
	Request->SetURL(BaseUrl + IngestPath);
	Request->SetVerb(TEXT("POST"));
	Request->SetHeader(TEXT("Authorization"), FString::Printf(TEXT("Bearer %s"), *ApiKey));
	Request->SetHeader(TEXT("Content-Type"), TEXT("application/json"));
	Request->SetHeader(TEXT("User-Agent"), TEXT("ndvisibility-unreal/1.0.0"));
	Request->SetTimeout(15.0f);
	Request->SetContentAsString(Body);

	bIsFlushing = true;

	TSharedRef<TArray<FNDVisibilityMetricPoint>> SharedBatch =
		MakeShared<TArray<FNDVisibilityMetricPoint>>(MoveTemp(Batch));

	TWeakObjectPtr<UNDVisibilityMetricsSubsystem> WeakThis(this);
	Request->OnProcessRequestComplete().BindLambda(
		[WeakThis, SharedBatch](FHttpRequestPtr Req, FHttpResponsePtr Resp, bool bConnected)
		{
			if (UNDVisibilityMetricsSubsystem* Self = WeakThis.Get())
			{
				Self->HandleHttpResponse(Req, Resp, bConnected, MoveTemp(*SharedBatch));
			}
		});

	if (!Request->ProcessRequest())
	{
		bIsFlushing = false;
		ScheduleTransientRetry(*SharedBatch, 0, TEXT("Failed to dispatch HTTP request"));
	}
}

void UNDVisibilityMetricsSubsystem::HandleHttpResponse(
	FHttpRequestPtr Request,
	FHttpResponsePtr Response,
	bool bConnectedSuccessfully,
	TArray<FNDVisibilityMetricPoint> SentBatch)
{
	bIsFlushing = false;

	if (!bConnectedSuccessfully || !Response.IsValid())
	{
		ScheduleTransientRetry(SentBatch, 0, TEXT("Network connection error"));
		return;
	}

	const int32 StatusCode = Response->GetResponseCode();
	const FString ResponseBody = Response->GetContentAsString();

	if (StatusCode >= 200 && StatusCode < 300)
	{
		RetryCount = 0;
		int32 Accepted = 0;
		int32 Duplicates = 0;
		int32 Rejected = 0;

		TSharedPtr<FJsonObject> Parsed;
		TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(ResponseBody);
		if (FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid())
		{
			Parsed->TryGetNumberField(TEXT("accepted"), Accepted);
			Parsed->TryGetNumberField(TEXT("duplicates"), Duplicates);
			Parsed->TryGetNumberField(TEXT("rejected"), Rejected);
		}

		if (bDebugLogging)
		{
			UE_LOG(LogNDVisibilityMetrics, Log, TEXT("Flushed metrics: accepted=%d duplicates=%d rejected=%d"), Accepted, Duplicates, Rejected);
		}
		OnFlushSucceeded.Broadcast(Accepted, Duplicates, Rejected);

		if (Queue.Num() > 0)
		{
			Flush();
		}
		return;
	}

	if (StatusCode == 429)
	{
		float RetryAfterSeconds = 60.0f;
		const FString RetryAfterHeader = Response->GetHeader(TEXT("Retry-After"));
		if (!RetryAfterHeader.IsEmpty())
		{
			RetryAfterSeconds = FMath::Max(60.0f, FCString::Atof(*RetryAfterHeader));
		}
		BlockedUntilSeconds = FPlatformTime::Seconds() + RetryAfterSeconds;
		RequeueFront(SentBatch);

		const FString Msg = FString::Printf(TEXT("Daily quota reached (HTTP 429). Pausing flushes for %.0fs."), RetryAfterSeconds);
		if (bDebugLogging)
		{
			UE_LOG(LogNDVisibilityMetrics, Warning, TEXT("%s"), *Msg);
		}
		OnFlushFailed.Broadcast(StatusCode, Msg);
		return;
	}

	if (StatusCode >= 500)
	{
		ScheduleTransientRetry(SentBatch, StatusCode, FString::Printf(TEXT("Server error HTTP %d: %s"), StatusCode, *ResponseBody));
		return;
	}

	// Permanent 4xx (400, 401, 403, 404, 413): drop batch instead of retrying indefinitely.
	RetryCount = 0;
	const FString ErrMsg = FString::Printf(TEXT("Permanent error HTTP %d (batch dropped): %s"), StatusCode, *ResponseBody);
	if (bDebugLogging)
	{
		UE_LOG(LogNDVisibilityMetrics, Warning, TEXT("%s"), *ErrMsg);
	}
	OnFlushFailed.Broadcast(StatusCode, ErrMsg);
}

void UNDVisibilityMetricsSubsystem::ScheduleTransientRetry(
	const TArray<FNDVisibilityMetricPoint>& Batch,
	int32 StatusCode,
	const FString& Reason)
{
	++RetryCount;
	if (RetryCount <= MaxRetryAttempts)
	{
		const double Delay = FMath::Min(FMath::Pow(2.0, static_cast<double>(RetryCount)), 60.0);
		BlockedUntilSeconds = FPlatformTime::Seconds() + Delay;
		RequeueFront(Batch);
		if (bDebugLogging)
		{
			UE_LOG(LogNDVisibilityMetrics, Warning, TEXT("%s. Retrying in %.0fs (attempt %d/%d)."), *Reason, Delay, RetryCount, MaxRetryAttempts);
		}
	}
	else
	{
		RetryCount = 0;
		if (bDebugLogging)
		{
			UE_LOG(LogNDVisibilityMetrics, Warning, TEXT("%s. Max retries reached; dropping %d point(s)."), *Reason, Batch.Num());
		}
	}
	OnFlushFailed.Broadcast(StatusCode, Reason);
}

void UNDVisibilityMetricsSubsystem::RequeueFront(const TArray<FNDVisibilityMetricPoint>& Batch)
{
	if (Batch.Num() == 0)
	{
		return;
	}
	Queue.Insert(Batch, 0);
	if (Queue.Num() > MaxQueueSize)
	{
		Queue.RemoveAt(0, Queue.Num() - MaxQueueSize);
	}
}

void UNDVisibilityMetricsSubsystem::RestartFlushTimer()
{
	if (UGameInstance* GI = GetGameInstance())
	{
		GI->GetTimerManager().ClearTimer(FlushTimerHandle);
		GI->GetTimerManager().SetTimer(
			FlushTimerHandle,
			this,
			&UNDVisibilityMetricsSubsystem::Flush,
			FlushIntervalSeconds,
			true);
	}
}

FString UNDVisibilityMetricsSubsystem::UnitToApiString(ENDVisibilityMetricUnit Unit)
{
	switch (Unit)
	{
	case ENDVisibilityMetricUnit::Count:        return TEXT("count");
	case ENDVisibilityMetricUnit::Percent:      return TEXT("percent");
	case ENDVisibilityMetricUnit::Seconds:      return TEXT("seconds");
	case ENDVisibilityMetricUnit::Milliseconds: return TEXT("milliseconds");
	case ENDVisibilityMetricUnit::Bytes:        return TEXT("bytes");
	case ENDVisibilityMetricUnit::Usd:          return TEXT("usd");
	case ENDVisibilityMetricUnit::Eur:          return TEXT("eur");
	case ENDVisibilityMetricUnit::Gbp:          return TEXT("gbp");
	case ENDVisibilityMetricUnit::None:
	default:                                    return TEXT("none");
	}
}

bool UNDVisibilityMetricsSubsystem::IsValidMetricName(const FString& Name)
{
	if (Name.IsEmpty() || Name.Len() > 64 || Name.StartsWith(TEXT("ndv."), ESearchCase::CaseSensitive))
	{
		return false;
	}
	const TCHAR First = Name[0];
	if (First < TEXT('a') || First > TEXT('z'))
	{
		return false;
	}
	for (int32 i = 1; i < Name.Len(); ++i)
	{
		const TCHAR C = Name[i];
		const bool bValid = (C >= TEXT('a') && C <= TEXT('z')) ||
			(C >= TEXT('0') && C <= TEXT('9')) ||
			C == TEXT('_') || C == TEXT('.');
		if (!bValid)
		{
			return false;
		}
	}
	return true;
}

bool UNDVisibilityMetricsSubsystem::IsValidDimensionKey(const FString& Key)
{
	if (Key.IsEmpty() || Key.Len() > 32)
	{
		return false;
	}
	for (int32 i = 0; i < Key.Len(); ++i)
	{
		const TCHAR C = Key[i];
		const bool bValid = (C >= TEXT('a') && C <= TEXT('z')) ||
			(C >= TEXT('0') && C <= TEXT('9')) ||
			C == TEXT('_');
		if (!bValid)
		{
			return false;
		}
	}
	return true;
}

bool UNDVisibilityMetricsSubsystem::IsValidEventId(const FString& Id)
{
	if (Id.IsEmpty() || Id.Len() > 64)
	{
		return false;
	}
	for (int32 i = 0; i < Id.Len(); ++i)
	{
		const TCHAR C = Id[i];
		const bool bValid = (C >= TEXT('a') && C <= TEXT('z')) ||
			(C >= TEXT('A') && C <= TEXT('Z')) ||
			(C >= TEXT('0') && C <= TEXT('9')) ||
			C == TEXT('_') || C == TEXT('.') || C == TEXT(':') || C == TEXT('-');
		if (!bValid)
		{
			return false;
		}
	}
	return true;
}

FString UNDVisibilityMetricsSubsystem::StripControlChars(const FString& Input)
{
	FString Out;
	Out.Reserve(Input.Len());
	for (int32 i = 0; i < Input.Len(); ++i)
	{
		const TCHAR C = Input[i];
		if (C >= 0x20 && C != 0x7F)
		{
			Out.AppendChar(C);
		}
	}
	return Out;
}

TMap<FString, FString> UNDVisibilityMetricsSubsystem::SanitizeDimensions(
	const TMap<FString, FString>& Raw,
	bool bDebugLog)
{
	TMap<FString, FString> Result;
	for (const TPair<FString, FString>& Pair : Raw)
	{
		if (Result.Num() >= MaxDimensionsPerPoint)
		{
			if (bDebugLog)
			{
				UE_LOG(LogNDVisibilityMetrics, Warning, TEXT("Maximum of %d dimensions per point reached; extra dimensions ignored."), MaxDimensionsPerPoint);
			}
			break;
		}

		const FString Key = Pair.Key.TrimStartAndEnd().ToLower();
		if (!IsValidDimensionKey(Key))
		{
			if (bDebugLog)
			{
				UE_LOG(LogNDVisibilityMetrics, Warning, TEXT("Skipping invalid dimension key '%s' (must match ^[a-z0-9_]{1,32}$)."), *Key);
			}
			continue;
		}

		FString Val = StripControlChars(Pair.Value.TrimStartAndEnd());
		if (Val.IsEmpty())
		{
			continue;
		}
		if (Val.Len() > MaxDimensionValueLength)
		{
			Val.LeftInline(MaxDimensionValueLength);
		}
		Result.Add(Key, MoveTemp(Val));
	}
	return Result;
}
