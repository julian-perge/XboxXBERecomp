#!/usr/bin/env -S uv run --script
# /// script
# requires-python = ">=3.15"
# dependencies = []
# ///
import contextlib
import hashlib
import io
import sys
import tempfile
import unittest
from collections.abc import Iterator
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools" / "launcher"))

import virustotal
from virustotal import Reply, Report, VirusTotal, VirusTotalError, scan

UPLOAD = "http://www.virustotal.com/_ah/upload/one-use/"
CLEAN = {"malicious": 0, "suspicious": 0, "undetected": 60, "harmless": 0}


class Site:
    """Answers as VirusTotal does, for the files in known, and keeps each request."""

    def __init__(self, known: dict[str, dict[str, int]], upload_url: str = UPLOAD) -> None:
        self.known, self.upload_url = known, upload_url
        self.after = CLEAN  # the result of a file that is sent
        self.polls = 1  # how often an analysis is still running
        self.refuse = 0  # how many requests get 429
        self.requests: list[tuple[str, str]] = []
        self.bodies: list[bytes] = []
        self.now = 0.0

    def send(
        self, method: str, url: str, headers: dict[str, str], body: Iterator[bytes] | None
    ) -> Reply:
        self.requests.append((method, url))
        assert headers["x-apikey"] == "the-key"
        if self.refuse:
            self.refuse -= 1
            return 429, {"error": {"code": "QuotaExceededError", "message": "spent"}}
        if url.endswith("/files/upload_url"):
            return 200, {"data": self.upload_url}
        if method == "POST":
            sent = b"".join(body)
            assert len(sent) == int(headers["Content-Length"])
            boundary = headers["Content-Type"].split("boundary=")[1].encode()
            content = sent.split(b"\r\n\r\n", 1)[1].removesuffix(b"\r\n--" + boundary + b"--\r\n")
            self.bodies.append(content)
            return 200, {"data": {"type": "analysis", "id": "analysis-1"}}
        if "/analyses/" in url:
            self.polls -= 1
            if self.polls >= 0:
                return 200, {"data": {"attributes": {"status": "in-progress"}}}
            self.known[hashlib.sha256(self.bodies[-1]).hexdigest()] = self.after
            return 200, {"data": {"attributes": {"status": "completed"}}}
        stats = self.known.get(url.rsplit("/", 1)[1])
        if stats is None:
            return 404, {"error": {"code": "NotFoundError", "message": "no such file"}}
        results = {"an engine": {}}
        return 200, {
            "data": {"attributes": {"last_analysis_stats": stats, "last_analysis_results": results}}
        }

    def service(self) -> VirusTotal:
        def sleep(seconds: float) -> None:
            self.now += seconds

        return VirusTotal("the-key", self.send, sleep, lambda: self.now)


class VirusTotalTest(unittest.TestCase):
    def setUp(self) -> None:
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.package = Path(folder.name) / "Game-v1-windows-x64.zip"
        self.package.write_bytes(b"a package \r\n\r\n with line ends" * 9)
        self.sha256 = hashlib.sha256(self.package.read_bytes()).hexdigest()
        quiet = contextlib.redirect_stderr(io.StringIO())
        quiet.__enter__()
        self.addCleanup(quiet.__exit__, None, None, None)

    def test_a_known_file_is_not_sent(self) -> None:
        site = Site({self.sha256: CLEAN})
        reports = scan(site.service(), [self.package], wait=True)
        link = f"https://www.virustotal.com/gui/file/{self.sha256}"
        self.assertEqual(reports, [Report(link, CLEAN)])
        self.assertEqual([method for method, _ in site.requests], ["GET"])

    def test_a_small_file_goes_to_files_and_is_waited_for(self) -> None:
        site = Site({})
        (report,) = scan(site.service(), [self.package], wait=True)
        self.assertEqual(site.bodies, [self.package.read_bytes()])
        self.assertIn(("POST", "https://www.virustotal.com/api/v3/files"), site.requests)
        self.assertEqual(report.stats, CLEAN)

    def test_a_large_file_goes_to_its_own_address(self) -> None:
        site = Site({})
        with mock.patch.object(virustotal, "SMALL", 10):
            scan(site.service(), [self.package], wait=True)
        self.assertIn(("POST", UPLOAD), site.requests)
        self.assertEqual(site.bodies, [self.package.read_bytes()])

    def test_another_host_gets_neither_the_key_nor_the_file(self) -> None:
        for url in ("https://virustotal.com.example.org/up", "https://example.org/virustotal.com"):
            site = Site({}, upload_url=url)
            with (
                mock.patch.object(virustotal, "SMALL", 10),
                self.assertRaisesRegex(VirusTotalError, "another host"),
            ):
                scan(site.service(), [self.package], wait=True)
            self.assertNotIn(("POST", url), site.requests)

    def test_requests_keep_to_four_a_minute(self) -> None:
        site = Site({})
        scan(site.service(), [self.package], wait=True)
        self.assertGreaterEqual(site.now, 15 * (len(site.requests) - 1))

    def test_a_spent_quota_is_waited_out_once(self) -> None:
        site = Site({self.sha256: CLEAN})
        site.refuse = 1
        self.assertEqual(scan(site.service(), [self.package], wait=True)[0].stats, CLEAN)
        site.refuse = 2
        with self.assertRaisesRegex(VirusTotalError, "429 QuotaExceededError"):
            scan(site.service(), [self.package], wait=True)

    def test_the_exit_code_tells_a_detection(self) -> None:
        for stats, code in ((CLEAN, 0), ({**CLEAN, "suspicious": 1}, 1)):
            service = Site({self.sha256: stats}).service()
            out = io.StringIO()
            with (
                mock.patch.object(virustotal, "VirusTotal", return_value=service),
                mock.patch.object(virustotal, "read_key", return_value="the-key"),
                mock.patch.object(sys, "argv", ["virustotal.py", str(self.package)]),
                contextlib.redirect_stdout(out),
            ):
                self.assertEqual(virustotal.main(), code)
            self.assertEqual(out.getvalue(), f"https://www.virustotal.com/gui/file/{self.sha256}\n")


if __name__ == "__main__":
    unittest.main()
