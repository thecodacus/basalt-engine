#!/usr/bin/env python3
"""Regenerates Tests/Data/Fuzz/ (docs/design/13-Testing.md section 13.3.1).

The corpus is 200 scene files, each a valid `.scene` document that has been
mutated in ways a truncated download, a hand edit, a format change or a
malicious writer can produce. Loading every one of them must either succeed
or return an error; it must never crash. "Serialization: fuzz corpus never
crashes" replays them, and the nightly SceneFuzzer target seeds itself from
the same directory (02-RepoAndBuild.md section 2.2.8).

Determinism is the whole point: seed 1234 and a fixed mutation set make the
corpus reproducible, so a file that fails in CI can be regenerated locally
and diffed. Run it with no arguments from anywhere; it writes into the
repository next to this script.

NOTE (M10): the JSON-RPC half of the corpus, Fuzz/Rpc/, needs the RPC request
parser, so it is generated with the agent-control milestone.
"""

from __future__ import annotations

import json
import random
import sys
from pathlib import Path

SEED = 1234
FILE_COUNT = 200
OUTPUT_DIR = Path(__file__).resolve().parent.parent / "Tests" / "Data" / "Fuzz" / "Scenes"

# --- base documents -------------------------------------------------------
# The mutations start from documents this engine can actually load, so that a
# corpus file which does load is a real scene and not an empty shell.

MINIMAL = {
    "Format": "Scene",
    "Version": 1,
    "Name": "FuzzMinimal",
    "Entities": [
        {
            "ID": "0000000000000001",
            "Name": "Root",
            "Components": {"Transform": {"Translation": [0.0, 1.0, 0.0], "Rotation": [0.0, 0.0, 0.0, 1.0], "Scale": [1.0, 1.0, 1.0]}},
        }
    ],
}

HIERARCHY = {
    "Format": "Scene",
    "Version": 1,
    "Name": "FuzzHierarchy",
    "Entities": [
        {"ID": "0a00000000000001", "Name": "Root", "Components": {"Transform": {"Translation": [1.0, 2.0, 3.0]}}},
        {
            "ID": "0a00000000000002",
            "Name": "Child",
            "Parent": "0a00000000000001",
            "Components": {
                "Camera": {"Projection": "Perspective", "FieldOfView": 60.0, "Primary": True},
                "Transform": {"Translation": [0.0, 0.0, -5.0]},
            },
        },
        {
            "ID": "0a00000000000003",
            "Name": "Grandchild",
            "Parent": "0a00000000000002",
            "Active": False,
            "Components": {
                "DirectionalLight": {"Color": [1.0, 0.9, 0.8], "Intensity": 5.0},
                "Tag": {"Tag": "Sun"},
            },
        },
    ],
}

# Every registered component name, with values that are plausible but not
# always well typed; the point is breadth, not validity.
WIDE = {
    "Format": "Scene",
    "Version": 1,
    "Name": "FuzzWide",
    "Entities": [
        {
            "ID": "0b00000000000001",
            "Name": "Wide",
            "Components": {
                "Camera": {"FieldOfView": 70.0, "NearClip": 0.2, "FarClip": 500.0, "ClearColor": [0.1, 0.2, 0.3, 1.0]},
                "PostProcess": {},
                "Mesh": {},
                "DirectionalLight": {"Intensity": 3.0},
                "PointLight": {"Range": 10.0},
                "SpotLight": {"InnerConeAngle": 20.0},
                "SkyLight": {},
                "RigidBody": {},
                "BoxCollider": {},
                "SphereCollider": {"Radius": 0.5},
                "CapsuleCollider": {},
                "MeshCollider": {},
                "CharacterController": {},
                "Script": {},
                "AudioSource": {},
                "AudioListener": {},
                "Text": {},
                "Prefab": {},
                "Inactive": {},
                "WorldTransform": {},
                "Relationship": {},
                "ID": {},
                "Name": {},
            },
        }
    ],
}

BASE_DOCUMENTS = [MINIMAL, HIERARCHY, WIDE]

# --- mutation vocabulary --------------------------------------------------

WEIRD_STRINGS = [
    "",
    "x",
    "null",
    "true",
    "\u0000",
    "\n",
    "a" * 512,
    "0000000000000000",
    "zz0000000000000",
    "12345",
    "../../etc/passwd",
    "{'single': 'quotes'}",
]

WEIRD_NUMBERS = [0, -1, 1e308, -1e308, 1e-308, 0.000001, 2**31, -(2**31) - 1, 123456789012345678901234567890, 3.14159]

WEIRD_VALUES = [None, True, False, 0, 1, -1, 1.5, "", "x", [], {}, [1, 2, 3], {"Nested": {"Deep": [1]}}, ["a", "b"]]


def walk_paths(node, path=()):
    """Every path in a JSON tree, including the paths inside arrays."""
    yield path
    if isinstance(node, dict):
        for key, value in node.items():
            yield from walk_paths(value, path + (key,))
    elif isinstance(node, list):
        for index, value in enumerate(node):
            yield from walk_paths(value, path + (index,))


def get_at(root, path):
    node = root
    for step in path:
        try:
            node = node[step]
        except (KeyError, IndexError, TypeError):
            return None
    return node


def set_at(root, path, value):
    if not path:
        return value
    node = root
    for step in path[:-1]:
        try:
            node = node[step]
        except (KeyError, IndexError, TypeError):
            return root
    try:
        node[path[-1]] = value
    except (KeyError, IndexError, TypeError):
        pass
    return root


def pop_at(root, path):
    if not path:
        return None
    node = root
    for step in path[:-1]:
        try:
            node = node[step]
        except (KeyError, IndexError, TypeError):
            return root
    try:
        del node[path[-1]]
    except (KeyError, IndexError, TypeError):
        pass
    return root


# --- mutations ------------------------------------------------------------


def mutate_value(rng, document):
    """Replace one value with something of the wrong shape."""
    paths = [path for path in walk_paths(document) if path]
    if not paths:
        return document
    path = rng.choice(paths)
    return set_at(document, path, rng.choice(WEIRD_VALUES))


def mutate_delete(rng, document):
    """Drop one key; a loader has to survive a missing field."""
    paths = [path for path in walk_paths(document) if len(path) > 1]
    if not paths:
        return document
    return pop_at(document, rng.choice(paths))


def mutate_rename(rng, document):
    """Rename one key to something the build does not know."""
    entities = document.get("Entities")
    if not isinstance(entities, list) or not entities:
        return mutate_value(rng, document)
    entity = rng.choice(entities)
    if not isinstance(entity, dict):
        return document
    components = entity.get("Components")
    if isinstance(components, dict) and components:
        key = rng.choice(list(components))
        components[rng.choice(["Future" + key, key.lower(), key.upper(), key + "2"])] = components.pop(key)
        return document
    return mutate_value(rng, document)


def mutate_duplicate_entity(rng, document):
    """Repeat an entity, so IDs collide and the loader has to cope."""
    entities = document.get("Entities")
    if not isinstance(entities, list) or not entities:
        return document
    entities.append(json.loads(json.dumps(rng.choice(entities))))
    return document


def mutate_truncate_text(rng, text):
    """Cut the document off mid-token, as a truncated download does."""
    if len(text) < 8:
        return text
    return text[: rng.randint(1, len(text) - 1)]


def mutate_corrupt_byte(rng, text):
    """Flip one character, which usually breaks the JSON syntax."""
    if not text:
        return text
    position = rng.randrange(len(text))
    replacement = rng.choice(["{", "}", "[", "]", ",", ":", '"', "\\", "\x01", " "])
    return text[:position] + replacement + text[position + 1 :]


def mutate_version(rng, document):
    """An unknown, missing or nonsensical version."""
    choice = rng.randrange(4)
    if choice == 0:
        document["Version"] = rng.choice([0, -1, 2, 99, "1", None, 1.5, True])
    elif choice == 1:
        document.pop("Version", None)
    elif choice == 2:
        document["Format"] = rng.choice(["Scene2", "", 1, None, "scene"])
    else:
        document.pop("Format", None)
    return document


def mutate_entities_shape(rng, document):
    """The Entities array itself is wrong."""
    document["Entities"] = rng.choice([None, {}, 0, "", "not an array", [None], [[]], [1], ["x"], True])
    return document


def mutate_uuid(rng, document):
    """An ID or Parent that is not a UUID the loader can use."""
    entities = document.get("Entities")
    if not isinstance(entities, list) or not entities:
        return mutate_value(rng, document)
    entity = rng.choice(entities)
    if not isinstance(entity, dict):
        return document
    key = rng.choice(["ID", "Parent"])
    entity[key] = rng.choice(WEIRD_STRINGS) if key != "Parent" else rng.choice(WEIRD_STRINGS + [None, 5])
    return document


def mutate_unknown_component(rng, document):
    """A component or field from a build that knows more."""
    entities = document.get("Entities")
    if not isinstance(entities, list) or not entities:
        return document
    entity = rng.choice(entities)
    if not isinstance(entity, dict) or not isinstance(entity.get("Components"), dict):
        return document
    entity["Components"][rng.choice(["FutureThing", "Transform2", "Camera.", "", "Mesh.Collider"])] = rng.choice(
        WEIRD_VALUES + [{"Foo": 1}, {"Bar": [True, "baz"]}]
    )
    return document


STRUCTURAL_MUTATIONS = [
    mutate_value,
    mutate_delete,
    mutate_rename,
    mutate_duplicate_entity,
    mutate_version,
    mutate_entities_shape,
    mutate_uuid,
    mutate_unknown_component,
]

TEXT_MUTATIONS = [mutate_truncate_text, mutate_corrupt_byte]


def generate(rng):
    """One corpus file's text."""
    document = json.loads(json.dumps(rng.choice(BASE_DOCUMENTS)))

    # Structure first, then optionally break the syntax on the way out.
    for _ in range(rng.randint(1, 4)):
        document = rng.choice(STRUCTURAL_MUTATIONS)(rng, document)

    # A document with nothing left in it is still a document worth loading.
    if rng.random() < 0.1:
        document = rng.choice([{}, {"Format": "Scene"}, {"Entities": []}, []])

    try:
        text = json.dumps(document, indent=rng.choice([None, 2]))
    except (TypeError, ValueError):
        return "{}"

    for _ in range(rng.randint(0, 2)):
        text = rng.choice(TEXT_MUTATIONS)(rng, text)
    return text


def main() -> int:
    rng = random.Random(SEED)
    OUTPUT_DIR.mkdir(parents=True, exist_ok=True)

    # Replacing the directory keeps a regeneration from leaving files of an
    # older corpus behind, which would silently change the file count.
    for existing in sorted(OUTPUT_DIR.glob("*.scene")):
        existing.unlink()

    for index in range(FILE_COUNT):
        path = OUTPUT_DIR / f"Fuzz_{index:03d}.scene"
        path.write_text(generate(rng) + "\n", encoding="utf-8", errors="replace")

    written = len(list(OUTPUT_DIR.glob("*.scene")))
    print(f"wrote {written} fuzz scenes to {OUTPUT_DIR} (seed {SEED})")
    return 0 if written == FILE_COUNT else 1


if __name__ == "__main__":
    sys.exit(main())