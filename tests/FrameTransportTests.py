"""Binding transport frames: encode from layout.json, decode by simulating the emitted bindings.

The simulator follows the native rules the transport relies on:
- '%.Ns' * text keeps the first N bytes; printf stops at NUL (frames never contain NUL).
- string + / - string results are reparsed: whole-integer text becomes a number.
- text - text removes every non-overlapping occurrence, left to right (confirmed in game).
"""
import json
import pathlib
import random
import re
import subprocess
import sys
import tempfile

COMPILER = sys.argv[1] if len(sys.argv) > 1 else None
LEAD = "\u00a7r".encode()

FIXTURE = r'''!language 9;
!enum Mode : Radix<3> { Off; Warm; Hot; }
!enum Signed : Radix<5> { Low; High = 4; }
!structure Row { Code: Radix<100>; Bar: Radix<1001> !transform(/1000.0); Label: ResizableString<12>; }
!structure Wrench { Background: Boolean; Rows: Array<Row, 3>; Title: ConstantString<8>; }
!structure Oxygen { Level: Radix<21>; Mode: Mode; Delta: Radix<11> !transform(-5); Bias: Signed; Big: Radix<2147483648>; }
!export structure HudFrame { Wrench: Wrench; Oxygen: Oxygen; Note: ResizableString; Tag: ConstantString<4>; }
!transport(Binding, "#hud_subtitle_text_string");
!compiler_assert(!validate(HudFrame));
{"namespace":"hud",
 !template<Instance<HudFrame> F> "wrench":{"type":"panel","controls":[
   !for i in range(3) {"row_${i}":{"type":"label","text":!ref(F.Wrench.Rows[i].Label),
       "property_bag":{"#code":!ref(F.Wrench.Rows[i].Code),"#bar":!ref(F.Wrench.Rows[i].Bar)}}},
   {"title":{"type":"label","text":!ref(F.Wrench.Title),"visible":!ref(F.Wrench.present)}}]},
 "root":{"type":"panel","controls":[!use HudFrame as frame; {"w@hud.wrench<frame>":{}},
   {"ox":{"type":"label","text":!ref(frame.Note),"property_bag":{"#level":!ref(frame.Oxygen.Level),
      "#mode":!ref(frame.Oxygen.Mode),"#delta":!ref(frame.Oxygen.Delta),"#bias":!ref(frame.Oxygen.Bias),
      "#big":!ref(frame.Oxygen.Big),"#present":!ref(frame.Oxygen.present),"#tag":!ref(frame.Tag)}}}]}}
!emitlayout(frame) to "layout.json";
'''

TOKEN = re.compile(r"\s*(?:(\d+\.\d+|\d+)|('(?:[^'])*')|([#$][A-Za-z_0-9]+)|(and|or|not|true|false)|(.))")


def tokenize(text):
    tokens, position = [], 0
    while position < len(text):
        match = TOKEN.match(text, position)
        if not match or match.end() == position:
            break
        position = match.end()
        number, string, name, word, other = match.groups()
        if number is not None:
            tokens.append(("num", float(number) if "." in number else int(number)))
        elif string is not None:
            tokens.append(("str", string[1:-1].encode()))
        elif name is not None:
            tokens.append(("name", name))
        elif word is not None:
            tokens.append(("word", word))
        elif other.strip():
            tokens.append(("op", other))
    return tokens


def reparse(value):
    if isinstance(value, bytes) and re.fullmatch(rb"-?\d+", value):
        return int(value)
    return value


def text(value):
    if isinstance(value, bytes):
        return value
    if isinstance(value, bool):
        return b"true" if value else b"false"
    if isinstance(value, float) and value.is_integer():
        value = int(value)
    return str(value).encode()


def binary(op, left, right):
    if op == "*":
        if isinstance(left, bytes):
            match = re.fullmatch(rb"%\.(\d+)s", left)
            assert match, ("unsupported format", left)
            return text(right).split(b"\0")[0][: int(match.group(1))]
        return left * right
    if op == "-":
        if isinstance(left, bytes) or isinstance(right, bytes):
            left, right = text(left), text(right)
            return reparse(left.replace(right, b"") if right else left)
        return left - right
    if op == "+":
        if isinstance(left, bytes) or isinstance(right, bytes):
            return reparse(text(left) + text(right))
        return left + right
    if op == "/":
        return left / right
    if op == "=":
        return left == right
    if op == "<":
        return left < right
    if op == ">":
        return left > right
    if op == "and":
        return bool(left) and bool(right)
    if op == "or":
        return bool(left) or bool(right)
    raise AssertionError(op)


PRECEDENCE = {"or": 1, "and": 2, "=": 3, "<": 3, ">": 3, "+": 4, "-": 4, "*": 5, "/": 5}


def evaluate(expression, lookup):
    tokens, position = tokenize(expression), 0

    def primary():
        nonlocal position
        kind, value = tokens[position]
        position += 1
        if (kind, value) == ("op", "("):
            result = parse(0)
            assert tokens[position] == ("op", ")"), expression
            position += 1
            return result
        if (kind, value) == ("word", "not"):
            return not parse(6)
        if kind == "word":
            return value == "true"
        if kind == "name":
            return lookup(value)
        return value

    def parse(minimum):
        nonlocal position
        left = primary()
        while position < len(tokens):
            kind, op = tokens[position]
            if kind not in ("op", "word") or op not in PRECEDENCE or PRECEDENCE[op] < minimum:
                break
            position += 1
            left = binary(op, left, parse(PRECEDENCE[op] + 1))
        return left

    result = parse(0)
    assert position == len(tokens), ("trailing tokens", expression)
    return result


def controls(node, found=None):
    found = {} if found is None else found
    if isinstance(node, dict):
        for key, value in node.items():
            if isinstance(value, dict) and ("bindings" in value or "property_bag" in value or "controls" in value):
                found[key.split("@")[0]] = value
            controls(value, found)
    elif isinstance(node, list):
        for item in node:
            controls(item, found)
    return found


class Screen:
    def __init__(self, document):
        self.document = document
        self.controls = controls(document)
        self.properties = {}
        for name, control in self.controls.items():
            self.properties[name] = dict(control.get("property_bag", {}))
            for key, value in control.items():
                if key.startswith("$"):
                    self.properties[name][key] = value
        # Definitions instantiated by a site inherit the site's variables.
        sites = document["root"]["controls"]
        if len(sites) == 1 and "holder" in sites[0]:  # language 10: the !use sits in a named owner
            sites = sites[0]["holder"]["controls"]
        for key, value in list(sites[1].items()):
            self.properties["wrench"] = {**self.properties.get("wrench", {}), **value}
            for name in ("row_0", "row_1", "row_2", "title"):
                self.properties[name] = {**value, **self.properties[name]}

    def value(self, control, name):
        props = self.properties[control]
        value = props.get(name, 0)
        if isinstance(value, str):
            if value.startswith("$") and value in props:
                return self.value(control, value)
            return value.encode()
        return value

    def run(self, names, rounds=40):
        for _ in range(rounds):
            changed = False
            for name in names:
                for binding in self.controls[name].get("bindings", []):
                    if binding.get("binding_type") != "view":
                        continue
                    source = binding.get("source_control_name", name)
                    if source.startswith("$"):
                        source = self.properties[name][source]
                    result = evaluate(binding["source_property_name"], lambda p, s=source, n=name:
                                      self.value(n, p) if p.startswith("$") else self.value(s, p))
                    target = binding["target_property_name"]
                    if self.properties[name].get(target) != result:
                        self.properties[name][target] = result
                        changed = True
            if not changed:
                return
        raise AssertionError("bindings do not settle")


def cut(raw, limit):
    data = raw.encode()
    if limit is None or len(data) <= limit:
        return data
    data = data[:limit]
    while data and (data[-1] & 0xC0) == 0x80:
        data = data[:-1]
    if data and data[-1] >= 0xC0:
        data = data[:-1]
    return data


def encode(layout, values):
    frame = layout["frame"]
    out = bytearray(frame["header"].encode())
    fields = frame["fields"]
    for section in frame["sections"]:
        present = values.get(section["name"]) is not None
        out += b"[" + (b"1" if present else b"0")
        for name, field in fields.items():
            if field["section"] != section["name"] or field["kind"] == "heap":
                continue
            assert len(out) == field["offset"], (name, len(out), field["offset"])
            value = values.get(name) if present else None
            if field["kind"] == "radix":
                out += str((value if value is not None else field["min"]) - field["min"]).zfill(field["width"]).encode()
            else:
                data = cut(value or "", field["bytes"])
                out += LEAD + data + b" " * (field["bytes"] - len(data))
        out += b"]"
        assert len(out) == section["end"]
    assert len(out) == frame["fixed_size"]
    width = frame["heap_length_width"]
    for name in frame["heap"]:
        value = values.get(name) if values.get(fields[name]["section"]) is not None else None
        if value is None:
            out += b"0" * width
        else:
            data = LEAD + cut(value, fields[name]["max_bytes"])
            out += str(len(data)).zfill(width).encode() + data
    assert b"\0" not in out
    return bytes(out)


def random_text(rng):
    pool = ["", "0", "123", "-5", "12abc", "é", "日本語", "§", "%.3s", "a b", "x" * 20, "🙂ok"]
    return rng.choice(pool) if rng.random() < 0.6 else "".join(
        rng.choice("abcXYZ019 é日§") for _ in range(rng.randint(0, 16)))


def main():
    with tempfile.TemporaryDirectory() as directory:
        root = pathlib.Path(directory)
        (root / "frame.jsonui").write_text(FIXTURE, encoding="utf-8")
        compiled = subprocess.run([COMPILER, str(root / "frame.jsonui"), "-o", str(root / "out.json")],
                                  capture_output=True, text=True, cwd=root)
        assert compiled.returncode == 0, compiled.stderr
        document = json.loads((root / "out.json").read_text(encoding="utf-8"))
        layout = json.loads((root / "layout.json").read_text(encoding="utf-8"))["instances"]["root/frame"]
        frame = layout["frame"]
        assert frame["header"].startswith("jsonuictv1:") and len(frame["header"]) == 17
        assert [s["name"] for s in frame["sections"]] == ["Wrench", "Oxygen", "Note", "Tag"]

        # A recompilation gives the same frame layout and hash.
        again = subprocess.run([COMPILER, str(root / "frame.jsonui"), "-o", str(root / "again.json")],
                               capture_output=True, text=True, cwd=root)
        assert again.returncode == 0
        assert json.loads((root / "layout.json").read_text(encoding="utf-8"))["instances"]["root/frame"] == layout

        rng = random.Random(9)
        decoders = ["frame", "wrench", "row_0", "row_1", "row_2", "title", "ox"]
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
            values["Note"] = random_text(rng)
            values["Tag"] = random_text(rng)
            encoded = encode(layout, values)
            assert len(encoded) <= frame["ceiling"]

            screen = Screen(document)
            screen.properties["__jx_frame_latch"]["#preserved_text"] = encoded.decode("utf-8")
            screen.run(decoders)
            props = screen.properties
            context = f"trial {trial}: {values}"
            wrench, oxygen = values["Wrench"] is not None, values["Oxygen"] is not None
            for i in range(3):
                label = values[f"Wrench.Rows[{i}].Label"]
                expected = LEAD + cut(label, 12) if wrench and label is not None else b""
                assert text(props[f"row_{i}"]["#text"]) == expected, (i, props[f"row_{i}"]["#text"], expected, context)
                assert props[f"row_{i}"]["#code"] == (values[f"Wrench.Rows[{i}].Code"] if wrench else 0), context
                bar = values[f"Wrench.Rows[{i}].Bar"] if wrench else 0
                assert abs(props[f"row_{i}"]["#bar"] - bar / 1000.0) < 1e-9, context
            title = cut(values["Wrench.Title"], 8) if wrench else b""
            assert props["title"]["#text"] == LEAD + title + b" " * (8 - len(title)), context
            assert props["title"]["#visible"] == wrench, context
            ox = props["ox"]
            assert ox["#level"] == (values["Oxygen.Level"] if oxygen else 0), context
            assert ox["#mode"] == (values["Oxygen.Mode"] if oxygen else 0), context
            assert ox["#delta"] == (values["Oxygen.Delta"] if oxygen else 0) - 5, context
            assert ox["#bias"] == (values["Oxygen.Bias"] if oxygen else 0), context
            assert ox["#big"] == (values["Oxygen.Big"] if oxygen else 0), context
            assert ox["#present"] == (1 if oxygen else 0), context
            note = LEAD + cut(values["Note"], None) if values["Note"] is not None else b""
            assert text(ox["#text"]) == note, context
            tag = cut(values["Tag"], 4) if values["Tag"] is not None else b""
            assert ox["#tag"] == LEAD + tag + b" " * (4 - len(tag)), context

        # Latch: frames are kept across vanilla text; other headers and plain text never copy.
        latch = controls(document)["__jx_frame_latch"]
        binding = latch["bindings"][0]["binding_name"]
        visible_expression = latch["bindings"][2]["source_property_name"]
        preserved = ""
        visible = False
        first = encode(layout, {"Note": True, "Note": "one", "Wrench": None, "Oxygen": None, "Tag": None})
        second = encode(layout, {"Note": "two", "Wrench": None, "Oxygen": None, "Tag": None})
        stale = b"jsonuictv1:99999:" + first[17:]
        sequence = [first.decode(), "Hello", "", first.decode(), stale.decode(), "jsonuictv", second.decode(), "Bye"]
        expected = [first, first, first, first, first, first, second, second]
        for subtitle, wanted in zip(sequence, expected):
            for _ in range(4):
                now = evaluate(visible_expression, lambda p: (subtitle if p == binding else preserved).encode())
                if now != visible:
                    visible = now
                    preserved = subtitle  # visibility_changed copy
            assert preserved.encode() == wanted, (subtitle, preserved)
            assert not visible
    print("Frame transport tests passed")


if __name__ == "__main__":
    main()
