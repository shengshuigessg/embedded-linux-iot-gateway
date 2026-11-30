#include "sensor/IioSampler.h"

#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <optional>
#include <string_view>
#include <sys/stat.h>
#include <system_error>
#include <unistd.h>
#include <utility>

#include "protocol/Record.h"
#include "utils/Logger.h"
#include "utils/Time.h"
#include "utils/UniqueFd.h"

namespace {
namespace fs = std::filesystem;

std::optional<std::string> readAttribute(const fs::path& path, std::string& error)
{
    const UniqueFd fd(::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK));
    if (!fd.valid()) {
        const int code = errno;
        error = path.string() + ": " + std::strerror(code);
        return std::nullopt;
    }
    struct stat info{};
    if (::fstat(fd.get(), &info) < 0 || !S_ISREG(info.st_mode)) {
        error = path.string() + ": expected a readable attribute";
        return std::nullopt;
    }
    char buffer[129];
    std::size_t size = 0;
    while (size < sizeof(buffer)) {
        const auto count = ::read(fd.get(), buffer + size, sizeof(buffer) - size);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) {
            const int code = errno;
            error = path.string() + ": " + std::strerror(code);
            return std::nullopt;
        }
        if (count == 0) break;
        size += static_cast<std::size_t>(count);
    }
    if (size == sizeof(buffer)) {
        error = path.string() + ": attribute exceeds 128 bytes";
        return std::nullopt;
    }
    const std::string_view content(buffer, size);
    const auto first = content.find_first_not_of(" \r\n\t");
    if (first == std::string_view::npos) {
        error = path.string() + ": empty attribute";
        return std::nullopt;
    }
    return std::string(content.substr(first, content.find_last_not_of(" \r\n\t") - first + 1));
}

std::optional<fs::path> findDevice(const IioConfig& config, std::string& error)
{
    std::optional<fs::path> match;
    std::error_code ec;
    constexpr std::string_view prefix = "iio:device";
    for (fs::directory_iterator item(config.root, ec), end; !ec && item != end; item.increment(ec)) {
        const auto name = item->path().filename().string();
        if (name.compare(0, prefix.size(), prefix) != 0 || name.size() == prefix.size()
            || name.find_first_not_of("0123456789", prefix.size()) != std::string::npos) continue;
        std::string attributeError;
        const auto deviceName = readAttribute(item->path() / "name", attributeError);
        if (!deviceName || *deviceName != config.deviceName) continue;
        if (match) {
            error = "multiple IIO devices named " + config.deviceName;
            return std::nullopt;
        }
        match = item->path();
    }
    if (ec) {
        error = "cannot enumerate IIO root " + config.root + ": " + ec.message();
        return std::nullopt;
    }
    if (!match) error = "IIO device not found: " + config.deviceName;
    return match;
}

std::optional<double> number(const fs::path& path, std::string& error)
{
    const auto text = readAttribute(path, error);
    if (!text) return std::nullopt;
    const auto end = text->data() + text->size();
    double value = 0;
    const auto parsed = std::from_chars(text->data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(value)) {
        error = path.string() + ": invalid numeric value";
        return std::nullopt;
    }
    return value;
}

bool attributeExists(const fs::path& path, bool& present, std::string& error)
{
    std::error_code ec;
    present = fs::exists(path, ec);
    if (!ec) return true;
    error = path.string() + ": " + ec.message();
    return false;
}

std::optional<double> readTemperature(const fs::path& device, std::string& error)
{
    const auto processed = device / "in_temp_input";
    bool present = false;
    if (!attributeExists(processed, present, error)) return std::nullopt;
    double milliCelsius = 0;
    if (present) {
        const auto value = number(processed, error);
        if (!value) return std::nullopt;
        milliCelsius = *value;
    } else {
        const auto raw = number(device / "in_temp_raw", error);
        if (!raw) return std::nullopt;
        const auto scale = number(device / "in_temp_scale", error);
        if (!scale) return std::nullopt;
        if (*scale == 0) {
            error = "IIO temperature scale must be nonzero";
            return std::nullopt;
        }
        const auto offsetFile = device / "in_temp_offset";
        if (!attributeExists(offsetFile, present, error)) return std::nullopt;
        double offset = 0;
        if (present) {
            const auto value = number(offsetFile, error);
            if (!value) return std::nullopt;
            offset = *value;
        }
        milliCelsius = (*raw + offset) * *scale;
    }
    const double celsius = milliCelsius / 1000;
    if (!validTemperature(celsius)) {
        error = "IIO temperature is outside gateway range [-40, 125] Celsius";
        return std::nullopt;
    }
    return celsius;
}
} // namespace

IioSampler::~IioSampler() { stop(); }

bool IioSampler::start(IioConfig config, RecordSink sink, std::string& error)
{
    if (!config.enabled) return true;
    status_.state.store(IioState::Waiting);
    try {
        worker_ = std::thread(&IioSampler::run, this, std::move(config), std::move(sink));
    } catch (const std::system_error& ex) {
        error = ex.what();
        return false;
    }
    return true;
}

void IioSampler::stop()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) worker_.join();
}

void IioSampler::run(IioConfig config, RecordSink sink)
{
    long long sequence = 0;
    while (true) {
        std::string error;
        const auto device = findDevice(config, error);
        const auto sample = device ? readTemperature(*device, error) : std::nullopt;
        if (sample) {
            if (!sink({1, config.sourceId, ++sequence, *sample})) return;
            status_.lastReadAtMs.store(steadyMillis());
            if (status_.state.exchange(IioState::Ready) != IioState::Ready) {
                Logger::info("IIO temperature input ready: " + config.deviceName);
            }
        } else {
            ++status_.readErrors;
            if (status_.state.exchange(IioState::Error) != IioState::Error) {
                Logger::warn("IIO temperature read failed: " + error);
            }
        }

        std::unique_lock<std::mutex> lock(mutex_);
        if (wake_.wait_for(lock, std::chrono::milliseconds(config.intervalMs), [this] { return stopping_; })) return;
    }
}
