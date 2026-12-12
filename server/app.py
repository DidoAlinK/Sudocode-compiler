"""algo2c web wrapper: a thin Flask server around the algo2c command-line translator.

The translator is a black box with this contract:
    algo2c <input_file>
      success: generated C on stdout, exit code 0
      failure: one error per line on stderr as "<file>:<line>:<col>: <message>", exit code 1
The server never compiles or runs the generated C code.
"""

import os
import re
import subprocess
import tempfile
from pathlib import Path

from flask import Flask, jsonify, request, send_from_directory
from werkzeug.exceptions import HTTPException

try:  # POSIX only; used to cap what a single translation may consume
    import resource
except ImportError:  # pragma: no cover
    resource = None

ROOT = Path(__file__).resolve().parent.parent
STATIC_DIR = ROOT / "static"
BINARY = Path(os.environ.get("ALGO2C_BIN", ROOT / "translator" / "algo2c"))

MAX_SOURCE_BYTES = 100_000
TIMEOUT_SECONDS = 5
MEMORY_LIMIT_BYTES = 512 * 1024 * 1024
MAX_OUTPUT_BYTES = 2_000_000

app = Flask(__name__, static_folder=None)
# A JSON string can be up to ~6x larger than the text it carries (\uXXXX escapes).
app.config["MAX_CONTENT_LENGTH"] = 8 * MAX_SOURCE_BYTES

# "input.algo:5:8: lexical error: unexpected character '$'"
ERROR_LINE = re.compile(
    r"^input\.algo:(\d+):(\d+): (?:(lexical|syntax|semantic) error: )?(.*)$"
)


class TranslatorError(Exception):
    """The translator could not be run (as opposed to the program having errors)."""


def _limit_child():
    """Runs in the child just before exec: bound CPU time and memory."""
    for name, value in (("RLIMIT_CPU", TIMEOUT_SECONDS), ("RLIMIT_AS", MEMORY_LIMIT_BYTES)):
        try:
            limit = getattr(resource, name)
            resource.setrlimit(limit, (value, value))
        except (ValueError, OSError, AttributeError):
            pass  # not supported on this platform; the timeout still applies


def run_translator(source_bytes):
    """Runs the translator on the given source. Returns (exit_code, stdout, stderr)."""
    if not BINARY.is_file():
        raise TranslatorError(
            "The translator binary was not found. Build it with: make -C translator"
        )

    with tempfile.TemporaryDirectory(prefix="algo2c-") as tmp:
        (Path(tmp) / "input.algo").write_bytes(source_bytes)
        try:
            proc = subprocess.run(
                [str(BINARY), "input.algo"],  # argument list, never a shell
                cwd=tmp,
                stdin=subprocess.DEVNULL,
                capture_output=True,
                timeout=TIMEOUT_SECONDS,
                preexec_fn=_limit_child if resource else None,
            )
        except subprocess.TimeoutExpired:
            raise TranslatorError("The translation took too long and was stopped.")
        except OSError as exc:
            raise TranslatorError(f"Could not run the translator: {exc.strerror or exc}")

    return (
        proc.returncode,
        proc.stdout.decode("utf-8", "replace"),
        proc.stderr.decode("utf-8", "replace"),
    )


def parse_errors(stderr_text):
    errors = []
    for line in stderr_text.splitlines():
        match = ERROR_LINE.match(line)
        if match:
            errors.append(
                {
                    "line": int(match.group(1)),
                    "col": int(match.group(2)),
                    "kind": match.group(3) or "error",
                    "message": match.group(4),
                }
            )
    return errors


def bad_request(message, status=400):
    return jsonify(ok=False, error=message), status


@app.get("/")
def index():
    return send_from_directory(STATIC_DIR, "index.html")


@app.get("/health")
def health():
    return "ok"


@app.post("/api/translate")
def api_translate():
    data = request.get_json(silent=True)
    if not isinstance(data, dict) or not isinstance(data.get("source"), str):
        return bad_request('Expected a JSON body like {"source": "<pseudocode>"}.')

    source = data["source"]
    if "\x00" in source:
        return bad_request("The source contains a NUL character.")
    try:
        source_bytes = source.encode("utf-8")
    except UnicodeEncodeError:
        return bad_request("The source is not valid text.")
    if len(source_bytes) > MAX_SOURCE_BYTES:
        return bad_request(f"The source is too large (limit: {MAX_SOURCE_BYTES // 1000} KB).")

    try:
        code, stdout, stderr = run_translator(source_bytes)
    except TranslatorError as exc:
        app.logger.error("translator unavailable: %s", exc)
        return bad_request(str(exc), status=500)

    if code == 0:
        if len(stdout) > MAX_OUTPUT_BYTES:
            return bad_request("The generated code is too large.", status=500)
        return jsonify(ok=True, c=stdout)

    if code == 1:  # the program has errors
        return jsonify(ok=False, errors=parse_errors(stderr), raw=stderr.strip())

    # Crash (negative = killed by a signal) or an I/O problem inside the translator.
    app.logger.error("translator failed with status %s: %s", code, stderr.strip()[:500])
    return bad_request(f"The translator failed unexpectedly (exit status {code}).", status=500)


@app.errorhandler(HTTPException)
def http_error(exc):
    """JSON errors for the API, normal responses for everything else."""
    if request.path.startswith("/api/"):
        return jsonify(ok=False, error=exc.description or exc.name), exc.code
    return exc


@app.after_request
def add_headers(response):
    response.headers.setdefault("X-Content-Type-Options", "nosniff")
    if request.path.startswith("/api/"):
        response.headers["Cache-Control"] = "no-store"
    elif response.mimetype == "text/html":
        response.headers["Content-Security-Policy"] = (
            "default-src 'self'; script-src 'self' 'unsafe-inline'; "
            "style-src 'self' 'unsafe-inline'; connect-src 'self'; "
            "base-uri 'none'; frame-ancestors 'none'"
        )
    return response


if __name__ == "__main__":
    app.run(host="127.0.0.1", port=int(os.environ.get("PORT", "8080")), debug=False)
