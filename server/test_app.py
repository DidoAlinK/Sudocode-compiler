"""Run from the project root, after `make -C translator`:

    python -m unittest server.test_app -v
"""

import unittest
from pathlib import Path
from unittest import mock

from server import app as appmod

HEAD = "Algo T\nVariables:\nx : integer\nBegin\n"


@unittest.skipUnless(appmod.BINARY.is_file(), "build the translator first: make -C translator")
class ApiTests(unittest.TestCase):
    def setUp(self):
        self.client = appmod.app.test_client()

    def translate(self, source):
        return self.client.post("/api/translate", json={"source": source})

    # ---- basic routes -------------------------------------------------
    def test_health(self):
        response = self.client.get("/health")
        self.assertEqual(response.status_code, 200)
        self.assertEqual(response.get_data(as_text=True), "ok")

    def test_index_is_served_with_security_headers(self):
        response = self.client.get("/")
        self.assertEqual(response.status_code, 200)
        self.assertIn("algo2c", response.get_data(as_text=True))
        self.assertIn("default-src 'self'", response.headers["Content-Security-Policy"])
        self.assertEqual(response.headers["X-Content-Type-Options"], "nosniff")
        response.close()

    # ---- successful translation ----------------------------------------
    def test_translates_a_valid_program(self):
        response = self.translate(HEAD + "Read(x)\nwrite(x * 2)\n")
        data = response.get_json()
        self.assertEqual(response.status_code, 200)
        self.assertTrue(data["ok"])
        self.assertIn("int main(void)", data["c"])
        self.assertIn('scanf("%d", &x);', data["c"])
        self.assertIn('printf("%d\\n", x * 2);', data["c"])

    def test_windows_line_endings(self):
        data = self.translate(HEAD.replace("\n", "\r\n") + "x <- 1\r\n").get_json()
        self.assertTrue(data["ok"], data)

    def test_non_ascii_text_survives(self):
        data = self.translate(HEAD + 'write("héllo ✓")\n').get_json()
        self.assertTrue(data["ok"], data)
        self.assertIn("héllo ✓", data["c"])

    # ---- program errors (HTTP 200, ok=false) ----------------------------
    def test_lexical_error(self):
        data = self.translate(HEAD + "x <- 1 $\n").get_json()
        self.assertFalse(data["ok"])
        self.assertEqual(
            data["errors"],
            [{"line": 5, "col": 8, "kind": "lexical", "message": "unexpected character '$'"}],
        )

    def test_syntax_error(self):
        data = self.translate(HEAD + "FOR x <- 0 To 3 Do\nEnd For\n").get_json()
        self.assertFalse(data["ok"])
        self.assertEqual(data["errors"][0]["line"], 5)
        self.assertEqual(data["errors"][0]["kind"], "syntax")
        self.assertIn("must be written 'For'", data["errors"][0]["message"])

    def test_several_semantic_errors_are_all_reported(self):
        data = self.translate(HEAD + "x <- 2.5\ny <- 1\n").get_json()
        self.assertFalse(data["ok"])
        self.assertEqual([e["line"] for e in data["errors"]], [5, 6])
        self.assertTrue(all(e["kind"] == "semantic" for e in data["errors"]))
        self.assertIn("input.algo:5:1", data["raw"])

    def test_empty_source_is_a_syntax_error(self):
        data = self.translate("").get_json()
        self.assertFalse(data["ok"])
        self.assertEqual(data["errors"][0]["kind"], "syntax")

    def test_pathological_nesting_is_rejected_not_crashed(self):
        source = HEAD + "x <- " + "(" * 20_000 + "1" + ")" * 20_000 + "\n"
        response = self.translate(source)
        data = response.get_json()
        self.assertEqual(response.status_code, 200)
        self.assertFalse(data["ok"])
        self.assertIn("nesting too deep", data["errors"][0]["message"])

    # ---- bad requests ---------------------------------------------------
    def test_body_must_be_json_with_a_string_source(self):
        for kwargs in (
            {"data": "not json", "content_type": "text/plain"},
            {"json": {"source": 42}},
            {"json": {"nope": "x"}},
            {"json": ["source"]},
        ):
            response = self.client.post("/api/translate", **kwargs)
            self.assertEqual(response.status_code, 400, kwargs)
            self.assertFalse(response.get_json()["ok"])

    def test_source_too_large(self):
        response = self.translate("x" * (appmod.MAX_SOURCE_BYTES + 1))
        self.assertEqual(response.status_code, 400)
        self.assertIn("too large", response.get_json()["error"])

    def test_body_too_large(self):
        response = self.client.post(
            "/api/translate", data="x" * (8 * appmod.MAX_SOURCE_BYTES + 1),
            content_type="application/json",
        )
        self.assertEqual(response.status_code, 413)
        self.assertFalse(response.get_json()["ok"])

    def test_nul_character_rejected(self):
        self.assertEqual(self.translate(HEAD + "x <- 1\x00").status_code, 400)

    def test_unknown_api_route_is_json(self):
        response = self.client.get("/api/nope")
        self.assertEqual(response.status_code, 404)
        self.assertFalse(response.get_json()["ok"])

    def test_wrong_method_is_json(self):
        response = self.client.get("/api/translate")
        self.assertEqual(response.status_code, 405)
        self.assertFalse(response.get_json()["ok"])

    # ---- translator problems (HTTP 500) ---------------------------------
    def test_missing_binary(self):
        with mock.patch.object(appmod, "BINARY", Path("/nonexistent/algo2c")):
            response = self.translate(HEAD)
        self.assertEqual(response.status_code, 500)
        self.assertIn("make -C translator", response.get_json()["error"])

    def test_translator_crash_is_reported(self):
        fake = mock.Mock(return_value=(-11, "", ""))
        with mock.patch.object(appmod, "run_translator", fake):
            response = self.translate(HEAD)
        self.assertEqual(response.status_code, 500)
        self.assertIn("exit status -11", response.get_json()["error"])

    def test_timeout_is_reported(self):
        with mock.patch.object(appmod, "TIMEOUT_SECONDS", 0.001), \
             mock.patch.object(appmod, "BINARY", Path("/bin/sleep")), \
             mock.patch.object(appmod.subprocess, "run", side_effect=appmod.subprocess.TimeoutExpired("x", 1)):
            response = self.translate(HEAD)
        self.assertEqual(response.status_code, 500)
        self.assertIn("too long", response.get_json()["error"])


if __name__ == "__main__":
    unittest.main()
