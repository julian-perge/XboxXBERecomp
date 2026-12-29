#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.11"
# dependencies = []
# ///
"""A stand-in for recomplauncher.com on this computer, to try an install or an update of a release
before anything is published.

  uv run tools/launcher/standin_site.py <releases folder> [--port 47820] [--catalog none|live|FILE]

It prints its address, then every request that the launcher makes. Start the launcher with that
address in RL_API (rlctl.py start ... --api <address>). The folder holds one folder for each project
and release:

  <owner>__<name>/<tag>/<release files>
  <owner>__<name>/<tag>/release.json   optional: {"prerelease": true, "published_at": "...", "body": "..."}
  <owner>__<name>/entry.json           optional: an entry of pc-catalog.json, which lists the game

A new <tag> folder is a new release at the next request. The latest release has the newest
published_at, or without one the newest folder time. --catalog live starts from the real list.
"""

import argparse
import hashlib
import json
import mimetypes
import time
import urllib.request
from datetime import UTC, datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, quote, unquote, urlsplit


def base_catalog(source: str) -> dict:
    if source == "none":
        return {"catalogVersion": 1, "platform": "pc", "apps": []}
    if source == "live":
        with urllib.request.urlopen(
            "https://recomplauncher.com/pc-catalog.json", timeout=60
        ) as answer:
            return json.load(answer)
    return json.loads(Path(source).read_text("utf-8"))


class Site(ThreadingHTTPServer):
    def __init__(self, folder: Path, port: int, base: dict) -> None:
        super().__init__(("127.0.0.1", port), Handler)
        self.folder = folder.resolve()
        self.base = base
        self.address = f"http://127.0.0.1:{self.server_port}"
        self.digests: dict[tuple, str] = {}

    def digest(self, path: Path) -> str:
        key = (str(path), path.stat().st_size, path.stat().st_mtime_ns)
        if key not in self.digests:
            with path.open("rb") as file:
                self.digests[key] = hashlib.file_digest(file, "sha256").hexdigest()
        return "sha256:" + self.digests[key]

    def releases(self, repo: str) -> list[dict]:
        project = self.folder / repo.replace("/", "__")
        found = []
        for tag in project.glob("*/"):
            details = tag / "release.json"
            extra = json.loads(details.read_text("utf-8")) if details.is_file() else {}
            when = datetime.fromtimestamp(tag.stat().st_mtime, UTC).strftime("%Y-%m-%dT%H:%M:%SZ")
            assets = [
                {
                    "name": file.name,
                    "size": file.stat().st_size,
                    "digest": self.digest(file),
                    "download_count": 0,
                    "updated_at": when,
                    "browser_download_url": f"{self.address}/files/"
                    + quote(f"{project.name}/{tag.name}/{file.name}"),
                }
                for file in sorted(tag.iterdir())
                if file.is_file() and file != details
            ]
            release = {"tag_name": tag.name, "name": tag.name, "draft": False, "prerelease": False}
            release |= {"published_at": when, "body": ""}
            # published_at has whole seconds, as on GitHub, so the folder time decides within one.
            found.append(({**release, **extra, "assets": assets}, tag.stat().st_mtime_ns))
        found.sort(key=lambda pair: (pair[0]["published_at"], pair[1]), reverse=True)
        return [release for release, _ in found]

    def catalog(self) -> dict:
        apps = list(self.base.get("apps", []))
        for path in self.folder.glob("*/entry.json"):
            entry = json.loads(path.read_text("utf-8"))
            if found := self.releases(entry["repo"]):
                tag, when = found[0]["tag_name"], found[0]["published_at"]
                entry = {"tag": tag, "version": tag.lstrip("v"), "released": when[:10], **entry}
            apps = [app for app in apps if app.get("id") != entry["id"]] + [entry]
        return {**self.base, "apps": apps, "updated": datetime.now(UTC).isoformat()}


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    server: Site

    def send(self, code: int, value: object) -> None:
        body = json.dumps(value).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def send_file(self, path: Path) -> None:
        size = path.stat().st_size
        first, wanted = 0, self.headers.get("Range", "")
        if wanted.startswith("bytes="):
            first = int(wanted[6:].split("-")[0] or 0)
        self.send_response(206 if first else 200)
        kind = mimetypes.guess_type(path.name)[0] or "application/octet-stream"
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(size - first))
        if first:
            self.send_header("Content-Range", f"bytes {first}-{size - 1}/{size}")
        self.end_headers()
        if self.command == "HEAD":
            return
        with path.open("rb") as file:
            file.seek(first)
            while chunk := file.read(1 << 20):
                self.wfile.write(chunk)

    def do_GET(self) -> None:
        url = urlsplit(self.path)
        if url.path in ("/pc-catalog.json", "/pc-catalog-web.json"):
            return self.send(200, self.server.catalog())
        if url.path == "/api/gh.php":
            repo = parse_qs(url.query).get("repo", [""])[0]
            return self.send(200, self.server.releases(repo))
        if url.path.startswith("/files/"):
            path = (self.server.folder / unquote(url.path.removeprefix("/files/"))).resolve()
            if self.server.folder in path.parents and path.is_file():
                return self.send_file(path)
        self.send(404, {})

    do_HEAD = do_GET

    def do_POST(self) -> None:
        self.rfile.read(int(self.headers.get("Content-Length", "0")))
        self.send(404, {})

    def log_message(self, form: str, *args: object) -> None:
        print(time.strftime("%H:%M:%S"), form % args, flush=True)


def main() -> None:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("folder", type=Path)
    parser.add_argument("--port", type=int, default=47820, help="0 takes a free one")
    parser.add_argument("--catalog", default="none")
    args = parser.parse_args()
    site = Site(args.folder, args.port, base_catalog(args.catalog))
    print(site.address, flush=True)
    site.serve_forever()


if __name__ == "__main__":
    main()
