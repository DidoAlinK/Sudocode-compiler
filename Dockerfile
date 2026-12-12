# syntax=docker/dockerfile:1

# ---- Stage 1: build (and test) the C translator ------------------------------
FROM gcc:13-bookworm AS build
WORKDIR /src
COPY translator/ translator/
# The build fails here if any translator test fails.
RUN make -C translator && make -C translator test

# ---- Stage 2: runtime image (same Debian release, so the binary runs as built) --
FROM python:3.12-slim-bookworm
ENV PYTHONUNBUFFERED=1 \
    PYTHONDONTWRITEBYTECODE=1 \
    PORT=10000 \
    ALGO2C_BIN=/app/translator/algo2c
WORKDIR /app

COPY requirements.txt .
RUN pip install --no-cache-dir -r requirements.txt

COPY server/ server/
COPY static/ static/
COPY --from=build /src/translator/algo2c translator/algo2c

RUN useradd --system --no-create-home --shell /usr/sbin/nologin app
USER app

EXPOSE 10000
# Render provides $PORT. Sync workers only: the translator child process is limited
# with setrlimit between fork and exec, which is safe when a worker has no threads.
CMD ["sh", "-c", "exec gunicorn --workers 2 --bind 0.0.0.0:${PORT} --timeout 30 --worker-tmp-dir /dev/shm --no-control-socket --access-logfile - server.app:app"]
