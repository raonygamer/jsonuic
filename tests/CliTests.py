import json
import re
import pathlib
import subprocess
import sys
import tempfile

compiler = pathlib.Path(sys.argv[1]).resolve()
version = subprocess.run([str(compiler), "--version"], check=True, capture_output=True, text=True)
assert "0.1.0-alpha.66" in version.stdout and "language 11" in version.stdout
with tempfile.TemporaryDirectory(prefix="jsonuic-cli-") as directory:
    root = pathlib.Path(directory)
    shared = root / "shared"
    shared.mkdir()
    definitions = shared / "types.jsonui"
    definitions.write_text("!language 5; !export structure Data { amount: Radix<16>; click: ItemSlot; }")
    source = root / "main.jsonui"
    text = '''!language 5; !import { Data } from "@shared/types.jsonui";
    {"namespace":"test","main":{"controls":[!use Data as data at(15);]}}
    !emitlayout(data) to "@shared/instanceddata.json";
    '''
    source.write_text(text)
    output = root / "output.json"
    metadata = root / "metadata.json"
    command = [str(compiler), str(source), "--shared", str(shared), "-o", str(output), "--metadata", str(metadata)]
    plan = subprocess.run([str(compiler), str(source), "--shared", str(shared), "--plan"],
                          check=True, capture_output=True, text=True)
    bundle = json.loads(plan.stdout)
    assert bundle["language_version"] == 5 and bundle["compiler_version"] == "0.1.0-alpha.66"
    assert json.loads(bundle["document"])["namespace"] == "test"
    for count in ("0", "1", "4"):
        threaded = subprocess.run([str(compiler), str(source), "--shared", str(shared),
                                   "--plan", "--threads", count], check=True, capture_output=True, text=True)
        threaded_bundle = json.loads(threaded.stdout)
        assert threaded_bundle["document"] == bundle["document"]
        assert threaded_bundle["artifacts"] == bundle["artifacts"]
    for count in ("-1", "257", "1.5", "oops"):
        invalid = subprocess.run([str(compiler), str(source), "--threads", count],
                                 capture_output=True, text=True)
        assert invalid.returncode != 0 and "--threads must be" in invalid.stderr

    assert bundle["artifacts"][0]["path"] == "@shared/instanceddata.json"
    statistics = bundle['statistics']
    assert statistics['output_bytes'] == len(bundle['document'].encode('utf-8')) + 1
    assert statistics['bindings'] > 0 and statistics['binding_types']['collection'] > 0
    assert statistics['controls'] > 0 and statistics['compile_ms'] >= 0
    assert [s['name'] for s in bundle['stages']] == [
        'Parse and allocate', 'Lower transport and bindings',
        'Analyze and simplify generated expressions',
        'Optimize bindings: CSE, fusion and hoisting', 'Simplify expressions after binding optimization',
        'Optimize payload transport: relay whole slots',
        'Share decoder subexpressions', 'Collapse payload relay hops', 'Place decoders near consumers',
        'Optimize control trees: anti-unification', 'Compact internal binding names', 'Finalize document and layout', 'Emit layouts']
    assert all(s['milliseconds'] >= 0 for s in bundle['stages'])
    assert '[jsonuic] compile ' in plan.stderr and 'declared bindings' not in plan.stderr and 'shared trees' not in plan.stderr
    assert plan.stderr.count('[jsonuic]') == 1
    verbose = subprocess.run([str(compiler), str(source), "--shared", str(shared), "--plan", "--verbose"],
                             check=True, capture_output=True, text=True)
    detailed = json.loads(verbose.stdout)
    assert detailed['document'] == bundle['document'] and detailed['artifacts'] == bundle['artifacts']
    assert 'Parse and allocate' in verbose.stderr and 'shared trees' in verbose.stderr
    assert [s['name'] for s in detailed['stages']] == [s['name'] for s in bundle['stages']]
    assert bundle['verbose'] is False

    profiled = subprocess.run([str(compiler), str(source), "--shared", str(shared), "--plan", "--profiler"],
                              check=True, capture_output=True, text=True)
    profiled_bundle = json.loads(profiled.stdout)
    assert profiled_bundle["document"] == bundle["document"]
    assert profiled_bundle["artifacts"] == bundle["artifacts"]

    assert "profile" not in bundle
    details = profiled_bundle["profile"]
    assert details and any("Fuse bindings" in d["path"] for d in details)
    assert any("Remap source locations" in d["path"] for d in details)
    assert any("Lex source" in d["path"] for d in details)
    for d in details:
        assert d["calls"] >= 1
        assert 0 <= d["self_ms"] <= d["total_ms"] + 1e-6
        assert 0 <= d["max_ms"] <= d["total_ms"] + 1e-6
        assert d["stage"] in [s["name"] for s in profiled_bundle["stages"]]
    lookup = {(d["stage"], d["path"]): d for d in details}
    for d in details:
        children = [c for c in details if c["stage"] == d["stage"]
                    and c["path"].rsplit(" / ", 1)[0] == d["path"] and " / " in c["path"]]
        assert abs(d["self_ms"] + sum(c["total_ms"] for c in children) - d["total_ms"]) < 0.001
    assert "[jsonuic profiler detail]" in profiled.stderr

    extra_import = shared / "other.jsonui"
    extra_import.write_text("!language 5; !export const Other = 1;")
    source.write_text(text.replace('from "@shared/types.jsonui";',
                                  'from "@shared/types.jsonui"; !import { Other } from "@shared/other.jsonui";'))
    repeated = subprocess.run([str(compiler), str(source), "--shared", str(shared), "--plan", "--profiler"],
                              check=True, capture_output=True, text=True)
    repeated_details = json.loads(repeated.stdout)["profile"]
    assert any(d["calls"] == 2 and d["path"].endswith("Resolve and read import") for d in repeated_details)
    extra_import.unlink()
    source.write_text(text)
    assert "[jsonuic profiler]" not in plan.stderr
    timings = re.findall(r"\[jsonuic profiler\] (.+): ([0-9.]+) ms", profiled.stderr)
    measured = dict((name, float(value)) for name, value in timings)
    for name in ["Setup", "Read input", "Collect statistics", "Serialize document",
                 "Prepare plan", "Serialize plan", "Write stdout", "Total",
                 *[s["name"] for s in bundle["stages"]]]:
        assert name in measured, (name, profiled.stderr)
    assert all(value >= 0 for value in measured.values())
    assert abs(sum(value for name, value in measured.items() if name != "Total") - measured["Total"]) < 0.1
    profiled_file = subprocess.run([*command, "--profiler"], check=True, capture_output=True, text=True)
    assert not profiled_file.stdout
    assert "Serialize and write output files:" in profiled_file.stderr
    output.unlink()
    metadata.unlink()
    (shared / "instanceddata.json").unlink()
    source.write_text(text.replace("!language 5;", "!language 5; !compiler optimize disable;", 1))
    disabled = subprocess.run([str(compiler), str(source), "--shared", str(shared), "--plan", "--profiler"],
                              check=True, capture_output=True, text=True)
    assert "Optimize bindings:" not in disabled.stderr
    assert "Parse and allocate:" in disabled.stderr and "Total:" in disabled.stderr
    source.write_text("!language 5; invalid")
    failed_profile = subprocess.run([str(compiler), str(source), "--plan", "--profiler"], capture_output=True, text=True)
    assert failed_profile.returncode != 0 and "Total:" in failed_profile.stderr
    source.write_text(text)
    for directives, extra, expected in [
        ('!compiler verbose enable;', [], True),
        ('!compiler verbose enable; !compiler verbose disable;', [], False),
        ('!compiler verbose disable; !compiler verbose enable;', [], True),
        ('!compiler verbose disable;', ['--verbose'], True),
        ('!compiler optimize max;', [], False),
    ]:
        source.write_text(text.replace('!language 5;', '!language 5; ' + directives, 1))
        run = subprocess.run([str(compiler), str(source), '--shared', str(shared), '--plan', *extra],
                             check=True, capture_output=True, text=True)
        configured = json.loads(run.stdout)
        assert configured['verbose'] == expected
        assert ('Parse and allocate' in run.stderr) == expected
        assert configured['document'] == bundle['document']
        assert configured['artifacts'] == bundle['artifacts']
    source.write_text(text)
    original_import = definitions.read_text()
    definitions.write_text(original_import.replace('!language 5;', '!language 5; !compiler verbose enable;'))
    imported = subprocess.run([str(compiler), str(source), '--shared', str(shared), '--plan'],
                              check=True, capture_output=True, text=True)
    assert json.loads(imported.stdout)['verbose'] is False
    assert 'Parse and allocate' not in imported.stderr
    definitions.write_text(original_import)
    source.write_text(text.replace('!language 5;', '!language 5; !compiler verbose yes;'))
    invalid = subprocess.run([str(compiler), str(source), '--shared', str(shared), '--plan'],
                             capture_output=True, text=True)
    assert invalid.returncode != 0 and 'Expected enable or disable' in invalid.stderr
    source.write_text(text)
    assert not output.exists() and not (shared / "instanceddata.json").exists()
    subprocess.run(command, check=True, capture_output=True, text=True)
    layout = json.loads((shared / "instanceddata.json").read_text())
    assert layout["instances"]["main/data"]["fields"]["click"]["index"] == 16
    assert json.loads(metadata.read_text())["artifacts"][0]["path"] == "@shared/instanceddata.json"
    assert source.read_text() == text

    original_output = output.read_text()
    original_definition = definitions.read_text()
    source.write_text(text.replace("@shared/instanceddata.json", "@shared/types.jsonui"))
    failed = subprocess.run(command, capture_output=True, text=True)
    assert failed.returncode != 0 and "overwrite source" in failed.stderr
    assert definitions.read_text() == original_definition
    assert output.read_text() == original_output

    source.write_text(text.replace("@shared/instanceddata.json", "@shared/../escape.json"))
    failed = subprocess.run(command, capture_output=True, text=True)
    assert failed.returncode != 0 and "escapes shared" in failed.stderr
    assert not (root / "escape.json").exists()
    assert output.read_text() == original_output
    print("CLI layout artifact tests passed")

# Packed entry points and relative imports are resolved without extracting files.
import struct
with tempfile.TemporaryDirectory(prefix="jsonui-packed-cli-") as temp:
    root = pathlib.Path(temp).resolve()
    archive_dir = root / "__brarchive"
    archive_dir.mkdir()
    entries = [("main.jsonui", '!language 5; !import { Data } from "types.jsonui"; {"namespace":"packed","main":{"controls":[!use Data as data;]}}'),
               ("types.jsonui", "!language 5; !export structure Data { value: Radix<11>; }")]
    table, payload = b"", b""
    for name, text in entries:
        name, data = name.encode(), text.encode()
        table += struct.pack("<B247sII", len(name), name, len(payload), len(data))
        payload += data
    (archive_dir / "ui.brarchive").write_bytes(struct.pack("<QII", 0x267052A0B125277D, len(entries), 1) + table + payload)
    run = subprocess.run([str(compiler), str(root / "ui/main.jsonui"), "--plan"], check=True, capture_output=True, text=True)
    bundle = json.loads(run.stdout)
    assert json.loads(bundle["document"])["namespace"] == "packed"
    assert not (root / "ui").exists()
    print("Packed CLI input/import tests passed")

# Workspace module imports resolve one authoritative file, without staged copies.
with tempfile.TemporaryDirectory(prefix="jsonui-scoped-") as directory:
    root = pathlib.Path(directory)
    (root / "core/ui").mkdir(parents=True)
    (root / "forge/ui").mkdir(parents=True)
    (root / "jsonui.config.json").write_text(json.dumps({"imports": {"@ages/core": "core/ui"}}))
    core = root / "core/ui/liquids.jsonui"
    core.write_text("!language 5; !export const LAVA = 1; {}")
    source = root / "forge/ui/main.jsonui"
    source.write_text('!language 5; !import { LAVA } from "@ages/core/liquids.jsonui"; {"x":{"value":LAVA}}')
    plan = subprocess.run([str(compiler), str(source), '--plan'], capture_output=True, text=True, check=True)
    result = json.loads(plan.stdout)
    assert json.loads(result["document"])["x"]["value"] == 1
    assert (root / "jsonui.config.json").resolve() in [pathlib.Path(value).resolve() for value in result["dependencies"]]
    for specifier in ["@ages/core/../../../outside.jsonui", "@unknown/liquids.jsonui"]:
        source.write_text(f'!language 5; !import {{ LAVA }} from "{specifier}"; {{}}')
        failure = subprocess.run([str(compiler), str(source), '--plan'], capture_output=True, text=True)
        assert failure.returncode != 0

# The CLI requires the header too, reports the selected version, and preserves
# existing outputs when a source requires a newer language feature.
with tempfile.TemporaryDirectory(prefix="jsonui-version-cli-") as directory:
    root = pathlib.Path(directory)
    source = root / "version.jsonui"
    output = root / "out.json"
    source.write_text('!language 1; {"namespace":"old","main":{"type":"panel"}}')
    plan = subprocess.run([str(compiler), str(source), '--plan'], capture_output=True, text=True, check=True)
    assert json.loads(plan.stdout)['language_version'] == 1
    source.write_text('!language latest; {}')
    latest = subprocess.run([str(compiler), str(source), '--plan'], capture_output=True, text=True, check=True)
    assert json.loads(latest.stdout)['language_version'] == 11
    output.write_text('keep existing output')
    for text, error in [('{}', 'Missing language version'),
                        ('!language 1; !const N = 1 + 2; {}', 'requires !language 2'),
                        ('!language 99; {}', 'Unsupported language version')]:
        source.write_text(text)
        failed = subprocess.run([str(compiler), str(source), '-o', str(output)], capture_output=True, text=True)
        assert failed.returncode == 1 and error in failed.stderr, failed.stderr
        assert output.read_text() == 'keep existing output'
        assert 'declared bindings' not in failed.stderr

# Workspace jobs apply without imports, nearest config wins, and CLI overrides it.
with tempfile.TemporaryDirectory(prefix="jsonuic-jobs-") as directory:
    root = pathlib.Path(directory)
    nested = root / "nested"
    nested.mkdir()
    source = nested / "main.jsonui"
    source.write_text('!language latest; {"namespace":"jobs"}')
    config = root / "jsonui.config.json"
    config.write_text(json.dumps({"jobs": 3}))
    command = [str(compiler), str(source), "--plan"]
    def compile_jobs(*args):
        return json.loads(subprocess.run(command + list(args), check=True, capture_output=True, text=True).stdout)
    result = compile_jobs()
    assert result["statistics"]["jobs"] == 3
    assert config.resolve() in {pathlib.Path(path).resolve() for path in result["dependencies"]}
    assert compile_jobs("--threads", "1")["statistics"]["jobs"] == 1
    assert compile_jobs("--threads", "0")["statistics"]["jobs"] == 0
    local = nested / "jsonui.config.json"
    local.write_text(json.dumps({"jobs": 2}))
    assert compile_jobs()["statistics"]["jobs"] == 2
    local.write_text('{}')
    assert compile_jobs()["statistics"]["jobs"] == 0
    for invalid in [-1, 257, 1.5, "4", True, None, 18446744073709551615]:
        local.write_text(json.dumps({"jobs": invalid}))
        failure = subprocess.run(command, capture_output=True, text=True)
        assert failure.returncode != 0 and "jobs must be an integer" in failure.stderr
    # A jobs-only child config must not hide parent import scopes.
    config.write_text(json.dumps({"jobs": 3, "imports": {"@lib": "."}}))
    (root / "library.jsonui").write_text('!language latest; !export const VALUE = 7; {}')
    local.write_text('{"jobs":1}')
    source.write_text('!language latest; !import { VALUE } from "@lib/library.jsonui"; {"value":VALUE}')
    assert json.loads(compile_jobs()["document"])["value"] == 7

# Direct and object builds share the plan contract, independent of worker count.
with tempfile.TemporaryDirectory(prefix="jsonuic-parity-") as directory:
    root = pathlib.Path(directory)
    source = root / "sample.jsonui"
    obj = root / "sample.jxo"
    source.write_text('''!language 11; !const SEED = -3;
        {"namespace":"example", !for i in range(3) {
          !const xy = [!rand(-1.0, 1.0, 2), !rand(-1.0, 1.0, 2)];
          "frame_${i}":{"anim_type":"offset", "duration":0.05, "from":xy, "to":xy}
        }}''')
    def invoke(*args, okay=True):
        run = subprocess.run([compiler, *args], capture_output=True, text=True)
        assert (run.returncode == 0) == okay, run.stderr
        return run

    invoke("--compile", source, "--threads", "1")
    flags = ["--compact", "--verbose", "--threads", "4", "--plan"]
    direct = json.loads(invoke(source, *flags).stdout)
    linked = json.loads(invoke("--link", obj, *flags).stdout)
    for key in ("compiler_version", "language_version", "document", "verbose", "artifacts", "dependencies"):
        assert direct[key] == linked[key], key
    for key in ("jobs", "output_bytes", "bindings", "definitions", "controls"):
        assert direct["statistics"][key] == linked["statistics"][key], key
    for args in ((source,), ("--compile", source), ("--link", obj)):
        assert "--threads must be" in invoke(*args, "--threads", "257", okay=False).stderr

    # The install pin and the language guide need to describe the binary we built.
    project = pathlib.Path(__file__).resolve().parents[1]
    release = json.loads((project / "jsonuic/compiler-release.json").read_text())
    assert release["tag"] == "v" + direct["compiler_version"]
    guide = (project / "docs/LanguageGuide.md").read_text(encoding="utf-8")
    assert f'Language version **{direct["language_version"]}**, compiler **{direct["compiler_version"]}**' in guide
    sample = guide.split("## Static math and object iteration", 1)[1].split("```jsonui", 1)[1].split("```", 1)[0]
    source.write_text(sample, encoding="utf-8")
    frames = json.loads(invoke(source).stdout)
    assert frames["frame_3"]["next"] == "@example.frame_0"
