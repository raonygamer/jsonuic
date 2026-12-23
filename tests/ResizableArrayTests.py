"""Language 10 ResizableArray: encode rows from layout.json, decode by simulating factory rows.

A row is a copy of the row template whose #collection_index its collection_details binding sets;
the simulator presets it, because that binding is native. Rows read the packet and the
array offset from the owner, then slice their fields at offset + index * stride.
"""
import copy
import json
import pathlib
import random
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from FrameTransportTests import LEAD, Screen, controls, cut, random_text, text  # noqa: E402

COMPILER = sys.argv[1] if len(sys.argv) > 1 else None

FIXTURE = r'''!language 10;
!enum Kind : Radix<3> { Text; Gas; Power; }
!enum Signed : Radix<5> { Low; High = 4; }
!structure Row { Kind: Kind; Bias: Signed; Code: Radix<100>; Label: ResizableString<12>; Tag: ConstantString<3>; }
!structure Wrench { IsActive: Boolean; Rows: ResizableArray<Row, 5>; }
!export structure HudPacket { Wrench: Wrench; Note: ResizableString<8>; }
!transport(Binding, "#hud_title_text_string");
!compiler_assert(!validate(HudPacket));
{"namespace":"hud",
 !template<Instance<HudPacket> F> "row":{"type":"label","text":!ref(F.Wrench.Rows[!ref(this.property.collection_index)].Label),
   "bindings":[{"binding_type":"collection_details","binding_collection_name":!collectionof(!ref(F.Wrench.Rows))}],
   "property_bag":{"#kind":!ref(F.Wrench.Rows[!ref(this.property.collection_index)].Kind),"#bias":!ref(F.Wrench.Rows[!ref(this.property.collection_index)].Bias),
     "#code":!ref(F.Wrench.Rows[!ref(this.property.collection_index)].Code),"#tag":!ref(F.Wrench.Rows[!ref(this.property.collection_index)].Tag),
     "#len":!length(!ref(F.Wrench.Rows[!ref(this.property.collection_index)].Label)),"#bytes":!byte_length(!ref(F.Wrench.Rows[!ref(this.property.collection_index)].Label)),
     "#lmax":!max_length(!ref(F.Wrench.Rows[!ref(this.property.collection_index)].Label))}},
 !template<Instance<HudPacket> F> "rows":{"type":"stack_panel",
   "collection_name":!collectionof(!ref(F.Wrench.Rows)),
   "factory":{"name":"row_factory","control_name":"hud.row","factory_variables":["$jx_instance_F"]},
   "property_bag":{"#collection_length":!length(!ref(F.Wrench.Rows)),"#max":!max_length(!ref(F.Wrench.Rows))}},
 "root":{"type":"panel","controls":[{"holder":{"type":"panel","controls":[!use HudPacket as packet;
   {"rows@hud.rows<packet>":{}}]}}]}}
!emitlayout(packet) to "layout.json";
'''


def characters(data):
    return len(data.decode("utf-8"))


def encode(packet, values, rng):
    """values: {"Wrench.IsActive": 0/1, "Rows": [row dicts], "Note": str}."""
    width = packet["address_width"]
    fields = packet["fields"]
    digits = lambda value, size: str(value).zfill(size).encode()
    start = packet["heap_start"]
    heap = bytearray()

    def entry(data):
        offset = start + len(heap)
        heap.extend(data)
        return offset, offset + len(data)

    array = fields["Wrench.Rows"]
    rows = values["Rows"]
    # Strings first or rows first: the encoder chooses, the decoder must not care.
    pieces = {}
    order = ["rows", "note"] if rng.random() < 0.5 else ["note", "rows"]
    texts = {}
    for row_index, row in enumerate(rows):
        for name, field in array["row_fields"].items():
            if field["kind"] == "string":
                data = cut(row.get(name) or "", field["bytes"])
                texts[(row_index, name)] = (LEAD + data + b" " * (field["bytes"] - len(data)), characters(data))
            elif field["kind"] == "heap":
                data = cut(row.get(name) or "", field["max_bytes"])
                texts[(row_index, name)] = (LEAD + data, characters(data))
    pointers = {}
    for key, (data, count) in texts.items():
        offset, end = entry(data)
        pointers[key] = (offset, end, count)
    note = cut(values.get("Note") or "", fields["Note"]["max_bytes"])
    for part in order:
        if part == "note":
            pieces["note"] = entry(LEAD + note) + (characters(note),)
        else:
            block = bytearray()
            for row_index, row in enumerate(rows):
                for name, field in array["row_fields"].items():
                    assert len(block) == row_index * array["stride"] + field["relative_offset"]
                    if field["kind"] == "radix":
                        block += digits(row.get(name, field["min"]) - field["min"], field["width"])
                    else:
                        offset, end, count = pointers[(row_index, name)]
                        block += digits(offset, width)
                        if field["kind"] == "heap":
                            block += digits(end, width)
                        block += digits(count, width)
            pieces["rows"] = entry(bytes(block))
    out = bytearray(packet["header"].encode())
    out += digits(len(heap), width) + b":["
    for index, frame in enumerate(packet["frames"]):
        if index:
            out += b","
        assert len(out) == frame["offset"]
        out += b"[1"
        for name, field in fields.items():
            if field["frame"] != frame["name"]:
                continue
            assert len(out) == field["offset"], (name, len(out), field["offset"])
            if field["kind"] == "radix":
                out += digits(values.get(name, 0) - field["min"], field["width"])
            elif field["kind"] == "array":
                out += digits(len(rows), width) + digits(pieces["rows"][0], width)
            else:
                offset, end, count = pieces["note"]
                out += digits(offset, width) + digits(end, width) + digits(count, width)
        out += b"]"
    out += b"]:["
    assert len(out) == packet["fixed_size"]
    out += heap + b"]"
    assert b"JSONUIC/" not in out[len(packet["header"]):]
    return bytes(out)


def compile_fixture(root, source):
    (root / "packet.jsonui").write_text(source, encoding="utf-8")
    return subprocess.run([COMPILER, str(root / "packet.jsonui"), "-o", str(root / "out.json")],
                          capture_output=True, text=True, cwd=root)


def screen_for(document, rows):
    """A screen with `rows` factory instances of hud.row under the owner `holder`."""
    tree = controls(document)
    screen = Screen.__new__(Screen)
    screen.document = document
    screen.controls = {name: tree[name] for name in ("packet", "holder", "rows")}
    screen.properties = {name: dict(control.get("property_bag", {})) for name, control in screen.controls.items()}
    site = document["root"]["controls"][0]["holder"]["controls"][1]["rows@hud.rows"]
    screen.properties["rows"].update(site)
    for i in range(rows):
        name = f"row{i}"
        screen.controls[name] = copy.deepcopy(tree["row"])
        screen.properties[name] = {**tree["row"]["property_bag"], "#collection_index": i,
                                   "$jx_instance_F": site["$jx_instance_F"]}
    return screen


def main():
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        compiled = compile_fixture(root, FIXTURE)
        assert compiled.returncode == 0, compiled.stderr
        document = json.loads((root / "out.json").read_text(encoding="utf-8"))
        packet = json.loads((root / "layout.json").read_text(encoding="utf-8"))["instances"]["root/holder/packet"]["packet"]
        width = packet["address_width"]
        array = packet["fields"]["Wrench.Rows"]
        assert array["kind"] == "array" and array["max_rows"] == 5 and array["width"] == 2 * width
        assert array["offset_at"] == array["count_at"] + width
        assert array["stride"] == 1 + 1 + 2 + 3 * width + 2 * width
        assert packet["strings"] == ["Note"]
        # Capacity: Note, five rows of digits, and every row string at its bound.
        assert packet["heap_capacity"] == (3 + 8) + 5 * array["stride"] + 5 * ((3 + 12) + (3 + 3))

        tree = controls(document)
        collection = tree["rows"]["collection_name"]
        assert collection.startswith("jx_rows_HudPacket_")
        assert tree["rows"]["property_bag"]["#max"] == 5 and tree["row"]["property_bag"]["#lmax"] == 12
        details = [b for b in tree["row"]["bindings"] if b.get("binding_type") == "collection_details"]
        assert details == [{"binding_type": "collection_details", "binding_collection_name": collection}]
        # Every read with the same index shares one row base.
        bases = [b for b in tree["row"]["bindings"] if b.get("target_property_name", "").startswith("#__jxb")]
        assert len(bases) == 1 and "#collection_index" in bases[0]["source_property_name"], bases
        # One set of pointer slices per row string, however many reads share it.
        assert sum(1 for b in tree["row"]["bindings"] if b.get("target_property_name", "").startswith("#__jxro_")) == 2

        rng = random.Random(11)
        decoders = lambda n: ["packet", "holder", "rows"] + [f"row{i}" for i in range(n)]
        for trial in range(300):
            count = rng.randint(0, 5)
            rows = [{"Kind": rng.randint(0, 2), "Bias": rng.randint(0, 4), "Code": rng.randint(0, 99),
                     "Label": random_text(rng) if rng.random() < 0.85 else None,
                     "Tag": random_text(rng) if rng.random() < 0.7 else None} for _ in range(count)]
            values = {"Wrench.IsActive": rng.randint(0, 1), "Rows": rows,
                      "Note": random_text(rng) if rng.random() < 0.7 else None}
            encoded = encode(packet, values, rng)
            assert len(encoded) <= packet["fixed_size"] + packet["heap_capacity"] + 1

            screen = screen_for(document, count)
            screen.properties["packet"]["#preserved_text"] = encoded.decode("utf-8")
            screen.properties["packet"]["#hud_title_text_string"] = encoded.decode("utf-8")
            screen.run(decoders(count))
            props = screen.properties
            context = f"trial {trial}: {values}"
            assert props["rows"]["#collection_length"] == count, context
            for i, row in enumerate(rows):
                got = props[f"row{i}"]
                label = cut(row["Label"] or "", 12)
                assert text(got["#text"]) == LEAD + label, (i, got["#text"], context)
                assert got["#len"] == characters(label) and got["#bytes"] == len(label), context
                assert got["#kind"] == row["Kind"] and got["#bias"] == row["Bias"], context
                assert got["#code"] == row["Code"], context
                tag = cut(row["Tag"] or "", 3)
                assert text(got["#tag"]) == LEAD + tag + b" " * (3 - len(tag)), context

        # Misuse is a compile error.
        for bad, message in [
            ('"#x":!ref(F.Wrench.Rows)', "is a ResizableArray"),
            ('"#x":!ref(F.Wrench.IsActive[!ref(this.property.i)].Code)', "selects a row of a ResizableArray"),
            ('"#x":!ref(F.Wrench.Rows[!ref(this.property.collection_index)].Missing)', "Unknown row field"),
            ('"#x":!indexof(!ref(F.Wrench.Rows))', "collection name, not a slot index"),
        ]:
            source = FIXTURE.replace('"#kind":!ref(F.Wrench.Rows[!ref(this.property.collection_index)].Kind)', bad)
            failed = compile_fixture(root, source)
            assert failed.returncode != 0 and message in failed.stderr, (bad, failed.stderr)
        for bad, message in [
            ("Rows: ResizableArray<Row, 0>;", "row limit"),
            ("Rows: ResizableArray<Radix<4>, 3>;", "must be a structure"),
        ]:
            failed = compile_fixture(root, FIXTURE.replace("Rows: ResizableArray<Row, 5>;", bad))
            assert failed.returncode != 0 and message in failed.stderr, (bad, failed.stderr)
        older = compile_fixture(root, FIXTURE.replace("!language 10;", "!language 9;"))
        assert older.returncode != 0
    print("ResizableArray tests passed")


if __name__ == "__main__":
    main()
