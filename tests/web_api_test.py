import json
from pathlib import Path
import sys
import threading
import unittest
from urllib.error import HTTPError
from urllib.request import Request, urlopen
from http.server import ThreadingHTTPServer

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import server


class WebApiTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.http = ThreadingHTTPServer(("127.0.0.1", 0), server.Handler)
        cls.thread = threading.Thread(target=cls.http.serve_forever, daemon=True)
        cls.thread.start()
        cls.url = f"http://127.0.0.1:{cls.http.server_port}/api/state"

    @classmethod
    def tearDownClass(cls):
        cls.http.shutdown()
        cls.http.server_close()
        cls.thread.join()

    def post(self, data):
        request = Request(self.url, data=json.dumps(data).encode(), method="POST")
        try:
            with urlopen(request, timeout=5) as response:
                return response.status, json.load(response)
        except HTTPError as exc:
            return exc.code, json.load(exc)

    def test_legal_moves(self):
        status, body = self.post({"moves": ["e2e4"]})
        self.assertEqual(status, 200)
        self.assertEqual(body["turn"], "black")

    def test_invalid_moves_and_positions(self):
        for data in ({"moves": ["e2e5"]}, {"moves": "e2e4"},
                     {"fen": "8/8/8/8/8/8/8/8 w - - 0 1"}, [], {"fen": 42}):
            with self.subTest(data=data):
                self.assertEqual(self.post(data)[0], 400)

    def test_body_limit(self):
        self.assertEqual(self.post({"padding": "x" * 65536})[0], 413)


if __name__ == "__main__":
    unittest.main()
