"""Validate entire SSH replies before writing any file. Never restore tar metadata."""
import re
import shutil
import sys
import tarfile
import tempfile
from pathlib import Path

# Only these directories may occur. No member may choose an arbitrary output path.
LAYOUT = {
    "arch": r"out/(?:result[.]txt|errors[.]txt|versions[.]txt|[a-z-]+[.]log)",
    "fast": r"(?:summary[.]md|logs/[A-Za-z0-9._+-]+)",
    "release": r"(?:SHA256SUMS|build-report[.]txt|ravel-browser-bin[.](?:PKGBUILD|SRCINFO)|ravel-[a-zA-Z0-9._-]+[.]tar[.]zst(?:[.]sha256)?)",
}


def receive(kind, dest, stream):
    with tempfile.TemporaryFile() as tmp:
        shutil.copyfileobj(stream, tmp)
        tmp.seek(0)
        with tarfile.open(fileobj=tmp, mode="r:") as archive:
            files = {}
            for entry in archive:
                path = Path(entry.name)
                if ".." in path.parts or path.is_absolute():
                    raise ValueError("unsafe archive path")
                if entry.isdir() and str(path) == {"arch": "out", "fast": "logs", "release": "."}[kind]:
                    continue
                if (not entry.isfile() or not re.fullmatch(LAYOUT[kind], str(path))
                        or path in files):
                    raise ValueError("unsafe or unexpected archive member")
                files[path] = entry
            for path, entry in files.items():
                target = dest / path
                target.parent.mkdir(exist_ok=True)
                if target.parent.is_symlink():
                    raise ValueError("unsafe output directory")
                with archive.extractfile(entry) as src, target.open("xb") as out:
                    if path.name == "summary.md":
                        data = re.sub(rb"\x1b\[[0-?]*[ -/]*[@-~]", b"", src.read())
                        out.write(re.sub(rb"[\0-\x08\x0b-\x1f\x7f]", b"", data))
                    else:
                        shutil.copyfileobj(src, out)


if __name__ == "__main__":
    receive(sys.argv[1], Path(sys.argv[2]), sys.stdin.buffer)
