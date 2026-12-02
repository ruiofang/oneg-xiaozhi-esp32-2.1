"""Remove default-only definitions from the generated Xiaozhi IDE menu."""

import json
from pathlib import Path
import sys


def filter_menus(path: Path) -> None:
    menus = json.loads(path.read_text(encoding="utf-8"))
    assistant = next((menu for menu in menus if menu["id"] == "xiaozhi-assistant"), None)
    if assistant is None:
        return

    children = assistant["children"]
    visible_entries = [node for node in children if node.get("title") or node["children"]]
    if visible_entries == children:
        return

    assistant["children"] = visible_entries
    temporary = path.with_suffix(".json.tmp")
    temporary.write_text(json.dumps(menus, indent=4), encoding="utf-8")
    temporary.replace(path)


if __name__ == "__main__":
    filter_menus(Path(sys.argv[1]))
