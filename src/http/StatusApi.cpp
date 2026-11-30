#include "http/StatusApi.h"

#include <algorithm>
#include <nlohmann/json.hpp>

#include "utils/Time.h"

namespace {
const char* serialName(SerialState state)
{
    switch (state) {
    case SerialState::Disabled: return "disabled";
    case SerialState::Waiting: return "waiting";
    case SerialState::Connected: return "connected";
    }
    return "unknown";
}

const char* iioName(IioState state)
{
    switch (state) {
    case IioState::Disabled: return "disabled";
    case IioState::Waiting: return "waiting";
    case IioState::Ready: return "ready";
    case IioState::Error: return "error";
    }
    return "unknown";
}
}

HttpResponse statusResponse(std::string_view path, const StorageWriter::Summary& storage,
                            SerialState serial, const IioStatus& iio, int staleAfterMs)
{
    using nlohmann::json;
    const auto age = storage.latest
        ? std::max<std::int64_t>(0, unixMillis() - std::max<std::int64_t>(0, storage.latest->receivedAtMs))
        : 0;
    const bool ready = storage.error.empty();
    const bool stale = storage.latest && age >= staleAfterMs;
    if (path == "/health") {
        const auto sensor = iio.state.load();
        const auto iioReadAt = iio.lastReadAtMs.load();
        const auto iioAge = std::max<std::int64_t>(0, steadyMillis() - iioReadAt);
        const bool anyInput = serial != SerialState::Disabled || sensor != IioState::Disabled;
        const bool serialReady = serial != SerialState::Waiting;
        const bool iioReady = sensor == IioState::Disabled ||
                              (sensor == IioState::Ready && iioAge < staleAfterMs);
        const bool healthy = ready && serialReady && iioReady && (!anyInput || (storage.latest && !stale));
        return {healthy ? 200 : 503, json{
            {"status", healthy ? "ok" : "degraded"}, {"serial", serialName(serial)},
            {"iio", iioName(sensor)}, {"iio_read_errors", iio.readErrors.load()},
            {"iio_sample_age_ms", iioReadAt ? json(iioAge) : json(nullptr)},
            {"storage_healthy", ready}, {"queue_depth", storage.depth}, {"queue_capacity", storage.capacity},
            {"accepted", storage.accepted}, {"committed", storage.committed},
            {"rejected", storage.rejected}, {"failed", storage.failed}, {"abandoned", storage.abandoned},
            {"sample_age_ms", storage.latest ? json(age) : json(nullptr)},
            {"sample_stale", storage.latest ? json(stale) : json(nullptr)}
        }.dump()};
    }
    if (path != "/samples/latest") return {404, R"({"error":"not_found"})"};
    if (!ready) return {503, R"({"error":"storage_unavailable"})"};
    if (!storage.latest) return {404, R"({"error":"no_samples"})"};
    const auto& sample = *storage.latest;
    return {200, json{
        {"source_id", sample.record.sourceId}, {"seq", sample.record.seq},
        {"temperature_c", sample.record.temperatureC}, {"received_at_ms", sample.receivedAtMs},
        {"age_ms", age}, {"stale", stale}
    }.dump()};
}
