// SPDX-License-Identifier: GPL-3.0-only OR LicenseRef-Tessera-Commercial

/// @file telemetry_stream.cpp
/// @brief Event stream pattern using SharedSequence, AsyncWriter, ReadOnlyDatabase, and UnionAll.

#include "tessera/tessera.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <variant>

struct SensorReading
{
    int64_t seq{};
    std::string sensor;
    double value{};
};

struct SystemAlert
{
    int64_t seq{};
    std::string message;
};

TESSERA_TABLE(SensorReading, "sensor_readings",
              TESSERA_FIELD(&SensorReading::seq, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&SensorReading::sensor, tessera::NOT_NULL),
              TESSERA_FIELD(&SensorReading::value, tessera::NOT_NULL))
TESSERA_SHARED_SEQUENCE("stream_seq", &SensorReading::seq)

TESSERA_TABLE(SystemAlert, "system_alerts",
              TESSERA_FIELD(&SystemAlert::seq, tessera::PRIMARY_KEY),
              TESSERA_FIELD(&SystemAlert::message, tessera::NOT_NULL))
TESSERA_SHARED_SEQUENCE("stream_seq", &SystemAlert::seq)

int main()
{
    const auto dbPath = std::filesystem::temp_directory_path() / "tessera_telemetry_example.db";
    auto cleanup = [&]
    {
        std::error_code ec;
        for (const auto &suffix : {"", "-wal", "-shm"})
        {
            std::filesystem::remove(dbPath.string() + suffix, ec);
        }
    };
    cleanup();

    {
        tessera::SqliteOptions opts;
        opts.journalMode = tessera::SqliteJournalMode::Wal;
        opts.asyncBatchSize = 64;
        tessera::Database writer(dbPath.string(), opts);
        writer.Initialize<SensorReading>();
        writer.Initialize<SystemAlert>();

        // Fire-and-forget async ingestion across tables sharing one monotonic sequence
        writer.Table<SensorReading>().InsertAsync(SensorReading{0, "temp-01", 23.4});
        writer.Table<SystemAlert>().InsertAsync(SystemAlert{0, "calibration ok"});
        writer.Table<SensorReading>().InsertAsync(SensorReading{0, "temp-01", 24.1});
        writer.FlushAsync();

        // Concurrent read-only snapshot reader (writes fail to compile AND fail at SQLite level)
        tessera::ReadOnlyDatabase reader(dbPath.string());
        using StreamEvent = std::variant<SensorReading, SystemAlert>;

        reader.MakeReadTransaction([&]
        {
            const auto events = reader.UnionAll(
                                          reader.Table<SensorReading>().Select(
                                              &SensorReading::seq, &SensorReading::sensor, &SensorReading::value),
                                          reader.Table<SystemAlert>().Select(
                                              &SystemAlert::seq, &SystemAlert::message))
                                    .OrderBy<0>()
                                    .As<StreamEvent>();

            for (const auto &ev : events)
            {
                std::visit(
                    [](const auto &item)
                    {
                        using T = std::decay_t<decltype(item)>;
                        if constexpr (std::is_same_v<T, SensorReading>)
                        {
                            std::cout << "#" << item.seq << " [READING] " << item.sensor << "=" << item.value << "\n";
                        }
                        else
                        {
                            std::cout << "#" << item.seq << " [ALERT]   " << item.message << "\n";
                        }
                    },
                    ev);
            }
        });
    }

    cleanup();
    return 0;
}
