"""Synchronize the checkout's dependency recipes with its Conan cache."""

import hashlib
import json
import os
from pathlib import Path
import stat
from tempfile import NamedTemporaryFile

from conan.api.model import ListPattern, RecipeReference
from conan.api.output import ConanOutput
from conan.cli.command import conan_command
from conan.errors import ConanException


STATE_VERSION = 1
USER = "ysm"
CHANNEL = "stable"


def raise_walk_error(error):
    raise error


def recipe_fingerprint(directory):
    entries = {}
    for folder, dirs, files in os.walk(directory, onerror=raise_walk_error):
        dirs[:] = [name for name in dirs if name not in {"__pycache__", ".git"}]
        folder = Path(folder)
        paths = [folder / name for name in files if name not in {".DS_Store", ".git"}]
        paths.extend(folder / name for name in dirs if (folder / name).is_symlink())
        for path in paths:
            mode = path.lstat().st_mode
            if stat.S_ISLNK(mode):
                kind, contents = b"L", os.fsencode(os.readlink(path))
            elif stat.S_ISREG(mode):
                kind, contents = b"F", path.read_bytes()
            else:
                continue
            entries[path.relative_to(directory).as_posix()] = kind + hashlib.sha256(contents).digest()

    digest = hashlib.sha256()
    for path, entry in sorted(entries.items()):
        # The fixed-size file digest keeps the record boundary independent of file contents.
        digest.update(os.fsencode(path) + b"\0" + entry)
    return digest.hexdigest()


def read_state(path):
    try:
        state = json.loads(path.read_text(encoding="utf-8"))
    except (FileNotFoundError, ValueError):
        return {}
    if not isinstance(state, dict) or state.get("version") != STATE_VERSION:
        return {}
    recipes = state.get("recipes")
    if not isinstance(recipes, dict) or not all(
        isinstance(entry, dict)
        and all(isinstance(entry.get(key), str) and entry[key] for key in ("fingerprint", "reference", "revision"))
        for entry in recipes.values()
    ):
        return {}
    return recipes


def write_state(path, recipes):
    output = NamedTemporaryFile(mode="w", encoding="utf-8", dir=path.parent,
                                prefix=path.name + ".", delete=False)
    temporary = Path(output.name)
    try:
        with output:
            json.dump({"version": STATE_VERSION, "recipes": recipes}, output, indent=2)
            output.write("\n")
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def has_export(conan_api, reference):
    try:
        folder = conan_api.cache.export_path(reference)
    except ConanException:
        return False
    return (Path(folder) / "conanfile.py").is_file()


@conan_command(group="YSM")
def ysm_sync(conan_api, parser, *args):
    """Export missing or changed dependency recipes for a YSM checkout."""
    parser.add_argument("root", type=Path, help="YSM checkout root")
    root = parser.parse_args(*args).root.resolve()
    base = root / "conan/base-recipe"
    dependencies = root / "third-party"
    if not (base / "conanfile.py").is_file():
        raise ConanException(f"Missing YSM base recipe in {base}")
    if not dependencies.is_dir():
        raise ConanException(f"Missing YSM recipe directory: {dependencies}")
    children = sorted(path for path in dependencies.iterdir() if (path / "conanfile.py").is_file())
    if not children:
        raise ConanException(f"No YSM dependency recipes in {dependencies}")

    state_path = Path(conan_api.home_folder) / ".ysm-recipe-sync.json"
    previous = read_state(state_path)
    cached = conan_api.list.select(ListPattern(f"*/*@{USER}/{CHANNEL}", rrev="latest")).serialize()
    current = {}
    base_exported = False
    exported = 0
    for directory in [base, *children]:
        key = directory.relative_to(root).as_posix()
        fingerprint = recipe_fingerprint(directory)
        entry = previous.get(key)
        if not base_exported and entry and entry["fingerprint"] == fingerprint:
            reference, revision = entry["reference"], entry["revision"]
            if revision in cached.get(reference, {}).get("revisions", {}):
                if has_export(conan_api, RecipeReference.loads(f"{reference}#{revision}")):
                    current[key] = entry
                    continue

        reference, _ = conan_api.export.export(str(directory / "conanfile.py"),
                                               user=USER, channel=CHANNEL, remotes=[])
        latest = conan_api.list.latest_recipe_revision(RecipeReference.loads(str(reference)))
        if latest is None or latest.revision != reference.revision:
            raise ConanException(f"Exported {reference.repr_notime()}, but it is not the latest cached revision")
        if not has_export(conan_api, reference):
            raise ConanException(
                f"Cached export for {reference.repr_notime()} is incomplete after export. "
                "Remove that recipe revision from this cache with 'conan remove' and retry."
            )
        current[key] = {"fingerprint": fingerprint, "reference": str(reference), "revision": reference.revision}
        exported += 1
        if directory == base:
            base_exported = True

    if len({entry["reference"] for entry in current.values()}) != len(current):
        raise ConanException("Multiple YSM recipe directories export the same Conan reference")
    if current != previous:
        write_state(state_path, current)
    ConanOutput().info(f"YSM recipes: {exported} exported, {len(current) - exported} up to date.")
