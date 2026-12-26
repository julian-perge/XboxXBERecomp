#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
"""Uploads the packages of a release to VirusTotal and prints the links that the submit form takes.

  uv run tools/launcher/virustotal.py <package> ... [--no-wait]

A file that VirusTotal has already is not sent again. The links go to stdout, one line for each
package in the order given, and all else goes to stderr. --no-wait prints the links as soon as the
files are there, before the scan is done. The exit code is 0 when each file has a finished report
with no detection, 1 when an engine calls a file malicious or suspicious, and 2 when a step failed.
With --no-wait it is 0 also for a file whose scan is not done.

The key is VIRUSTOTAL_API_KEY, from the environment or from `bwsecret get`. VirusTotal shares each
file with its users, so give it only files that everybody may have.
"""

import argparse
import hashlib
import http.client
import json
import os
import shutil
import subprocess
import sys
import time
import uuid
from collections.abc import Callable, Iterator
from dataclasses import dataclass
from pathlib import Path
from typing import Any
from urllib.parse import urlsplit

HOST = "www.virustotal.com"
API = "/api/v3"
KEY = "VIRUSTOTAL_API_KEY"
SMALL = 32 * 1000 * 1000  # a larger file needs an upload address of its own
LARGEST = 650 * 1000 * 1000
SPACING_S = 16  # the public key allows 4 requests a minute
SCAN_S = 30 * 60
CHUNK = 1 << 20

type Reply = tuple[int, dict[str, Any]]
type Send = Callable[[str, str, dict[str, str], Iterator[bytes] | None], Reply]


class VirusTotalError(Exception):
    """A step that failed. The text says which one and why, and never holds the key."""


@dataclass(frozen=True)
class Report:
    link: str
    stats: dict[str, int] | None  # None while the scan runs

    @property
    def flagged(self) -> int:
        return sum((self.stats or {}).get(kind, 0) for kind in ("malicious", "suspicious"))

    def __str__(self) -> str:
        if self.stats is None:
            return "the scan is not finished"
        clean = self.stats.get("undetected", 0) + self.stats.get("harmless", 0)
        return f"{self.flagged} engines flag it, {clean} do not"


def say(text: str) -> None:
    print(text, file=sys.stderr, flush=True)


def link(sha256: str) -> str:
    return f"https://{HOST}/gui/file/{sha256}"


def read_key() -> str:
    if key := os.environ.get(KEY, "").strip():
        return key
    bwsecret = Path.home() / ".local" / "bin" / "bwsecret"
    if bwsecret.is_file():
        found = subprocess.run(
            [shutil.which("uv") or "uv", "run", "--script", str(bwsecret), "get", KEY],
            capture_output=True,
            text=True,
            encoding="utf-8",
            check=False,
        )
        if key := found.stdout.strip():
            return key
    raise VirusTotalError(f"no key: set {KEY}, or add it to Bitwarden Secrets Manager")


def checked_host(url: str) -> str:
    """The host of an upload address. The key and the file go to VirusTotal and nowhere else."""
    host = urlsplit(url).hostname or ""
    if host != "virustotal.com" and not host.endswith(".virustotal.com"):
        raise VirusTotalError(f"the upload address is on another host: {host or url!r}")
    return host


def https(method: str, url: str, headers: dict[str, str], body: Iterator[bytes] | None) -> Reply:
    """One request, always over TLS, also for an address that VirusTotal gives with http."""
    parts = urlsplit(url)
    connection = http.client.HTTPSConnection(checked_host(url), timeout=300)
    try:
        path = parts.path + (f"?{parts.query}" if parts.query else "")
        connection.request(method, path, body=body, headers=headers)
        response = connection.getresponse()
        text = response.read()
    except OSError as error:
        raise VirusTotalError(f"{method} {parts.path}: {error}") from error
    finally:
        connection.close()
    try:
        return response.status, json.loads(text or b"{}")
    except ValueError as error:
        raise VirusTotalError(f"{method} {parts.path}: HTTP {response.status}, not JSON") from error


class VirusTotal:
    def __init__(
        self,
        key: str,
        send: Send = https,
        sleep: Callable[[float], None] = time.sleep,
        clock: Callable[[], float] = time.monotonic,
    ) -> None:
        self.key, self.send, self.sleep, self.clock = key, send, sleep, clock
        self.next_at = 0.0

    def call(
        self,
        method: str,
        url: str,
        headers: dict[str, str] | None = None,
        body: Callable[[], Iterator[bytes]] | None = None,
    ) -> Reply:
        """A request inside the quota of the key. A spent minute is waited out one time."""
        for last in (False, True):
            self.sleep(max(self.next_at - self.clock(), 0))
            status, reply = self.send(
                method, url, {"x-apikey": self.key, **(headers or {})}, body() if body else None
            )
            self.next_at = self.clock() + SPACING_S
            if status != 429 or last:
                return status, reply
            say("the quota of the key is spent, waiting a minute")
            self.next_at = self.clock() + 60
        raise AssertionError

    def data(self, step: str, answer: Reply) -> Any:
        status, reply = answer
        if status != 200:
            error = reply.get("error", {})
            raise VirusTotalError(
                f"{step}: HTTP {status} {error.get('code', '')} {error.get('message', '')}".strip()
            )
        return reply["data"]

    def report(self, sha256: str) -> Report | None:
        """The report of a file, or None when VirusTotal does not have the file."""
        answer = self.call("GET", f"https://{HOST}{API}/files/{sha256}")
        if answer[0] == 404:
            return None
        found = self.data("the report", answer)["attributes"]
        # A file whose first scan still runs has no results yet.
        done = bool(found.get("last_analysis_results"))
        return Report(link(sha256), found["last_analysis_stats"] if done else None)

    def upload(self, package: Path) -> str:
        """Sends the file and returns the id of its analysis."""
        size = package.stat().st_size
        if size > LARGEST:
            raise VirusTotalError(f"{package.name} is larger than the 650 MB that VirusTotal takes")
        url = f"https://{HOST}{API}/files"
        if size > SMALL:
            url = self.data("the upload address", self.call("GET", f"{url}/upload_url"))
            checked_host(url)
        boundary = uuid.uuid4().hex
        head = (
            f'--{boundary}\r\nContent-Disposition: form-data; name="file"; '
            f'filename="{package.name}"\r\nContent-Type: application/octet-stream\r\n\r\n'
        ).encode()
        tail = f"\r\n--{boundary}--\r\n".encode()

        def form() -> Iterator[bytes]:
            yield head
            with package.open("rb") as file:
                while chunk := file.read(CHUNK):
                    yield chunk
            yield tail

        headers = {
            "Content-Type": f"multipart/form-data; boundary={boundary}",
            "Content-Length": str(len(head) + size + len(tail)),
        }
        answer = self.call("POST", url, headers, form)
        return self.data(f"the upload of {package.name}", answer)["id"]

    def finished(self, analysis: str) -> bool:
        answer = self.call("GET", f"https://{HOST}{API}/analyses/{analysis}")
        return self.data("the analysis", answer)["attributes"]["status"] == "completed"


def scan(service: VirusTotal, packages: list[Path], *, wait: bool) -> list[Report]:
    """The report of each package, in the order given."""
    hashes = []
    analyses: dict[str, str] = {}
    reports: dict[str, Report] = {}
    for package in packages:
        with package.open("rb") as file:
            sha256 = hashlib.file_digest(file, "sha256").hexdigest()
        hashes.append(sha256)
        found = service.report(sha256)
        if found is None:
            say(f"{package.name}: sending {package.stat().st_size / 1e6:.0f} MB")
            analyses[sha256] = service.upload(package)
        else:
            say(f"{package.name}: VirusTotal has this file already")
        reports[sha256] = found or Report(link(sha256), None)
    end = service.clock() + SCAN_S
    while wait and (open_ := [h for h, r in reports.items() if r.stats is None]):
        if service.clock() > end:
            say(f"no result after {SCAN_S // 60} minutes, so run this again later")
            break
        for sha256 in open_:
            if sha256 not in analyses or service.finished(analyses[sha256]):
                reports[sha256] = service.report(sha256) or reports[sha256]
    return [reports[sha256] for sha256 in hashes]


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("package", nargs="+", type=Path)
    parser.add_argument("--no-wait", action="store_true")
    args = parser.parse_args()
    for package in args.package:
        if not package.is_file():
            parser.error(f"{package} is not a file")
    try:
        reports = scan(VirusTotal(read_key()), args.package, wait=not args.no_wait)
    except VirusTotalError as error:
        say(f"FAIL: {error}")
        return 2
    for package, report in zip(args.package, reports, strict=True):
        say(f"{package.name}: {report}")
        print(report.link)
    if any(report.flagged for report in reports):
        return 1
    return 0 if args.no_wait or all(report.stats is not None for report in reports) else 2


if __name__ == "__main__":
    sys.exit(main())
