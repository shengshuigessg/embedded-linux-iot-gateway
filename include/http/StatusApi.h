#pragma once

#include "app/SerialInputLoop.h"
#include "database/StorageWriter.h"
#include "http/HttpServer.h"
#include "sensor/IioSampler.h"

HttpResponse statusResponse(std::string_view path, const StorageWriter::Summary& storage,
                            SerialState serial, const IioStatus& iio, int staleAfterMs);
