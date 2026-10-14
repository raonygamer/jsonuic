#include "jsonuic/Compiler.hpp"
#include "jsonuic/ImportPaths.hpp"
#include "jsonuic/PackFiles.hpp"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
namespace fs = std::filesystem;
using namespace jsonuic;
std::string read(const fs::path& p) {
    return PackFiles::read(p);
}
void write(const fs::path& p, const Json& j, int indent) {
    if (!p.parent_path().empty())
        fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary);
    if (!(f << j.dump(indent) << '\n'))
        throw std::runtime_error("Cannot write " + p.string());
}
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
        std::cerr << "[jsonuic profiler] Wall-clock stages (imports included; no compiler cache)\n";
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
int main(int argc, char** argv) {
    Profiler profiler;
    try {
        if (argc == 2 && std::string(argv[1]) == "--version") {
            std::cout << "jsonuic " << CompilerVersion << " (language " << LanguageVersion << ")\n";
            return 0;
        }
        if (argc < 2) {
            std::cerr << "jsonuic INPUT.jsonui [-o OUTPUT.json] [--layout FILE] [--metadata FILE] "
                         "[--shared DIRECTORY] [--plan] [--compact] [--verbose] [--profiler] [--threads N]\n";
            return 2;
        }
        fs::path input = fs::weakly_canonical(argv[1]), output, layout, metadata, shared;
        bool plan = false, verbose = false;
        int indent = 4;
        unsigned workers = 0;
        bool threadsSpecified = false;
        for (int i = 2; i < argc; ++i) {
            std::string flag = argv[i];
            if (flag == "--profiler") {
                profiler.enabled = true;
                continue;
            }
            if (flag == "--verbose") {
                verbose = true;
                continue;
            }
            if (flag == "--compact") {
                indent = -1;
                continue;
            }
            if (flag == "--plan") {
                plan = true;
                continue;
            }
            if (++i == argc)
                throw std::runtime_error("Missing value for " + flag);
            if (flag == "-o")
                output = argv[i];
            else if (flag == "--layout")
                layout = argv[i];
            else if (flag == "--metadata")
                metadata = argv[i];
            else if (flag == "--threads") {
                const std::string value = argv[i];
                if (value.empty() || value.find_first_not_of("0123456789") != std::string::npos ||
                    value.size() > 3 || std::stoul(value) > 256)
                    throw std::runtime_error("--threads must be between 0 and 256 (0 = automatic)");
                workers = static_cast<unsigned>(std::stoul(value));
                threadsSpecified = true;
            } else if (flag == "--shared")
                shared = fs::weakly_canonical(argv[i]);
            else
                throw std::runtime_error("Unknown option " + flag);
        }
        std::set<std::string> importConfigurations;
        const auto config = workspaceJobs(input, [](const fs::path& path) { return read(path); });
        if (!config.configuration.empty())
            importConfigurations.insert(config.configuration.string());
        if (!threadsSpecified)
            workers = config.jobs;
        auto resolvePath = [&](const std::string& importer, const std::string& specifier) {
            fs::path p;
            if (specifier.starts_with("@shared/")) {
                if (shared.empty())
                    throw std::runtime_error("@shared paths require --shared DIRECTORY");
                p = fs::weakly_canonical(shared / specifier.substr(8));
                auto relative = p.lexically_relative(shared);
                if (relative.empty() || *relative.begin() == "..")
                    throw std::runtime_error("Path escapes shared directory");
            } else if (specifier.starts_with('@')) {
                const auto resolved = scopedImportPath(fs::path(importer), specifier,
                                                       [](const fs::path& path) { return read(path); });
                importConfigurations.insert(resolved.configuration.string());
                p = resolved.path;
            } else
                p = fs::weakly_canonical(fs::path(importer).parent_path() / specifier);
            return p;
        };
        Options options;
        options.workerCount = workers;
        if (profiler.enabled)
            options.onProfile = [&](const char* name, bool entering) { profiler.detail(name, entering); };
        using Clock = std::chrono::steady_clock;
        const auto started = Clock::now();
        auto stageStarted = started;
        Json stages = Json::array();
        const auto finishStage = [&] {
            if (!stages.empty())
                stages.back()["milliseconds"] =
                    std::chrono::duration<double, std::milli>(Clock::now() - stageStarted).count();
        };
        options.onStage = [&](const std::string& stage) {
            profiler.stage(stage);
            finishStage();
            stageStarted = Clock::now();
            stages.push_back({{"name", stage}, {"milliseconds", 0.0}});
        };
        options.resolveImport = [&](const std::string& importer, const std::string& specifier) {
            const auto path = resolvePath(importer, specifier);
            return Source{path.string(), read(path)};
        };
        profiler.stage("Read input");
        const auto source = read(input);
        auto result = Compiler(options).compileText(input.string(), source);
        finishStage();
        const auto elapsed = std::chrono::duration<double, std::milli>(Clock::now() - started).count();
        profiler.stage("Collect diagnostics");
        verbose = verbose || result.verbose;
        if (verbose)
            for (const auto& stage : stages)
                std::cerr << "[jsonuic] " << input.filename().string() << ": "
                          << stage["name"].get<std::string>() << '\n';
        for (const auto& configuration : importConfigurations)
            result.dependencies.push_back(configuration);
        for (auto& d : result.diagnostics)
            std::cerr << d.source.file << ':' << d.source.begin << ':' << d.source.end << ": " << d.message
                      << '\n';
        for (const auto& hint : result.hints)
            std::cerr << hint.source.file << ':' << hint.source.begin << ':' << hint.source.end
                      << ": hint: " << hint.message << '\n';
        if (!result.ok())
            return 1;
        profiler.stage("Collect statistics");
        auto statistics = result.statistics();
        statistics["jobs"] = options.workerCount;
        profiler.stage("Serialize document");
        const auto document = result.document.dump(indent);
        statistics["output_bytes"] = document.size() + 1;
        statistics["compile_ms"] = elapsed;
        const auto report = [&] {
            const auto prefix = "[jsonuic] " + input.filename().string() + ": ";
            if (!verbose) {
                std::cerr << prefix << statistics["bindings"] << " declared bindings, "
                          << statistics["output_bytes"] << " bytes, " << std::fixed << std::setprecision(2)
                          << elapsed << " ms\n";
                return;
            }
            std::cerr << prefix << statistics["bindings"] << " declared bindings ("
                      << statistics["binding_types"].value("view", size_t{0}) << " view)\n"
                      << prefix << statistics["controls"] << " control bodies, " << statistics["definitions"]
                      << " definitions, " << statistics["template_specializations"]
                      << " template specializations\n"
                      << prefix << statistics["output_bytes"] << " bytes, " << std::fixed
                      << std::setprecision(2) << elapsed << " ms\n";
            const auto trees = result.optimizationStatistics.value("control_trees", Json::object());
            if (!trees.empty())
                std::cerr << prefix << trees["shared_bases"] << " shared trees, "
                          << trees["factored_instances"] << " factored instances, "
                          << trees["inlined_specializations"] << " inlined specializations\n"
                          << prefix << "Trees: " << trees["saved_bytes"] << " bytes saved (compact)\n";
            const auto payloads = result.optimizationStatistics.value("payload_transport", Json::object());
            if (!payloads.empty())
                std::cerr << prefix << "Payloads: " << payloads["relayed_slots"] << " slots, "
                          << payloads["moved_decoders"] << " moved decoders, " << payloads["removed_bindings"]
                          << " fewer bindings\n";
            const auto decoders = result.optimizationStatistics.value("decoders", Json::object());
            if (!decoders.empty())
                std::cerr << prefix << "Decoders: " << decoders["shared_expressions"]
                          << " shared expressions, " << decoders["saved_bytes"] << " bytes saved\n";
            const auto relays = result.optimizationStatistics.value("relays", Json::object());
            if (!relays.empty())
                std::cerr << prefix << "Relays: " << relays["removed_bindings"] << " fewer bindings\n";
            const auto placement = result.optimizationStatistics.value("placement", Json::object());
            if (!placement.empty())
                std::cerr << prefix << "Placement: " << placement["moved_decoders"] << " moved decoders, "
                          << placement["fused_decoders"] << " direct decodes\n";
            const auto names = result.optimizationStatistics.value("names", Json::object());
            if (!names.empty())
                std::cerr << prefix << "Names: " << names["renamed"] << " compacted, " << names["saved_bytes"]
                          << " bytes saved\n";
            const auto expressions = result.optimizationStatistics.value("expressions", Json::object());
            if (!expressions.empty())
                std::cerr << prefix << "Expressions: " << expressions["simplified"] << " simplified, "
                          << expressions["saved_bytes"] << " bytes saved\n";
        };
        // Build hosts own output placement. Preserve serialized JSON (including 1.0)
        // so a JavaScript host cannot accidentally change native expression types.
        if (plan) {
            profiler.stage("Prepare plan");
            if (!output.empty() || !layout.empty() || !metadata.empty())
                throw std::runtime_error("--plan cannot be combined with output options");
            Json bundle = {{"language_version", result.languageVersion},
                           {"compiler_version", CompilerVersion},
                           {"verbose", verbose},
                           {"document", document},
                           {"statistics", statistics},
                           {"stages", stages},
                           {"dependencies", result.dependencies},
                           {"artifacts", Json::array()}};
            if (profiler.enabled)
                bundle["profile"] = profiler.detailReport();
            for (const auto& artifact : result.artifacts)
                bundle["artifacts"].push_back({{"path", artifact.path},
                                               {"source", artifact.source.file},
                                               {"content", artifact.content.dump(indent)}});
            profiler.stage("Serialize plan");
            const auto serializedPlan = bundle.dump();
            profiler.stage("Write stdout");
            std::cout << serializedPlan << '\n';
            std::cout.flush();
            profiler.stage("Report statistics");
            report();
            return 0;
        }
        // Resolve and validate every destination before writing any output.
        profiler.stage("Prepare outputs");
        std::vector<std::pair<fs::path, Json>> outputs;
        if (!output.empty())
            outputs.emplace_back(output, result.document);
        if (!layout.empty())
            outputs.emplace_back(layout, result.layout);
        if (!metadata.empty())
            outputs.emplace_back(metadata, result.metadata());
        for (const auto& artifact : result.artifacts)
            outputs.emplace_back(resolvePath(artifact.source.file, artifact.path), artifact.content);
        profiler.stage("Validate destinations");
        std::set<fs::path> destinations;
        for (const auto& [path, content] : outputs) {
            const auto canonical = fs::weakly_canonical(path);
            if (PackFiles::archived(canonical))
                throw std::runtime_error("Output must not overwrite archive entry: " + canonical.string());
            if (!destinations.insert(canonical).second)
                throw std::runtime_error("Output destinations collide: " + canonical.string());
            for (const auto& dependency : result.dependencies)
                if (canonical == fs::weakly_canonical(dependency) ||
                    canonical == PackFiles::backingFile(dependency))
                    throw std::runtime_error("Output must not overwrite source: " + canonical.string());
        }
        profiler.stage("Serialize and write output files");
        for (const auto& [path, content] : outputs)
            write(path, content, indent);
        if (output.empty()) {
            profiler.stage("Write stdout");
            std::cout << document << '\n';
            std::cout.flush();
        }
        profiler.stage("Report statistics");
        report();
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
