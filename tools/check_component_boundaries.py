#!/usr/bin/env python3
"""Fail-closed component boundary check for inkstick.

Parses every `modules/<name>/CMakeLists.txt`, `main/CMakeLists.txt`, and the
vendored `components/<name>/CMakeLists.txt` (INCLUDE_DIRS only), then verifies
that every quoted include in `modules/**` and `main/**` which resolves to a
component header obeys that component's declared dependencies:

  - another component's public `include/` header is allowed only when the
    dependency is declared in REQUIRES (public headers) or REQUIRES/PRIV_REQUIRES
    (implementation files / private headers);
  - another component's private header is never allowed;
  - declared module dependencies exist, are not duplicated, and are acyclic.

This runs inside `tests/host/run_tests.sh` so host tests fail before compiling
if a module relied on the shared `-I modules/*/include` flags but forgot to
declare the dependency in its component CMakeLists.txt.

No external Python packages are required.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
MODULES_DIR = ROOT / "modules"
COMPONENTS_DIR = ROOT / "components"
MAIN_DIR = ROOT / "main"

KEYWORDS = {
    "SRCS",
    "INCLUDE_DIRS",
    "PRIV_INCLUDE_DIRS",
    "REQUIRES",
    "PRIV_REQUIRES",
    "EMBED_FILES",
    "EMBED_TXTFILES",
    "LDFRAGMENTS",
    "KCONFIG",
    "KCONFIG_PROJBUILD",
}
SOURCE_SUFFIXES = {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp"}
INCLUDE_RE = re.compile(r'^\s*#\s*include\s*"([^"]+)"')


class Component:
    def __init__(self, name: str, directory: Path, kind: str, fields: dict[str, list[str]]):
        self.name = name
        self.dir = directory.resolve()
        self.kind = kind  # "module", "main", "vendored"
        self.requires = set(fields.get("REQUIRES", []))
        self.priv_requires = set(fields.get("PRIV_REQUIRES", []))
        self.public_include_dirs = [
            (self.dir / p).resolve()
            for p in fields.get("INCLUDE_DIRS", [])
            if not p.startswith("$")
        ]
        self.private_include_dirs = [
            self.dir,
            *[
                (self.dir / p).resolve()
                for p in fields.get("PRIV_INCLUDE_DIRS", [])
                if not p.startswith("$")
            ],
        ]
        self.public_headers = self._collect_public_headers()

    def _collect_public_headers(self) -> set[Path]:
        headers: set[Path] = set()
        for include_dir in self.public_include_dirs:
            if include_dir.is_dir():
                headers.update(
                    p.resolve() for p in include_dir.rglob("*") if p.is_file()
                )
        return headers

    def is_public_header(self, path: Path) -> bool:
        return path.resolve() in self.public_headers

    def source_files(self) -> list[Path]:
        files: list[Path] = []
        if not self.dir.is_dir():
            return files
        for p in sorted(self.dir.rglob("*")):
            if p.is_file() and p.suffix in SOURCE_SUFFIXES:
                files.append(p)
        return files


errors: list[str] = []


def fail(message: str) -> None:
    errors.append(message)


def strip_cmake_comments(text: str) -> str:
    return "\n".join(line.split("#", 1)[0] for line in text.splitlines())


def parse_cmake(path: Path) -> tuple[str, dict[str, list[str]]] | None:
    if not path.is_file():
        fail(f"{path.relative_to(ROOT)}: missing CMakeLists.txt")
        return None
    text = strip_cmake_comments(path.read_text(encoding="utf-8"))
    match = re.search(r"idf_component_register\s*\((.*?)\)", text, re.DOTALL)
    if not match:
        fail(f"{path.relative_to(ROOT)}: missing idf_component_register(...)")
        return None
    body = match.group(1)
    tokens = [
        token[1:-1] if token.startswith('"') and token.endswith('"') else token
        for token in re.findall(r'"[^"]*"|\S+', body)
    ]
    fields: dict[str, list[str]] = {}
    current: str | None = None
    for token in tokens:
        if token in KEYWORDS:
            current = token
            fields.setdefault(current, [])
        elif current is not None:
            fields[current].append(token)
    return path.parent.name, fields


def load_component(directory: Path, kind: str) -> Component | None:
    parsed = parse_cmake(directory / "CMakeLists.txt")
    if parsed is None:
        return None
    name, fields = parsed
    if name != directory.name:
        fail(
            f"{directory.relative_to(ROOT)}: component directory name {directory.name!r} "
            f"does not match parsed name {name!r}"
        )
    return Component(name, directory, kind, fields)


def load() -> tuple[dict[str, Component], dict[str, Component], Component | None]:
    modules: dict[str, Component] = {}
    vendored: dict[str, Component] = {}
    if MODULES_DIR.is_dir():
        for directory in sorted(MODULES_DIR.iterdir()):
            if not directory.is_dir() or not (directory / "CMakeLists.txt").is_file():
                continue
            comp = load_component(directory, "module")
            if comp is not None:
                modules[comp.name] = comp
    if COMPONENTS_DIR.is_dir():
        for directory in sorted(COMPONENTS_DIR.iterdir()):
            if not directory.is_dir() or not (directory / "CMakeLists.txt").is_file():
                continue
            comp = load_component(directory, "vendored")
            if comp is not None:
                vendored[comp.name] = comp
    main = load_component(MAIN_DIR, "main")
    return modules, vendored, main


def is_within(path: Path, directory: Path) -> bool:
    try:
        path.resolve().relative_to(directory.resolve())
        return True
    except ValueError:
        return False


def find_header(comp: Component, include: str, *, public_only: bool) -> Path | None:
    dirs = comp.public_include_dirs + ([] if public_only else comp.private_include_dirs)
    for directory in dirs:
        candidate = (directory / include).resolve()
        if candidate.is_file() and is_within(candidate, comp.dir):
            return candidate
    return None


def check_include(
    consumer: Component,
    file_path: Path,
    line_no: int,
    include: str,
    all_components: list[Component],
) -> None:
    rel_file = file_path.relative_to(ROOT)
    # Resolve within the including component first (quoted include searches the
    # file's own directory, then its declared include directories).
    relative_candidate = (file_path.parent / include).resolve()
    if relative_candidate.is_file() and is_within(relative_candidate, consumer.dir):
        return
    if find_header(consumer, include, public_only=False) is not None:
        return

    public_providers: list[Component] = []
    private_providers: list[Component] = []
    for other in all_components:
        if other.name == consumer.name:
            continue
        if find_header(other, include, public_only=True) is not None:
            public_providers.append(other)
        elif find_header(other, include, public_only=False) is not None:
            private_providers.append(other)

    if not public_providers and not private_providers:
        # System / ESP-IDF / managed-component / unknown header: covered by the
        # real IDF build, not by this local boundary check.
        return

    is_public_header = consumer.kind != "main" and consumer.is_public_header(file_path)
    allowed = set(consumer.requires)
    if not is_public_header:
        allowed |= consumer.priv_requires

    if public_providers:
        allowed_providers = [p for p in public_providers if p.name in allowed]
        if allowed_providers:
            return
        names = ", ".join(f"{p.name} ({p.kind})" for p in public_providers)
        if is_public_header:
            fail(
                f"{rel_file}:{line_no}: public header includes \"{include}\" from {names}, "
                f"but {consumer.name} does not declare it in REQUIRES "
                f"(public headers may only expose REQUIRES dependencies)"
            )
        else:
            fail(
                f"{rel_file}:{line_no}: includes \"{include}\" from {names}, "
                f"but {consumer.name} declares neither REQUIRES nor PRIV_REQUIRES for it"
            )
        return

    names = ", ".join(f"{p.name} ({p.kind})" for p in private_providers)
    fail(
        f"{rel_file}:{line_no}: includes private/non-public header \"{include}\" from {names}; "
        f"cross-component includes must use another component's public include/ header"
    )


def check_component_includes(
    consumer: Component, all_components: list[Component]
) -> None:
    for file_path in consumer.source_files():
        try:
            lines = file_path.read_text(encoding="utf-8").splitlines()
        except UnicodeDecodeError:
            continue
        for line_no, line in enumerate(lines, start=1):
            match = INCLUDE_RE.match(line)
            if match:
                check_include(consumer, file_path, line_no, match.group(1), all_components)


def check_declarations(modules: dict[str, Component]) -> None:
    module_names = set(modules)
    for name, comp in modules.items():
        both = comp.requires & comp.priv_requires
        if both:
            fail(
                f"modules/{name}/CMakeLists.txt: {sorted(both)} listed in both "
                "REQUIRES and PRIV_REQUIRES"
            )
        for dep in sorted(comp.requires | comp.priv_requires):
            if dep in module_names and dep == name:
                fail(f"modules/{name}/CMakeLists.txt: component depends on itself ({dep})")
        for include_dir in comp.public_include_dirs:
            if not include_dir.is_dir():
                fail(
                    f"modules/{name}/CMakeLists.txt: INCLUDE_DIRS entry "
                    f"{include_dir.relative_to(ROOT)} does not exist"
                )


def check_cycles(modules: dict[str, Component]) -> None:
    graph = {
        name: (comp.requires | comp.priv_requires) & set(modules)
        for name, comp in modules.items()
    }
    visiting: list[str] = []
    visited: set[str] = set()

    def visit(node: str) -> None:
        if node in visiting:
            cycle = " -> ".join(visiting[visiting.index(node) :] + [node])
            fail(f"component dependency cycle: {cycle}")
            return
        if node in visited:
            return
        visiting.append(node)
        for nxt in sorted(graph.get(node, ())):
            visit(nxt)
        visiting.pop()
        visited.add(node)

    for name in sorted(graph):
        visit(name)


def main() -> int:
    modules, vendored, main_comp = load()
    if not modules:
        fail("no self-developed components found under modules/")
    if main_comp is None:
        fail("main/CMakeLists.txt not parsed")
        return 1
    components = list(modules.values()) + list(vendored.values())
    all_components = components + [main_comp]

    check_declarations(modules)
    check_cycles(modules)
    for comp in modules.values():
        check_component_includes(comp, all_components)
    check_component_includes(main_comp, all_components)

    if errors:
        print("Component boundary check FAILED:", file=sys.stderr)
        for error in errors:
            print(f"  - {error}", file=sys.stderr)
        print(
            "Fix the component CMakeLists.txt REQUIRES/PRIV_REQUIRES declarations or "
            "include only another component's public include/ header.",
            file=sys.stderr,
        )
        return 1
    print(
        f"Component boundary check OK: {len(modules)} modules + main, "
        f"{len(vendored)} vendored components."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
