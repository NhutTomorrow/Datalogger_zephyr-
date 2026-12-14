#!/usr/bin/env bash
# Biên dịch & chạy bộ Unit Test thuần C99 cho tầng src/services/ trên Host PC (không cần Zephyr/bo mạch)
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_BIN="/tmp/test_services_c99_runner"

echo "[*] Compiling Pure C99 unit tests with gcc -std=c99 -Wall -Wextra -Werror..."
gcc -std=c99 -Wall -Wextra -Werror -O2 \
    -I"${ROOT_DIR}/src/services" \
    "${ROOT_DIR}/tests/test_services_c99.c" \
    "${ROOT_DIR}/src/services/com_protocol.c" \
    "${ROOT_DIR}/src/services/channel_hw_caps.c" \
    "${ROOT_DIR}/src/services/fault_manager.c" \
    "${ROOT_DIR}/src/services/channel_config.c" \
    -lm -o "${OUT_BIN}"

"${OUT_BIN}"
