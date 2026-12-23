import json
import shlex
import sys
from pathlib import Path
from tempfile import NamedTemporaryFile


def main():
    directory = Path.cwd()
    database = [
        {
            "directory": str(directory),
            "file": str(directory / source),
            "arguments": shlex.split(command),
        }
        for source, command in zip(sys.argv[1::2], sys.argv[2::2])
    ]

    output = NamedTemporaryFile(mode="w", encoding="utf-8", dir=directory, delete=False)
    temporary = Path(output.name)
    try:
        with output:
            json.dump(database, output, indent=2)
            output.write("\n")
        temporary.replace(directory / "compile_commands.json")
    finally:
        temporary.unlink(missing_ok=True)


if __name__ == "__main__":
    main()
