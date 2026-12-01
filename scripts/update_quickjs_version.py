"""Updates the version metadata and the notices to the QuickJS-ng release that native/quickjs has checked out.

Usage: python3 scripts/update_quickjs_version.py <version>, such as 0.18.0
"""

import json
import re
import subprocess
import sys
from pathlib import Path


def main() -> None:
    if len(sys.argv) != 2 or not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", sys.argv[1]):
        raise SystemExit("Usage: python3 scripts/update_quickjs_version.py <version>, such as 0.18.0")
    quickjs = sys.argv[1]

    props = Path("Directory.Build.props")
    text = props.read_text(encoding="utf-8")
    match = re.search(r"<Version>([^<+]+)\+quickjs\.[^<]+</Version>", text)
    if match is None:
        raise SystemExit("Directory.Build.props has no <Version> with +quickjs metadata.")
    version = f"{match.group(1)}+quickjs.{quickjs}"
    props.write_text(text[: match.start()] + f"<Version>{version}</Version>" + text[match.end() :], encoding="utf-8")

    # The manifest holds the last release's version, which keeps its number and takes the new metadata.
    manifest = Path(".release-please-manifest.json")
    released = json.loads(manifest.read_text(encoding="utf-8"))["."].split("+")[0]
    manifest.write_text(json.dumps({".": f"{released}+quickjs.{quickjs}"}, indent=2) + "\n", encoding="utf-8")

    # New build metadata breaks release-please's match of the last release's tag: start its changelog there.
    release = subprocess.run(
        ["git", "describe", "--tags", "--abbrev=0", "--match", "v[0-9]*"], capture_output=True, text=True
    )
    if release.returncode == 0:
        config_path = Path(".release-please-config.json")
        config = json.loads(config_path.read_text(encoding="utf-8"))
        config["bootstrap-sha"] = subprocess.check_output(
            ["git", "rev-list", "-n", "1", release.stdout.strip()], text=True
        ).strip()
        config_path.write_text(json.dumps(config, indent=2) + "\n", encoding="utf-8")

    # The notices carry QuickJS-ng's version and licenses, between its heading and the next one: its own, and those of
    # the compiled files whose notices differ from it.
    notices = Path("THIRD-PARTY-NOTICES.txt")
    text = notices.read_text(encoding="utf-8")
    license_text = "\n".join(
        line.rstrip() for line in Path("native/quickjs/LICENSE").read_text(encoding="utf-8").splitlines()
    )
    atomics = first_comment(Path("native/quickjs/quickjs-c-atomics.h"))
    unicode = first_comment(Path("native/quickjs/libunicode-table.h"), "UNICODE LICENSE")
    heading = f"QuickJS-ng {quickjs} (https://github.com/quickjs-ng/quickjs)"
    pattern = re.compile(r"QuickJS-ng [0-9.]+ \(https://github\.com/quickjs-ng/quickjs\)\n-+\n\n.*?\n\n\n", re.S)
    if pattern.search(text) is None:
        raise SystemExit("THIRD-PARTY-NOTICES.txt has no QuickJS-ng section.")
    replacement = (
        f"{heading}\n{'-' * len(heading)}\n\n{license_text}\n\n"
        f"quickjs-c-atomics.h:\n\n{atomics}\n\n"
        f"The Unicode data in libunicode-table.h:\n\n{unicode}\n\n\n"
    )
    notices.write_text(pattern.sub(lambda _: replacement, text, count=1), encoding="utf-8")


def first_comment(path: Path, starting_with: str = "") -> str:
    """The text of the first block comment in a C file that starts with the given text, without its stars."""
    source = path.read_text(encoding="utf-8")
    for match in re.finditer(r"/\*(.*?)\*/", source, re.S):
        lines = [re.sub(r"^ ?\* ?", "", line).rstrip() for line in match.group(1).splitlines()]
        comment = "\n".join(lines).strip("\n")
        if comment.startswith(starting_with):
            return comment
    raise SystemExit(f"{path} has no comment that starts with '{starting_with}'.")


if __name__ == "__main__":
    main()
