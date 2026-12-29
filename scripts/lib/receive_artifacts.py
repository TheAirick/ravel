"""Validate entire SSH replies before writing any file. Never restore tar metadata."""
import re
import shutil
import sys
import tarfile
import tempfile
from pathlib import Path

# Only these directories may occur. No member may choose an arbitrary output path.
ROW = r"out/rows/(?:arch|fedora|ubuntu|nixpkgs)"
DIRECTORIES = {
    "arch": "out",
    "fast": "logs",
    "release": r"[.]",
    "launchers": rf"(?:out|out/rows|{ROW})",
}
LAYOUT = {
    "arch": r"out/(?:result[.]txt|errors[.]txt|versions[.]txt|[a-z-]+[.]log)",
    "fast": r"(?:summary[.]md|logs/[A-Za-z0-9._+-]+)",
    "launchers": (r"(?:drive[.](?:log|rc)|out/(?:results[.]tsv|ravel-shell[.]log)|"
                  rf"{ROW}/(?:packages[.]json|[A-Za-z0-9_-]+[.](?:log|rc|t0|t_list|shown(?:[.][0-9]+)?)))"),
    "release": r"(?:SHA256SUMS|build-report[.]txt|ravel-browser-bin[.](?:PKGBUILD|SRCINFO)|ravel-[a-zA-Z0-9._-]+[.]tar[.]zst(?:[.]sha256)?)",
}


def terminal_text(raw):
    text = raw.decode("utf-8", errors="replace")
    text = re.sub(r"(?:\x1b\[|\x9b)[0-?]*[ -/]*[@-~]", "", text)
    text = re.sub(r"(?:\x1b\]|\x9d)[^\x07\x1b\x9c\n]*(?:\x07|\x1b\\|\x9c)", "", text)
    return re.sub(r"[\0-\x08\x0b-\x1f\x7f-\x9f]", "", text).encode("utf-8")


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
                if entry.isdir() and re.fullmatch(DIRECTORIES[kind], str(path)):
                    continue
                if (not entry.isfile() or not re.fullmatch(LAYOUT[kind], str(path))
                        or path in files):
                    raise ValueError("unsafe or unexpected archive member")
                files[path] = entry
            for path, entry in files.items():
                target = dest / path
                parent = dest
                for part in path.parent.parts:
                    parent /= part
                    parent.mkdir(exist_ok=True)
                    if parent.is_symlink():
                        raise ValueError("unsafe output directory")
                with archive.extractfile(entry) as src, target.open("xb") as out:
                    if path.name in ("summary.md", "errors.txt"):
                        out.write(terminal_text(src.read()))
                    else:
                        shutil.copyfileobj(src, out)


if __name__ == "__main__":
    receive(sys.argv[1], Path(sys.argv[2]), sys.stdin.buffer)
