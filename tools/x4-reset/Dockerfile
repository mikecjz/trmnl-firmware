# Xteink X4 Classic settings (NVS) reset tool. See README.md.
FROM python:3.12-slim

# Pinned. 5.1.x is the esptool line the X4 Classic firmware is flashed with (PlatformIO ships 5.1.2).
ARG ESPTOOL_VERSION=5.1.0
RUN pip install --no-cache-dir "esptool==${ESPTOOL_VERSION}" \
 && esptool version

COPY x4_reset.py /usr/local/bin/x4-reset
RUN chmod +x /usr/local/bin/x4-reset

VOLUME /backup
WORKDIR /backup
ENTRYPOINT ["x4-reset"]
