#pragma once
#include "jsonuic/Compiler.hpp"
#include <chrono>
#include <iomanip>
#include <iostream>
#include <map>
using jsonuic::Json;
// CLI-only wall-clock profiling. Stage boundaries partition the whole invocation;
// imported source reads remain part of the parse/allocate stage.
class Profiler {
    using Clock = std::chrono::steady_clock;
    const Clock::time_point started = Clock::now();
    Clock::time_point stageStarted = started;
    std::string current = "Setup";
    std::vector<std::pair<std::string, double>> stages;
    struct Frame {
        std::string stage, path;
        Clock::time_point started;
        double children = 0;
    };
    struct Detail {
        std::string stage, path;
        size_t calls = 0;
        double total = 0, self = 0, maximum = 0;
    };
    std::vector<Frame> stack;
    std::vector<Detail> details;
    std::map<std::pair<std::string, std::string>, size_t> detailIndex;

public:
    bool enabled = false;
    void stage(const std::string& name) {
        if (!enabled)
            return;
        const auto now = Clock::now();
        stages.emplace_back(current, std::chrono::duration<double, std::milli>(now - stageStarted).count());
        stageStarted = now;
        current = name;
    }
    void detail(const char* name, bool entering) {
        const auto now = Clock::now();
        if (entering) {
            stack.push_back({current, stack.empty() ? name : stack.back().path + " / " + name, now});
            return;
        }
        const auto frame = std::move(stack.back());
        stack.pop_back();
        const auto elapsed = std::chrono::duration<double, std::milli>(now - frame.started).count();
        const auto key = std::make_pair(frame.stage, frame.path);
        if (!detailIndex.contains(key)) {
            detailIndex[key] = details.size();
            details.push_back({frame.stage, frame.path});
        }
        auto& item = details[detailIndex.at(key)];
        ++item.calls;
        item.total += elapsed;
        item.self += std::max(0.0, elapsed - frame.children);
        item.maximum = std::max(item.maximum, elapsed);
        if (!stack.empty())
            stack.back().children += elapsed;
    }
    Json detailReport() const {
        auto result = Json::array();
        for (const auto& item : details)
            result.push_back({{"stage", item.stage},
                              {"path", item.path},
                              {"calls", item.calls},
                              {"total_ms", item.total},
                              {"self_ms", item.self},
                              {"max_ms", item.maximum}});
        return result;
    }
    ~Profiler() {
        if (!enabled)
            return;
        const auto finished = Clock::now();
        stages.emplace_back(current,
                            std::chrono::duration<double, std::milli>(finished - stageStarted).count());
        const auto total = std::chrono::duration<double, std::milli>(finished - started).count();
        std::cerr << "[jsonuic profiler] Wall-clock stages (imports included)\n";
        for (const auto& [name, milliseconds] : stages)
            std::cerr << "[jsonuic profiler] " << name << ": " << std::fixed << std::setprecision(3)
                      << milliseconds << " ms (" << std::setprecision(1)
                      << (total > 0 ? milliseconds * 100 / total : 0) << "%)\n";
        for (const auto& item : details)
            std::cerr << "[jsonuic profiler detail] " << item.stage << " / " << item.path << ": "
                      << std::fixed << std::setprecision(3) << item.total << " ms total, " << item.self
                      << " ms self, " << item.calls << " calls, " << item.maximum << " ms max\n";
        std::cerr << "[jsonuic profiler] Total: " << std::fixed << std::setprecision(3) << total << " ms\n";
    }
};
