# NDVisibility Custom Metrics SDK for Unreal Engine 5

Official open-source Unreal Engine 5 plugin (`NDVisibilityMetrics`) for sending custom gameplay, demo funnel, and performance metrics to **[NDVisibility](https://www.ndvisibility.com)** from both **C++** and **Blueprints**.

- **GameInstanceSubsystem architecture** — persists across level loads and is accessible from any Blueprint or C++ class with zero boilerplate.
- **Zero third-party dependencies** — uses Unreal's built-in `HTTP`, `Json`, and `JsonUtilities` modules.
- **Automatic batching & idempotent retries** — batches up to 100 points per request, attaches UTC ISO 8601 timestamps and GUID `id`s, respects `Retry-After` on HTTP `429`, and backs off exponentially on `5xx`/network errors.

---

## Installation

### Option 1: Git Clone / Submodule (Recommended)
Clone this repository directly into your project's `Plugins/` folder:

```bash
git clone https://github.com/ndvisibility/ndvisibility-unreal.git Plugins/NDVisibilityMetrics
```

Or add it as a Git submodule:

```bash
git submodule add https://github.com/ndvisibility/ndvisibility-unreal.git Plugins/NDVisibilityMetrics
```

### Option 2: Direct ZIP
1. Download the latest release zip from [GitHub Releases](https://github.com/ndvisibility/ndvisibility-unreal/releases) or [www.ndvisibility.com/developers/custom-metrics](https://www.ndvisibility.com/developers/custom-metrics).
2. Extract into `<YourProject>/Plugins/NDVisibilityMetrics/` so `NDVisibilityMetrics.uplugin` is at `Plugins/NDVisibilityMetrics/NDVisibilityMetrics.uplugin`.
3. Regenerate Visual Studio / Xcode project files, build your project, and enable **NDVisibility Custom Metrics** under **Edit → Plugins → Analytics**.

If you call the subsystem from your own C++ module, add `"NDVisibilityMetrics"` to `PublicDependencyModuleNames` in your project's `.Build.cs` file.

---

## Quickstart

Create an API key in [NDVisibility Account Settings → Developer API](https://www.ndvisibility.com/user/account?tab=developer) (or your Organization settings).

> **Security notice:** Anything shipped inside a game client can be extracted by players. When tracking from an Unreal client, create a **write-only API key scoped to a single game**. For sensitive business metrics (such as revenue), send them from your dedicated server or backend instead.

### C++ Example

```cpp
#include "NDVisibilityMetricsSubsystem.h"
#include "Engine/GameInstance.h"

void UMyGameInstance::Init()
{
	Super::Init();

	if (auto* Metrics = GetSubsystem<UNDVisibilityMetricsSubsystem>())
	{
		TMap<FString, FString> Defaults;
		Defaults.Add(TEXT("platform"), FPlatformProperties::IniPlatformName());
		Defaults.Add(TEXT("build"), TEXT("0.1.0"));

		Metrics->Configure(
			TEXT("00000000-0000-0000-0000-000000000000"), // Your NDVisibility Game ID
			TEXT("ndv_live_your_write_only_key"),         // Write-only key scoped to this game
			Defaults
		);

		Metrics->IncrementMetric(TEXT("demo_started"));
	}
}

void AMyGameMode::OnLevelCompleted(int32 LevelNumber, double ElapsedMs)
{
	if (auto* Metrics = GetGameInstance()->GetSubsystem<UNDVisibilityMetricsSubsystem>())
	{
		TMap<FString, FString> Dims;
		Dims.Add(TEXT("level"), FString::FromInt(LevelNumber));

		Metrics->IncrementMetric(TEXT("level_completed"), 1.0, Dims);
		Metrics->TrackTimingMs(TEXT("level_duration_ms"), ElapsedMs, Dims);
	}
}
```

### Blueprint Example
1. In your `GameInstance` **Event Init**, drag off **Get NDVisibility Metrics Subsystem** → call **Configure** with your Game ID and write-only API key.
2. Anywhere in your Blueprints (HUD, Level Blueprint, PlayerController), call **Get NDVisibility Metrics Subsystem** → **Increment Metric**, **Track Metric**, **Track Timing Ms**, or **Flush**.

---

## API Reference (`UNDVisibilityMetricsSubsystem`)

| Function | Description |
| --- | --- |
| `Configure(GameId, ApiKey, DefaultDimensions, BaseUrl)` | Configures credentials and optional default dimensions merged into every point. |
| `TrackMetric(MetricName, Value, Unit, Dimensions, EventId)` | Queues a custom numeric metric point. Returns `true` if valid and queued. |
| `IncrementMetric(MetricName, Amount = 1.0, Dimensions, EventId)` | Shorthand for `ENDVisibilityMetricUnit::Count`. |
| `TrackTimingMs(MetricName, Milliseconds, Dimensions, EventId)` | Shorthand for `ENDVisibilityMetricUnit::Milliseconds`. |
| `TrackTimingSeconds(MetricName, Seconds, Dimensions, EventId)` | Shorthand for `ENDVisibilityMetricUnit::Seconds`. |
| `Flush()` | Immediately sends up to 100 queued points asynchronously. |
| `SetEnabled(bool)` / `SetDebugLogging(bool)` | Toggles collection (player opt-out) or verbose `LogNDVisibilityMetrics` output. |

### Valid Units (`ENDVisibilityMetricUnit`)
`None`, `Count`, `Percent`, `Seconds`, `Milliseconds`, `Bytes`, `Usd`, `Eur`, `Gbp`

### Delegates
- `OnFlushSucceeded(int32 Accepted, int32 Duplicates, int32 Rejected)`
- `OnFlushFailed(int32 StatusCode, const FString& ErrorMessage)`

---

## Links
- [Custom Metrics API Documentation](https://www.ndvisibility.com/developers/custom-metrics)
- [NDVisibility Platform](https://www.ndvisibility.com)
- [Godot 4 SDK](https://github.com/ndvisibility/ndvisibility-godot) · [Unity SDK](https://github.com/ndvisibility/ndvisibility-unity)

## License
MIT License — see [LICENSE](LICENSE).
