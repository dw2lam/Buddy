# Sourced by the other scripts.
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
export BUDDY_CORE="$ROOT/core"
export IDF_EXPORT="${IDF_EXPORT:-$HOME/esp/esp-idf-v6/export.sh}"
# python.org's Python has no CA bundle of its own.
[ -f /etc/ssl/cert.pem ] && export SSL_CERT_FILE="${SSL_CERT_FILE:-/etc/ssl/cert.pem}"
BOARD_PROFILE=s3n     # Waveshare ESP32-S3-Touch-AMOLED-1.75
