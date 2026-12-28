#!/usr/bin/env python3
"""Offline regression tests for the DP function-point file to schema header extractor."""

import contextlib
import importlib.util
import io
import json
import os
from pathlib import Path
import re
import sys
import tempfile
import unittest


sys.dont_write_bytecode = True

SCRIPT = Path(__file__).with_name("extract_dp_schema.py")
DEFAULT_OUTPUT = "ble_only_product_schema.h"

# Two DPs of a real product DP function-point file, as quoted in the extraction guide.
EXPORT = {
    "Pro_Key": "product_id_1",
    "Dp_Data": [
        {"attr": 0, "code": "switch", "defaultValue": "", "desc": "", "editPermission": False,
         "extContent": "", "iconname": "icon-dp_power2", "id": 1, "mode": "rw", "name": "开关",
         "property": {"type": "bool"}, "subType": "bool", "type": "obj"},
        {"attr": 512, "code": "battery_percentage", "defaultValue": "", "desc": "",
         "editPermission": False, "extContent": "", "iconname": "icon-dp_battery", "id": 2,
         "mode": "ro", "name": "电量",
         "property": {"max": 100, "min": 0, "scale": 0, "step": 1, "type": "value"},
         "subType": "value", "type": "obj"},
    ],
}
EXTRACTED = [
    {"id": 1, "mode": "rw", "type": "obj", "property": {"type": "bool"}},
    {"id": 2, "mode": "ro", "type": "obj",
     "property": {"type": "value", "min": 0, "max": 100, "scale": 0, "step": 1}},
]


def load_tool():
    spec = importlib.util.spec_from_file_location("extract_dp_schema", SCRIPT)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def run_tool(argv, export=EXPORT):
    """Run the tool on an export; return (standard output, standard error, header file)."""
    out, err = io.StringIO(), io.StringIO()
    with tempfile.TemporaryDirectory() as directory:
        path = Path(directory) / "export.json"
        path.write_text(json.dumps(export), encoding="utf-8")
        target = Path(directory) / "schema.h"
        argv = [str(path)] + argv + [str(target)]
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            load_tool().main(argv)
        text = target.read_text(encoding="utf-8")
    return out.getvalue(), err.getvalue(), text


def schema_of(header):
    """Decode the concatenated string literals of the generated array into a schema."""
    body = header.split("static const char", 1)[1].split("[] =", 1)[1]
    # Adjacent string literals concatenate; a comma between them would not compile.
    return json.loads("".join(json.loads(quoted)
                              for quoted in re.findall(r'^\s*(".*")\s*;?$', body, flags=re.M)))


class TypeSpecTest(unittest.TestCase):
    def setUp(self):
        self.type_spec = load_tool().type_spec

    def test_keys_each_type_keeps(self):
        full = {"type": "value", "min": 1, "max": 9, "scale": 0, "step": 2, "maxlen": 5,
                "range": ["a"], "maxSize": 3, "unitName": "s", "unit": "%", "extra": 0}
        cases = {
            "bool": {"type": "bool"},
            "enum": {"type": "enum", "range": ["a"]},
            "value": {"type": "value", "min": 1, "max": 9, "scale": 0, "step": 2},
            "string": {"type": "string", "maxlen": 5},
            "bitmap": {"type": "bitmap", "maxlen": 5},
        }
        for data_type, expected in cases.items():
            with self.subTest(data_type=data_type):
                self.assertEqual(self.type_spec(dict(full, type=data_type)), expected)

    def test_absent_optional_keys_are_not_output(self):
        self.assertEqual(self.type_spec({"type": "value", "min": 1}), {"type": "value", "min": 1})

    def test_types_without_a_definition(self):
        for data_type in ("raw", "file", "float", "long", "weather",
                          "double", "date", "array", "struct", "complex"):
            with self.subTest(data_type=data_type):
                self.assertIsNone(self.type_spec({"type": data_type, "maxlen": 4}, data_type))

    def test_keys_come_from_the_file_not_the_data_type(self):
        # The data type may come from subType, optional keys stay absent, and
        # "type" is always written because the SDK reads it from the property.
        self.assertEqual(self.type_spec({"maxlen": 4}, "string"), {"type": "string", "maxlen": 4})
        self.assertIsNone(self.type_spec({"maxlen": 4}, "raw"))


class ExtractTest(unittest.TestCase):
    def test_guide_example(self):
        self.assertEqual(load_tool().extract(EXPORT), EXTRACTED)

    def test_advanced_fields_are_copied_only_when_configured(self):
        dp = dict(EXPORT["Dp_Data"][0], id=6, passive=None, trigger=None, route=1, canTrigger=True)
        del dp["property"]
        dp["subType"] = "raw"
        dp["type"] = "raw"
        self.assertEqual(load_tool().extract_dp(dp),
                         {"id": 6, "mode": "rw", "type": "raw", "route": 1})
        dp.update(passive=False, trigger="dp")
        self.assertEqual(load_tool().extract_dp(dp),
                         {"id": 6, "mode": "rw", "type": "raw", "passive": False, "trigger": "dp",
                          "route": 1})

    def test_dps_the_sdk_rejects_are_skipped(self):
        double = dict(EXPORT["Dp_Data"][0], id=9)
        double["property"] = {"type": "double", "min": 0, "max": 9, "step": 1}
        file_dp = dict(EXPORT["Dp_Data"][0], id=10, type="file")
        bare_obj = {key: value for key, value in EXPORT["Dp_Data"][0].items()
                    if key != "property"}
        export = {"Dp_Data": [double, file_dp, bare_obj, EXPORT["Dp_Data"][1]]}
        self.assertEqual(load_tool().extract(export), [EXTRACTED[1]])

    def test_raw_dp_is_kept_without_a_property(self):
        raw = dict(EXPORT["Dp_Data"][0], id=11, type="raw",
                   property={"type": "bool"})
        self.assertEqual(load_tool().extract({"Dp_Data": [raw]}),
                         [{"id": 11, "mode": "rw", "type": "raw"}])

    def test_property_without_a_type_takes_it_from_subtype(self):
        # A property that names its data type only through subType must still
        # be written with a "type": the SDK validator rejects it otherwise.
        dp = dict(EXPORT["Dp_Data"][0], id=7, property={"maxlen": 4}, subType="string")
        self.assertEqual(load_tool().extract_dp(dp),
                         {"id": 7, "mode": "rw", "type": "obj", "property": {"type": "string", "maxlen": 4}})
        _, err, header = run_tool([], {"Dp_Data": [dp, EXPORT["Dp_Data"][1]]})
        self.assertEqual(err, "")
        for entry in schema_of(header):
            self.assertIn("type", entry["property"])

    def test_export_with_no_supported_dp_is_rejected(self):
        double = dict(EXPORT["Dp_Data"][0], property={"type": "double"})
        with self.assertRaises(SystemExit):
            load_tool().extract({"Dp_Data": [double]})

    def test_export_without_dps_is_rejected(self):
        with self.assertRaises(SystemExit):
            load_tool().extract({"Pro_Key": "product_id_1", "Dp_Data": []})
        with self.assertRaises(SystemExit):
            load_tool().extract(["not", "an", "export"])


class HeaderTest(unittest.TestCase):
    def test_default_header_round_trips(self):
        out, err, header = run_tool([])
        self.assertTrue(out.startswith("wrote ") and out.endswith("/schema.h\n"))
        self.assertEqual(err, "")
        self.assertEqual(schema_of(header), EXTRACTED)
        self.assertIn("#ifndef BLE_ONLY_PRODUCT_SCHEMA_H\n#define BLE_ONLY_PRODUCT_SCHEMA_H\n", header)
        self.assertIn('static const char BLE_ONLY_PRODUCT_SCHEMA[] =\n    "["\n', header)
        self.assertIn('    "]";\n', header)
        self.assertEqual(len(re.findall(r'^\s+"\{', header, flags=re.M)), len(EXTRACTED))
        self.assertTrue(header.endswith("    \"]\";\n\n#endif /* BLE_ONLY_PRODUCT_SCHEMA_H */\n"))

    def test_name_selects_the_array_and_its_guard(self):
        _, _, header = run_tool(["--name", "TOY_SCHEMA"])
        self.assertIn("static const char TOY_SCHEMA[] =", header)
        self.assertIn("#ifndef TOY_SCHEMA_H\n", header)
        self.assertIn("#endif /* TOY_SCHEMA_H */", header)
        self.assertEqual(schema_of(header), EXTRACTED)

    def test_default_output_name_is_used(self):
        with tempfile.TemporaryDirectory() as directory:
            export = Path(directory) / "export.json"
            export.write_text(json.dumps(EXPORT), encoding="utf-8")
            cwd = os.getcwd()
            os.chdir(directory)
            try:
                out = io.StringIO()
                with contextlib.redirect_stdout(out):
                    load_tool().main([str(export)])
            finally:
                os.chdir(cwd)
            self.assertEqual(out.getvalue(), f"wrote {DEFAULT_OUTPUT}\n")
            header = (Path(directory) / DEFAULT_OUTPUT).read_text(encoding="utf-8")
        self.assertEqual(schema_of(header), EXTRACTED)
        self.assertIn("static const char BLE_ONLY_PRODUCT_SCHEMA[] =", header)

    def test_existing_file_is_not_replaced(self):
        with tempfile.TemporaryDirectory() as directory:
            export = Path(directory) / "export.json"
            export.write_text(json.dumps(EXPORT), encoding="utf-8")
            target = Path(directory) / "schema.h"
            target.write_text("keep me\n", encoding="utf-8")
            with self.assertRaises(SystemExit) as raised:
                load_tool().main([str(export), str(target)])
            self.assertIn(f"{target} already exists; choose another file name", raised.exception.code)
            self.assertIn("example: python3 tools/extract_dp_schema.py <downloaded.json> [<schema.h>]",
                          raised.exception.code)
            self.assertEqual(target.read_text(encoding="utf-8"), "keep me\n")

    def test_quotes_backslashes_and_non_ascii_survive_the_c_string(self):
        module = load_tool()
        entry = {"id": 9, "mode": "rw", "type": "obj",
                 "property": {"type": "enum", "range": ['say "hi"', "a\\b", "低"]}}
        header = module.render([entry], "X_SCHEMA")
        self.assertIn("低".encode("utf-8"), header.encode("utf-8"))
        self.assertNotIn("\\u", header)
        self.assertEqual(schema_of(header), [entry])

    def test_invalid_name_is_rejected(self):
        with self.assertRaises(SystemExit):
            run_tool(["--name", "9-schema"])

    def test_unsupported_type_is_kept_without_a_warning(self):
        bitmap = dict(EXPORT["Dp_Data"][0], id=104, subType="bitmap")
        bitmap["property"] = {"type": "bitmap", "maxlen": 1}
        export = {"Dp_Data": [bitmap, EXPORT["Dp_Data"][1]]}
        _, err, written = run_tool([], export)
        self.assertEqual(err, "")
        self.assertEqual(schema_of(written), [
            {"id": 104, "mode": "rw", "type": "obj", "property": {"type": "bitmap", "maxlen": 1}},
            EXTRACTED[1]])


if __name__ == "__main__":
    unittest.main()
