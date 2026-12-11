"""Подставляет настройки Wi-Fi и ID сборки, регистрирует загрузку по OTA."""

import hashlib
import json
import logging
from datetime import datetime, timedelta, timezone
from pathlib import Path
import runpy

Import("env")

project_dir = Path(env.subst("$PROJECT_DIR"))
credentials_path = project_dir / "wifi_credentials.json"
fields = (
    "wifi_ssid",      # Имя сети Wi-Fi.
    "wifi_password",  # Пароль для входа в сеть.
    "ota_password",   # Отдельный пароль загрузки прошивки.
    "ap_password",    # Пароль резервной точки доступа.
)

try:
    credentials = json.loads(credentials_path.read_text(encoding="utf-8-sig"))
except FileNotFoundError:
    credentials = {}
except (ValueError, OSError):
    raise SystemExit("Invalid wifi_credentials.json. Check its JSON syntax and encoding.")

if not isinstance(credentials, dict):
    raise SystemExit("wifi_credentials.json must contain a JSON object.")

for field in fields:
    value = credentials.get(field, "")
    if not isinstance(value, str) or "\0" in value:
        raise SystemExit(f"Invalid {field} in wifi_credentials.json. Use a JSON string.")
    credentials[field] = "" if value == "YOUR_" + field.upper() else value

ap_password = credentials["ap_password"]
if ap_password and not (8 <= len(ap_password) <= 63 and all(" " <= c <= "~" for c in ap_password)):
    raise SystemExit("Invalid ap_password in wifi_credentials.json. Use 8 to 63 printable ASCII characters.")


def cpp_string(value):
    """Кодирует UTF-8 байтами, чтобы кавычки и обратные слеши не ломали строку C++."""
    return '"' + "".join(f"\\x{byte:02x}" for byte in value.encode("utf-8")) + '"'


build_dir = Path(env.subst("$BUILD_DIR"))
build_dir.mkdir(parents=True, exist_ok=True)

# Идентификатор учитывает исходники и конфигурацию сборки, включая локальные правки.
fingerprint = hashlib.sha256()
for path in sorted(project_dir.iterdir()):
    if path.is_file() and (path.suffix in {".ino", ".h", ".cpp"} or
                           path.name in {"platformio.ini", "configure_wifi.py"}):
        fingerprint.update(path.name.encode("utf-8") + b"\0")
        fingerprint.update(path.read_bytes().replace(b"\r\n", b"\n") + b"\0")

build_header = build_dir / "bmg_build_info.h"
moscow = timezone(timedelta(hours=3), "MSK")
build_time = datetime.now(moscow).strftime("%Y-%m-%d %H:%M:%S %Z")
build_version = f"bmg-{fingerprint.hexdigest()[:12]} {build_time}"
build_info = f'#pragma once\nconstexpr char kBmgBuildVersion[] = "{build_version}";\n'
if not build_header.exists() or build_header.read_text(encoding="ascii") != build_info:
    build_header.write_text(build_info, encoding="ascii")

header = build_dir / "bmg_wifi_config.h"
# Заголовок хранится в каталоге сборки и обновляется только при смене значений.
content = "#pragma once\n" + "".join(
    f"constexpr char {field}[] = {cpp_string(credentials[field])};\n" for field in fields
)
if not header.exists() or header.read_text(encoding="ascii") != content:
    header.write_text(content, encoding="ascii")
env.Append(CPPPATH=[str(build_dir)])


def upload_ota(source, target, env):
    """Передаёт собранный образ стандартному espota с паролем из локального файла."""
    if not (credentials["wifi_ssid"] and credentials["ota_password"]):
        print("Set wifi_ssid and ota_password in wifi_credentials.json before using OTA.")
        return 1

    framework = Path(env.PioPlatform().get_package_dir("framework-arduinoespressif32"))
    uploader = runpy.run_path(str(framework / "tools" / "espota.py"))
    address = env.subst("$UPLOAD_PORT") or "bmg-feeder.local"
    print(f"Uploading to {address}:3232")
    # Отладочный вывод espota содержит пароль, поэтому подавляем его на время загрузки.
    previous_log_level = logging.root.manager.disable
    logging.disable(max(previous_log_level, logging.DEBUG))
    try:
        return uploader["main"]([
            "--ip", address, "--port", "3232", "--progress",
            "--auth=" + credentials["ota_password"], "--file", str(source[0]),
        ])
    finally:
        logging.disable(previous_log_level)


env.AddCustomTarget(
    name="upload_ota",
    dependencies="$BUILD_DIR/firmware.bin",
    actions=upload_ota,
    title="Upload OTA",
    description="Upload BMG firmware over Wi-Fi",
)
