"""No network or actual model needed to exercise the staging contract."""
import hashlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from fetch_model import fetch
from runtime_lock import LOCK, ROOT, LockError, read_lock


class ModelFetchTest(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.data = read_lock(ROOT)
        self.model = self.data["model"]
        self.path = self.root / "stage" / self.model["file"]
        self.fixture = b"GGUF fixture"
        self.model.update(size=len(self.fixture),
                          sha256=hashlib.sha256(self.fixture).hexdigest().upper())

    def download(self, payload):
        reply = io.BytesIO(payload)
        reply.geturl = lambda: "https://cdn.example.test/model"
        with patch("fetch_model.urlopen", return_value=reply) as request:
            fetch(self.model, self.path)
            request.assert_called_once_with(
                "https://huggingface.co/" + self.model["repository"] +
                "/resolve/" + self.model["revision"] + "/" +
                self.model["remote_file"] + "?download=true", timeout=120)

    def test_download_then_verify_cached_model(self):
        self.download(self.fixture)
        with patch("fetch_model.urlopen") as request:
            fetch(self.model, self.path)
            self.path.write_bytes(b"x" * len(self.fixture))
            with self.assertRaisesRegex(LockError, "SHA256"):
                fetch(self.model, self.path)
            request.assert_not_called()

    def test_failed_download_never_installs_partial_file(self):
        for data in (self.fixture[:-1], self.fixture + b"!", self.fixture.upper()):
            with self.subTest(size=len(data)), self.assertRaises(LockError):
                self.download(data)
            self.assertEqual(list(self.path.parent.iterdir()), [])
        with patch("fetch_model.urlopen", side_effect=OSError("offline")):
            with self.assertRaises(OSError):
                fetch(self.model, self.path)
        self.assertEqual(list(self.path.parent.iterdir()), [])

    def test_reject_unpinned_or_unsafe_paths(self):
        path = self.root / LOCK
        path.parent.mkdir(parents=True)
        for key, bad in (("repository", "x/.."), ("revision", "main"),
                         ("size", True), ("remote_file", "../model.gguf"),
                         ("windows_file", "../model.gguf")):
            with self.subTest(key=key), self.assertRaises(LockError):
                data = dict(self.data, model=dict(self.model, **{key: bad}))
                path.write_text(json.dumps(data), encoding="utf-8")
                read_lock(self.root)
