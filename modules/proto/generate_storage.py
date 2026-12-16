"""Regenerate or check storage JNI headers from the Java project's proto source root."""

import argparse
from pathlib import Path
import re
import subprocess
import tempfile


def check_tags(source: Path, header: str) -> None:
    # The plugin drops field numbers. Compare the flat storage schema against the actual
    # reflection list so even a tag-only edit cannot silently change one side of JNI.
    text = re.sub(r"//[^\n]*|/\*.*?\*/", "", source.read_text(encoding="utf-8"), flags=re.S)
    messages = dict(re.findall(r"\bmessage\s+(\w+)\s*\{([^{}]*)\}", text))
    reflected = dict(re.findall(r"YLT_REFL\((\w+),\s*([^)]+)\)", header))
    if not messages or messages.keys() != reflected.keys() or len(messages) != len(re.findall(r"\bmessage\s+\w+", text)):
        raise ValueError(f"{source.name}: expected one reflected struct per flat message")
    for name, body in messages.items():
        fields = re.findall(r"\b(\w+)\s*=\s*(\d+)\s*(?:\[[^]]*\]\s*)?;", body)
        expected = [(field.strip(), str(i)) for i, field in enumerate(reflected[name].split(","), 1)]
        if fields != expected:
            raise ValueError(f"{source.name}: {name} must use consecutive tags in reflection order: {expected}")


def render(path: Path) -> dict[str, str]:
    # proto_to_struct emits a dotted C++ namespace and uninitialized scalars.
    text = path.read_text(encoding="utf-8")
    if "namespace ysm.storage {" not in text:
        raise ValueError(f"Unexpected package in {path.name}")
    text = text.replace("namespace ysm.storage {", "namespace ysm::proto::storage {").expandtabs(4)
    text = re.sub(r">(\w+);", r"> \1;", text)
    # Storage and SQLite use the same codes without depending on the message codec.
    enums = re.findall(r"enum class (\w+) \{([^}]*)\};", text)
    if not enums:
        raise ValueError(f"No storage enums in {path.name}")
    title = f"// Generated from storage/{path.stem}.\n"
    codes = title + "#pragma once\n#include <cstdint>\n\nnamespace ysm::proto::storage {\n\n"
    scalars = ["u?int(?:32|64)_t", "bool", "float", "double"]
    for name, body in enums:
        codes += f"enum class {name} : std::int32_t {{{body}}};\n\n"
        scalars.append(name)
    enum_file = path.stem + ".enums.h"
    text = re.sub(r"enum class \w+ \{[^}]*\};\s*", "", text)
    text = text.replace("#pragma once", f"#pragma once\n#include <proto/storage/{enum_file}>")
    text = re.sub(r"^(    (?:" + "|".join(scalars) + r") \w+);", r"\1{};", text, flags=re.M)
    return {enum_file: codes + "}\n", path.name: title + text.rstrip() + "\n"}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("proto_root", type=Path)
    parser.add_argument("--protoc", default="protoc")
    parser.add_argument("--plugin", default="proto_to_struct")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    root = args.proto_root.resolve()
    sources = sorted((root / "storage").glob("*.proto"))
    if not sources:
        parser.error("Expected storage/*.proto under proto_root")
    target = Path(__file__).resolve().parent / "include/proto/storage"
    if not args.check:
        target.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as temp:
        subprocess.run([args.protoc, f"--plugin=protoc-gen-struct={args.plugin}",
                        f"--proto_path={root}", f"--struct_out={temp}",
                        *(p.relative_to(root).as_posix() for p in sources)], check=True)
        for source in sources:
            name = source.name + ".h"
            outputs = render(Path(temp) / "storage" / name)
            check_tags(source, outputs[name])
            for filename, content in outputs.items():
                header = target / filename
                if args.check:
                    if not header.exists() or header.read_text(encoding="utf-8") != content:
                        raise SystemExit(f"Stale generated header: {header}")
                else:
                    header.write_bytes(content.encode("utf-8"))


if __name__ == "__main__":
    main()
