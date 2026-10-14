#include "ObjectCli.hpp"
#include "CliProfiler.hpp"
#include "jsonuic/ImportPaths.hpp"
#include "jsonuic/ObjectFile.hpp"
#include "jsonuic/PackFiles.hpp"
#include <filesystem>
#include <fstream>
#include <optional>
#include <set>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace fs = std::filesystem;
using namespace jsonuic;
namespace {
std::string read(const fs::path& path) {
    return PackFiles::read(path);
}
} // namespace
// Object modes keep all inputs and destinations validated before publishing files.
// Each source remains one JSON document (and namespace) in a multi-object link.
int objectCommand(int argc, char** argv, Profiler& profiler) {
    std::string mode = argv[1];
    if (mode == "-c")
        mode = "--compile";
    if (mode == "-l")
        mode = "--link";
    std::vector<fs::path> inputs, references;
    fs::path output, outDirectory, shared, metadata, layout;
    unsigned jobs = 0;
    bool specifiedJobs = false, plan = false, verbose = false;
    int indent = 4;
    for (int i = 2; i < argc; ++i) {
        const std::string flag = argv[i];
        if (flag == "--profiler") {
            profiler.enabled = true;
            continue;
        }
        if (flag == "--compact") {
            indent = -1;
            continue;
        }
        if (flag == "--verbose") {
            verbose = true;
            continue;
        }
        if (flag == "--plan") {
            plan = true;
            continue;
        }
        if (!flag.starts_with('-')) {
            inputs.push_back(fs::weakly_canonical(flag));
            continue;
        }
        if (++i == argc)
            throw std::runtime_error("Missing value for " + flag);
        if (flag == "-o")
            output = argv[i];
        else if (flag == "--out-dir")
            outDirectory = argv[i];
        else if (flag == "--shared")
            shared = fs::weakly_canonical(argv[i]);
        else if (flag == "--reference")
            references.push_back(fs::weakly_canonical(argv[i]));
        else if (flag == "--metadata")
            metadata = argv[i];
        else if (flag == "--layout")
            layout = argv[i];
        else if (flag == "--threads") {
            const std::string value = argv[i];
            if (value.empty() || value.size() > 3 ||
                value.find_first_not_of("0123456789") != std::string::npos || std::stoul(value) > 256)
                throw std::runtime_error("--threads must be between 0 and 256 (0 = automatic)");
            jobs = static_cast<unsigned>(std::stoul(value));
            specifiedJobs = true;
        } else
            throw std::runtime_error("Unknown option " + flag);
    }
    if (inputs.empty())
        throw std::runtime_error(mode + " requires at least one input");
    if ((!output.empty() && !outDirectory.empty()) ||
        (inputs.size() > 1 && (!metadata.empty() || !layout.empty())))
        throw std::runtime_error(
            "Use --out-dir for multiple inputs; --metadata and --layout require one input");
    if (inputs.size() > 1 && !output.empty() && mode != "--interface")
        throw std::runtime_error("-o requires one input; use --out-dir for multiple inputs");
    if (plan && (mode != "--link" || !output.empty() || !outDirectory.empty() || !metadata.empty() ||
                 !layout.empty()))
        throw std::runtime_error("--plan is only supported by --link without output options");
    if (mode != "--link" && (!references.empty() || !metadata.empty() || !layout.empty()))
        throw std::runtime_error("--reference, --metadata and --layout require --link");
    std::set<fs::path> protectedPaths;
    auto protect = [&](const fs::path& path) {
        protectedPaths.insert(fs::weakly_canonical(path));
        protectedPaths.insert(PackFiles::backingFile(path));
    };
    for (const auto& input : inputs)
        protect(input);
    for (const auto& reference : references)
        protect(reference);
    std::set<std::string> configurations;
    auto resolve = [&](const std::string& importer, const std::string& specifier) {
        fs::path path;
        if (specifier.starts_with("@shared/")) {
            if (shared.empty())
                throw std::runtime_error("@shared paths require --shared DIRECTORY");
            path = fs::weakly_canonical(shared / specifier.substr(8));
            const auto relative = path.lexically_relative(shared);
            if (relative.empty() || *relative.begin() == "..")
                throw std::runtime_error("Path escapes shared directory");
        } else if (specifier.starts_with('@')) {
            auto resolved = scopedImportPath(importer, specifier, [](const fs::path& p) { return read(p); });
            configurations.insert(resolved.configuration.string());
            protect(resolved.configuration);
            path = resolved.path;
        } else
            path = fs::weakly_canonical(fs::path(importer).parent_path() / specifier);
        return path;
    };
    Options options;
    options.onStage = [&](const std::string& stage) { profiler.stage(stage); };
    if (profiler.enabled)
        options.onProfile = [&](const char* name, bool entering) { profiler.detail(name, entering); };
    options.resolveImport = [&](const std::string& importer, const std::string& specifier) {
        const auto path = resolve(importer, specifier);
        protect(path);
        return Source{path.string(), read(path)};
    };
    auto configure = [&](const fs::path& input) {
        configurations.clear();
        const auto config = workspaceJobs(input, [](const fs::path& p) { return read(p); });
        options.workerCount = specifiedJobs ? jobs : config.jobs;
        if (!config.configuration.empty()) {
            configurations.insert(config.configuration.string());
            protect(config.configuration);
        }
    };
    auto destination = [&](const fs::path& input, const char* extension) {
        if (!output.empty())
            return output;
        auto path = outDirectory.empty() ? input : outDirectory / input.filename();
        path.replace_extension(extension);
        return path;
    };
    std::vector<std::pair<fs::path, std::string>> pending;
    auto jsonOutput = [&](const fs::path& path, const Json& value) {
        pending.emplace_back(path, value.dump(indent) + "\n");
    };
    auto diagnostics = [](const Result& result) {
        for (const auto& diagnostic : result.diagnostics)
            std::cerr << diagnostic.source.file << ':' << diagnostic.source.begin << ':'
                      << diagnostic.source.end << ": " << diagnostic.message << '\n';
        for (const auto& hint : result.hints)
            std::cerr << hint.source.file << ':' << hint.source.begin << ": hint: " << hint.message << '\n';
        return result.ok();
    };
    if (mode == "--compile") {
        for (const auto& input : inputs) {
            configure(input);
            const auto path = destination(input, ".jxo");
            std::optional<ObjectFile> previous;
            profiler.stage("Read source and cached object");
            const auto source = read(input);
            std::string previousBytes;
            if (fs::exists(path)) {
                try {
                    previousBytes = read(path);
                    auto manifest = ObjectFile::decode(previousBytes, false, false);
                    const auto& sources = manifest.data.at("sources");
                    bool unchanged = manifest.data.at("entry") == input.string() &&
                                     sources.contains(input.string()) && sources.at(input.string()) == source;
                    for (const auto& edge : manifest.data.at("import_edges")) {
                        if (!unchanged)
                            break;
                        const auto resolved = options.resolveImport(edge.at("importer").get<std::string>(),
                                                                    edge.at("specifier").get<std::string>());
                        unchanged = resolved.id == edge.at("resolved").get<std::string>() &&
                                    sources.contains(resolved.id) && sources.at(resolved.id) == resolved.text;
                    }
                    Json destinations = Json::object();
                    for (const auto& artifact : manifest.data.at("compiled").at("artifacts")) {
                        const auto importer = artifact.at("source").at("file").get<std::string>();
                        const auto authored = artifact.at("path").get<std::string>();
                        destinations[importer + "\n" + authored] = resolve(importer, authored).string();
                    }
                    unchanged = unchanged &&
                                manifest.data.value("artifact_destinations", Json::object()) == destinations;
                    Json hostDependencies = Json::array();
                    for (const auto& config : configurations)
                        hostDependencies.push_back(config);
                    unchanged = unchanged &&
                                manifest.data.value("host_dependencies", Json::array()) == hostDependencies;
                    if (unchanged) {
                        pending.emplace_back(path, std::move(previousBytes));
                        std::cerr << "[jsonuic] cached " << input.filename().string() << '\n';
                        continue;
                    }
                    if (manifest.tryUpdateLiterals(input.string(), source, options)) {
                        Json newDestinations = Json::object();
                        for (const auto& artifact : manifest.data.at("compiled").at("artifacts")) {
                            const auto importer = artifact.at("source").at("file").get<std::string>();
                            const auto authored = artifact.at("path").get<std::string>();
                            newDestinations[importer + "\n" + authored] =
                                resolve(importer, authored).string();
                        }
                        manifest.data["artifact_destinations"] = std::move(newDestinations);
                        manifest.data["host_dependencies"] = Json::array();
                        for (const auto& config : configurations)
                            manifest.data["host_dependencies"].push_back(config);
                        profiler.stage("Write updated object sections");
                        const auto bytes = manifest.encode();
                        pending.emplace_back(path, std::string(bytes.begin(), bytes.end()));
                        std::cerr << "[jsonuic] compile " << input.filename().string() << " (incremental)\n";
                        if (verbose)
                            std::cerr << "[jsonuic] " << manifest.data["incremental"]["updated"]
                                      << " literal properties updated; optimization reused\n";
                        continue;
                    }
                    previous = ObjectFile::decode(previousBytes);
                } catch (const std::exception&) { /* An obsolete/corrupt cache triggers a cold build. */
                }
            }
            std::cerr << "[jsonuic] compile " << input.filename().string() << '\n';
            auto build =
                Compiler(options).compileObject(input.string(), source, previous ? &*previous : nullptr);
            if (!diagnostics(build.result))
                return 1;
            // Resolve output aliases now so linking never needs original sources/configuration files.
            build.object.data["artifact_destinations"] = Json::object();
            for (const auto& emission : build.object.data["module"]["emissions"]) {
                const auto authored = emission.at("destination").get<std::string>();
                const auto importer = emission.at("source").at("file").get<std::string>();
                build.object.data["artifact_destinations"][importer + "\n" + authored] =
                    resolve(importer, authored).string();
            }
            build.object.data["host_dependencies"] = Json::array();
            for (const auto& config : configurations) {
                build.object.data["host_dependencies"].push_back(config);
                protect(config);
            }
            profiler.stage("Serialize object");
            const auto bytes = build.object.encode();
            pending.emplace_back(path, std::string(bytes.begin(), bytes.end()));
            const auto& counts = build.object.data.at("incremental");
            if (verbose || build.result.verbose)
                std::cerr << "[jsonuic] " << input.filename().string() << ": " << counts["reused"]
                          << " pieces reused, " << counts["rebuilt"] << " rebuilt\n";
        }
    } else if (mode == "--link") {
        std::vector<ObjectFile> objects;
        std::vector<Json> catalogs;
        profiler.stage("Read objects and interfaces");
        for (const auto& input : inputs) {
            std::cerr << "[jsonuic] link " << input.filename().string() << '\n';
            objects.push_back(ObjectFile::decode(read(input), false, !metadata.empty()));
            for (const auto& dependency : objects.back().data.at("compiled").at("dependencies"))
                protect(dependency.get<std::string>());
        }
        for (const auto& reference : references)
            catalogs.push_back(Json::parse(read(reference)));
        // Linking must work after source removal; jobs come from explicit CLI settings here.
        options.workerCount = jobs;
        auto results = Compiler(options).linkObjects(objects, catalogs);
        bool okay = true;
        for (const auto& result : results)
            okay = diagnostics(result) && okay;
        if (!okay)
            return 1;
        Json plans = Json::array();
        for (size_t i = 0; i < results.size(); ++i) {
            auto& result = results[i];
            for (const auto& dependency : objects[i].data.value("host_dependencies", Json::array())) {
                result.dependencies.push_back(dependency.get<std::string>());
                protect(dependency.get<std::string>());
            }
            if (plan) {
                Json item = {{"language_version", result.languageVersion},
                             {"compiler_version", CompilerVersion},
                             {"verbose", result.verbose},
                             {"document", result.document.dump(indent)},
                             {"dependencies", result.dependencies},
                             {"statistics", result.statistics()},
                             {"artifacts", Json::array()}};
                for (const auto& artifact : result.artifacts)
                    item["artifacts"].push_back({{"path", artifact.path},
                                                 {"source", artifact.source.file},
                                                 {"content", artifact.content.dump(indent)}});
                plans.push_back(std::move(item));
                continue;
            }
            jsonOutput(destination(inputs[i], ".json"), result.document);
            if (!metadata.empty())
                jsonOutput(metadata, result.metadata());
            if (!layout.empty())
                jsonOutput(layout, result.layout);
            for (const auto& artifact : result.artifacts) {
                const auto key = artifact.source.file + "\n" + artifact.path;
                const auto saved = objects[i].data.value("artifact_destinations", Json::object());
                const auto path = artifact.path.starts_with("@shared/") && !shared.empty()
                                      ? resolve(artifact.source.file, artifact.path)
                                  : saved.contains(key) ? fs::path(saved[key].get<std::string>())
                                                        : resolve(artifact.source.file, artifact.path);
                jsonOutput(path, artifact.content);
            }
        }
        if (plan) {
            std::cout << (plans.size() == 1 ? plans[0] : plans).dump() << '\n';
            return 0;
        }
    } else {
        std::cerr << "[jsonuic] interface " << destination(inputs.front(), ".jxi").filename().string()
                  << '\n';
        Json combined = {{"format", "jsonuic.interface"}, {"schema_version", 1}, {"symbols", Json::array()}};
        std::map<std::string, size_t> names;
        std::vector<fs::path> catalogInputs;
        for (const auto& input : inputs) {
            if (fs::is_directory(input)) {
                std::vector<fs::path> files;
                for (const auto& entry : fs::recursive_directory_iterator(input))
                    if (entry.is_regular_file() && entry.path().extension() == ".json")
                        files.push_back(entry.path());
                std::sort(files.begin(), files.end());
                catalogInputs.insert(catalogInputs.end(), files.begin(), files.end());
            } else
                catalogInputs.push_back(input);
        }
        for (const auto& input : catalogInputs) {
            protect(input);
            Json document;
            if (input.extension() != ".json")
                throw std::runtime_error("--interface accepts ordinary .json UI definitions; compile .jsonui "
                                         "dependencies into .jxo objects");
            document = Json::parse(read(input), nullptr, true, true);
            if (!document.is_object() || !document.contains("namespace"))
                continue;
            const auto catalog = interfaceCatalog(document);
            for (const auto& symbol : catalog.at("symbols")) {
                const auto name = symbol.at("name").get<std::string>();
                if (names.contains(name)) {
                    auto& existing = combined["symbols"][names.at(name)];
                    for (const auto* field : {"bases", "variables", "properties"})
                        for (const auto& value : symbol.at(field))
                            if (std::find(existing[field].begin(), existing[field].end(), value) ==
                                existing[field].end())
                                existing[field].push_back(value);
                } else {
                    names[name] = combined["symbols"].size();
                    combined["symbols"].push_back(symbol);
                }
            }
        }
        jsonOutput(destination(inputs.front(), ".jxi"), combined);
    }
    profiler.stage("Validate output destinations");
    std::set<fs::path> destinations;
    for (const auto& [path, bytes] : pending) {
        const auto canonical = fs::weakly_canonical(path);
        if (!destinations.insert(canonical).second)
            throw std::runtime_error("Output destinations collide: " + path.string());
        if (protectedPaths.contains(canonical) || PackFiles::archived(canonical))
            throw std::runtime_error("Output must not overwrite source: " + path.string());
    }
    profiler.stage("Write output files");
    // All semantic and destination checks precede writes. Temporary siblings avoid truncating a prior
    // artifact.
    for (const auto& [path, bytes] : pending) {
        if (fs::exists(path) && read(path) == bytes)
            continue;
        if (!path.parent_path().empty())
            fs::create_directories(path.parent_path());
        auto temporary = path;
        temporary += ".tmp." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        try {
            {
                std::ofstream stream(temporary, std::ios::binary);
                stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
                stream.close();
                if (!stream)
                    throw std::runtime_error("Cannot write " + temporary.string());
            }
#ifdef _WIN32
            if (!MoveFileExW(temporary.c_str(), path.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
                throw std::runtime_error("Cannot replace " + path.string());
#else
            fs::rename(temporary, path);
#endif
        } catch (...) {
            std::error_code ignored;
            fs::remove(temporary, ignored);
            throw;
        }
    }
    return 0;
}
