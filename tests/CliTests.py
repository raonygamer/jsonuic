import json
import pathlib
import subprocess
import sys
import tempfile

compiler = pathlib.Path(sys.argv[1]).resolve()
version = subprocess.run([str(compiler), "--version"], check=True, capture_output=True, text=True)
assert "0.1.0-alpha.15" in version.stdout and "language 4" in version.stdout
with tempfile.TemporaryDirectory(prefix="bedrock-ui-compiler-cli-") as directory:
    root = pathlib.Path(directory)
    shared = root / "shared"
    shared.mkdir()
    definitions = shared / "types.jsonui"
    definitions.write_text("!export structure Data { amount: radix<0,15>; click: ItemSlot; }")
    source = root / "main.jsonui"
    text = '''!import { Data } from "@shared/types.jsonui";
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
    assert bundle["language_version"] == 4 and bundle["compiler_version"] == "0.1.0-alpha.15"
    assert json.loads(bundle["document"])["namespace"] == "test"
    assert bundle["artifacts"][0]["path"] == "@shared/instanceddata.json"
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
    entries = [("main.jsonui", '!import { Data } from "types.jsonui"; {"namespace":"packed","main":{"controls":[!use Data as data;]}}'),
               ("types.jsonui", "!export structure Data { value: radix<0, 10>; }")]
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
    core.write_text("!export const LAVA = 1; {}")
    source = root / "forge/ui/main.jsonui"
    source.write_text('!import { LAVA } from "@ages/core/liquids.jsonui"; {"x":{"value":LAVA}}')
    plan = subprocess.run([str(compiler), str(source), '--plan'], capture_output=True, text=True, check=True)
    result = json.loads(plan.stdout)
    assert json.loads(result["document"])["x"]["value"] == 1
    assert (root / "jsonui.config.json").resolve() in [pathlib.Path(value).resolve() for value in result["dependencies"]]
    for specifier in ["@ages/core/../../../outside.jsonui", "@unknown/liquids.jsonui"]:
        source.write_text(f'!import {{ LAVA }} from "{specifier}"; {{}}')
        failure = subprocess.run([str(compiler), str(source), '--plan'], capture_output=True, text=True)
        assert failure.returncode != 0
