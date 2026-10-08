import json
import pathlib
import subprocess
import sys
import tempfile

compiler = pathlib.Path(sys.argv[1]).resolve()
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
