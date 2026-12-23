"""Language 10 packets: encode from layout.json, decode by simulating the emitted bindings.

Uses the native rules modelled in FrameTransportTests.py. The encoder here is the reference for
script-side encoders: fixed frames of digits and brackets, then a heap of `§r` + text entries that
frames address with A-digit offsets, ends and character counts.
"""
import json
import pathlib
import random
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from FrameTransportTests import LEAD, Screen, controls, cut, evaluate, random_text, text  # noqa: E402

COMPILER = sys.argv[1] if len(sys.argv) > 1 else None

FIXTURE = r'''!language 10;
!enum Mode : Radix<3> { Off; Warm; Hot; }
!enum Signed : Radix<5> { Low; High = 4; }
!structure Row { Code: Radix<100>; Bar: Radix<1001> !transform(/1000.0); Label: ResizableString<12>; }
!structure Wrench { Background: Boolean; Rows: Array<Row, 3>; Title: ConstantString<8>; }
!structure Oxygen { Level: Radix<21>; Mode: Mode; Delta: Radix<11> !transform(-5); Bias: Signed; Big: Radix<2147483648>; }
!export structure HudPacket { Wrench: Wrench; Oxygen: Oxygen; Note: ResizableString; Tag: ConstantString<4>; }
!transport(Binding, "#hud_subtitle_text_string");
!compiler_assert(!validate(HudPacket));
{"namespace":"hud",
 !template<Instance<HudPacket> F> "wrench":{"type":"panel","controls":[
   !for i in range(3) {"row_${i}":{"type":"label","text":!ref(F.Wrench.Rows[i].Label),
       "property_bag":{"#code":!ref(F.Wrench.Rows[i].Code),"#bar":!ref(F.Wrench.Rows[i].Bar),
         "#len":!length(!ref(F.Wrench.Rows[i].Label)),"#bytes":!byte_length(!ref(F.Wrench.Rows[i].Label))}}},
   {"title":{"type":"label","text":!ref(F.Wrench.Title),"visible":!ref(F.Wrench.present),
       "property_bag":{"#heap":!heap_size(F),"#tlen":!length(!ref(F.Wrench.Title)),
         "#tmax":!max_length(!ref(F.Wrench.Title)),"#rows":!length(!ref(F.Wrench.Rows)),
         "#rmax":!max_length(!ref(F.Wrench.Rows[0].Label))}}}]},
 "root":{"type":"panel","controls":[{"holder":{"type":"panel","controls":[!use HudPacket as packet; {"w@hud.wrench<packet>":{}},
   {"ox":{"type":"label","text":!ref(packet.Note),"property_bag":{"#level":!ref(packet.Oxygen.Level),
      "#mode":!ref(packet.Oxygen.Mode),"#delta":!ref(packet.Oxygen.Delta),"#bias":!ref(packet.Oxygen.Bias),
      "#big":!ref(packet.Oxygen.Big),"#present":!ref(packet.Oxygen.present),"#tag":!ref(packet.Tag),
      "#note_len":!length(!ref(packet.Note)),"#note_bytes":!byte_length(!ref(packet.Note)),
      "#heap":!heap_size(packet)}}}]}}]}}
!emitlayout(packet) to "layout.json";
'''


def characters(data):
    return len(data.decode("utf-8"))


def encode(packet, values, rng=None, share=True):
    """Values maps frame names to presence and field names to values; absent frames send defaults."""
    width = packet["address_width"]
    fields = packet["fields"]
    present = {frame["name"]: values.get(frame["name"]) is not None for frame in packet["frames"]}
    order = list(packet["strings"])
    if rng is not None:
        rng.shuffle(order)
    heap = bytearray()
    entries, pointers = {}, {}
    start = packet["heap_start"]
    for name in order:
        field = fields[name]
        raw = values.get(name) if present[field["frame"]] else None
        if field["kind"] == "string":
            data = cut(raw or "", field["bytes"])
            entry = LEAD + data + b" " * (field["bytes"] - len(data))
        else:
            data = cut(raw or "", field["max_bytes"])
            entry = LEAD + data
        if share and entry in entries:
            offset = entries[entry]
        else:
            offset = start + len(heap)
            entries[entry] = offset
            heap += entry
        pointers[name] = (offset, offset + len(entry), characters(data))
    digits = lambda value, size: str(value).zfill(size).encode()
    out = bytearray(packet["header"].encode())
    out += digits(len(heap), width) + b":["
    for index, frame in enumerate(packet["frames"]):
        if index:
            out += b","
        assert len(out) == frame["offset"]
        out += b"[" + (b"1" if present[frame["name"]] else b"0")
        for name, field in fields.items():
            if field["frame"] != frame["name"]:
                continue
            assert len(out) == field["offset"], (name, len(out), field["offset"])
            if field["kind"] == "radix":
                value = values.get(name) if present[frame["name"]] else None
                out += digits((value if value is not None else field["min"]) - field["min"], field["width"])
            else:
                offset, end, count = pointers[name]
                out += digits(offset, width)
                if field["kind"] == "heap":
                    out += digits(end, width)
                out += digits(count, width)
        out += b"]"
        assert len(out) == frame["end"]
    out += b"]:["
    assert len(out) == packet["fixed_size"]
    out += heap + b"]"
    assert b"\0" not in out and b"JSONUIC/" not in out[len(packet["header"]):]
    return bytes(out), pointers


def compile_fixture(root, source):
    (root / "packet.jsonui").write_text(source, encoding="utf-8")
    return subprocess.run([COMPILER, str(root / "packet.jsonui"), "-o", str(root / "out.json")],
                          capture_output=True, text=True, cwd=root)


def main():
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        compiled = compile_fixture(root, FIXTURE)
        assert compiled.returncode == 0, compiled.stderr
        document = json.loads((root / "out.json").read_text(encoding="utf-8"))
        layout = json.loads((root / "layout.json").read_text(encoding="utf-8"))["instances"]["root/holder/packet"]
        packet = layout["packet"]
        width = packet["address_width"]
        assert width == 5 and packet["heap_capacity"] is None  # Note is unbounded: the ceiling sets A.
        assert packet["header"] == f"JSONUIC/10/{packet['layout_hash']}/5:" and len(packet["header"]) == 19
        assert [f["name"] for f in packet["frames"]] == ["Wrench", "Oxygen", "Note", "Tag"]
        assert packet["heap_size_offset"] == 19 and packet["frames"][0]["offset"] == 19 + width + 2
        assert packet["strings"] == ["Wrench.Rows[0].Label", "Wrench.Rows[1].Label", "Wrench.Rows[2].Label",
                                     "Wrench.Title", "Note", "Tag"]
        title = packet["fields"]["Wrench.Title"]
        assert title["width"] == 2 * width and title["characters_at"] == title["offset_at"] + width
        label = packet["fields"]["Wrench.Rows[0].Label"]
        assert label["width"] == 3 * width and label["end_at"] == label["offset_at"] + width

        # Compile-time intrinsics fold into the definitions.
        tree = controls(document)
        assert tree["title"]["property_bag"]["#tmax"] == 8 and tree["title"]["property_bag"]["#rows"] == 3
        assert tree["title"]["property_bag"]["#rmax"] == 12

        # A recompilation gives the same layout and hash.
        again = compile_fixture(root, FIXTURE)
        assert again.returncode == 0
        assert json.loads((root / "layout.json").read_text(encoding="utf-8"))["instances"]["root/holder/packet"] == layout

        rng = random.Random(10)
        decoders = ["packet", "holder", "wrench", "row_0", "row_1", "row_2", "title", "ox"]
        for trial in range(400):
            values = {"Wrench": True if rng.random() < 0.8 else None,
                      "Oxygen": True if rng.random() < 0.8 else None,
                      "Note": True if rng.random() < 0.7 else None,
                      "Tag": True if rng.random() < 0.7 else None}
            values["Wrench.Background"] = rng.randint(0, 1)
            for i in range(3):
                values[f"Wrench.Rows[{i}].Code"] = rng.randint(0, 99)
                values[f"Wrench.Rows[{i}].Bar"] = rng.randint(0, 1000)
                values[f"Wrench.Rows[{i}].Label"] = random_text(rng) if rng.random() < 0.85 else None
            values["Wrench.Title"] = random_text(rng)
            values["Oxygen.Level"] = rng.randint(0, 20)
            values["Oxygen.Mode"] = rng.randint(0, 2)
            values["Oxygen.Delta"] = rng.randint(0, 10)
            values["Oxygen.Bias"] = rng.randint(0, 4)
            values["Oxygen.Big"] = rng.choice([0, 1, 2147483647, rng.randint(0, 2147483647)])
            if values["Note"] is not None:
                values["Note"] = random_text(rng)
            if values["Tag"] is not None:
                values["Tag"] = random_text(rng)
            # Heap order and sharing are the encoder's choice; decoding must not care.
            encoded, _ = encode(packet, values, rng, share=rng.random() < 0.5)
            assert len(encoded) <= packet["ceiling"]

            screen = Screen(document)
            screen.properties["packet"]["#preserved_text"] = encoded.decode("utf-8")
            screen.properties["packet"]["#hud_subtitle_text_string"] = encoded.decode("utf-8")
            screen.run(decoders)
            props = screen.properties
            context = f"trial {trial}: {values}"
            wrench, oxygen = values["Wrench"] is not None, values["Oxygen"] is not None
            heap_size = len(encoded) - packet["fixed_size"] - 1
            for i in range(3):
                raw = values[f"Wrench.Rows[{i}].Label"] if wrench else None
                data = cut(raw or "", 12)
                assert text(props[f"row_{i}"]["#text"]) == LEAD + data, (i, props[f"row_{i}"]["#text"], context)
                assert props[f"row_{i}"]["#len"] == characters(data), context
                assert props[f"row_{i}"]["#bytes"] == len(data), context
                assert props[f"row_{i}"]["#code"] == (values[f"Wrench.Rows[{i}].Code"] if wrench else 0), context
                bar = values[f"Wrench.Rows[{i}].Bar"] if wrench else 0
                assert abs(props[f"row_{i}"]["#bar"] - bar / 1000.0) < 1e-9, context
            title_data = cut(values["Wrench.Title"] if wrench else "", 8)
            assert props["title"]["#text"] == LEAD + title_data + b" " * (8 - len(title_data)), context
            assert props["title"]["#tlen"] == characters(title_data), context
            assert props["title"]["#visible"] == wrench, context
            assert props["title"]["#heap"] == heap_size, context
            ox = props["ox"]
            assert ox["#heap"] == heap_size, context
            assert ox["#level"] == (values["Oxygen.Level"] if oxygen else 0), context
            assert ox["#mode"] == (values["Oxygen.Mode"] if oxygen else 0), context
            assert ox["#delta"] == (values["Oxygen.Delta"] if oxygen else 0) - 5, context
            assert ox["#bias"] == (values["Oxygen.Bias"] if oxygen else 0), context
            assert ox["#big"] == (values["Oxygen.Big"] if oxygen else 0), context
            assert ox["#present"] == (1 if oxygen else 0), context
            note = cut(values["Note"] or "", None)
            assert text(ox["#text"]) == LEAD + note, context
            assert ox["#note_len"] == characters(note) and ox["#note_bytes"] == len(note), context
            tag = cut(values["Tag"] or "", 4)
            assert ox["#tag"] == LEAD + tag + b" " * (4 - len(tag)), context

        # Latch: packets survive vanilla text; other headers, widths and plain text never copy.
        latch = controls(document)["packet"]
        binding = latch["bindings"][0]["binding_name"]
        visible_expression = latch["bindings"][1]["source_property_name"]
        preserved, visible = "", False
        first, _ = encode(packet, {"Note": "one", "Wrench": None, "Oxygen": None, "Tag": None})
        second, _ = encode(packet, {"Note": "two", "Wrench": None, "Oxygen": None, "Tag": None})
        stale = b"JSONUIC/10/99999/5:" + first[19:]
        narrow = first[:17] + b"4:" + first[19:]
        sequence = [first.decode(), "Hello", "", first.decode(), stale.decode(), narrow.decode(), "JSONUIC",
                    second.decode(), "Bye"]
        expected = [first, first, first, first, first, first, first, second, second]
        for subtitle, wanted in zip(sequence, expected):
            for _ in range(4):
                now = evaluate(visible_expression, lambda p: (subtitle if p == binding else preserved).encode())
                if now != visible:
                    visible = now
                    preserved = subtitle  # visibility_changed copy
            assert preserved.encode() == wanted, (subtitle, preserved)
            assert not visible

        # Bounded packets size A from the fixed part plus the heap capacity.
        small = compile_fixture(root, '''!language 10;
!export structure P { A: ConstantString<4>; B: ResizableString<10>; C: Radix<10>; }
!transport(Binding, "#hud_subtitle_text_string");
{"namespace":"s","root":{"type":"panel","controls":[{"h":{"type":"panel","controls":[!use P as p;]}}]}}
!emitlayout(p) to "layout.json";
''')
        assert small.returncode == 0, small.stderr
        bounded = json.loads((root / "layout.json").read_text(encoding="utf-8"))["instances"]["root/h/p"]["packet"]
        assert bounded["address_width"] == 2 and bounded["heap_capacity"] == 7 + 13
        assert bounded["fixed_size"] + bounded["heap_capacity"] + 1 < 100
        encoded, _ = encode(bounded, {"A": True, "A": "abcd", "B": "0123456789", "C": True, "C": 7})
        assert len(encoded) <= 99, encoded
    print("Packet transport tests passed")


if __name__ == "__main__":
    main()
