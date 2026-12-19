"""Offline S31 settings export, import and reset. No hardware connection needed."""
import argparse
import json
import os
from pathlib import Path
import re
import tempfile
import zlib


DEFAULTS = dict(brightness=80, volume=100, music_loop=0, video_max_h=480,
                video_fit=0, video_loop=0, last_music="", last_music_pos=0, video_history="",
                auto_light=0, clock_idle=60, pet_rec_sec=15)
RANGES = dict(brightness=range(101), volume=range(101), music_loop=range(3),
              video_max_h=(240, 360, 480, 720), video_fit=range(2), video_loop=range(2),
              last_music_pos=range(2**31), auto_light=range(2),
              clock_idle=(0, 30, 60, 120, 300), pet_rec_sec=(5, 10, 15, 30, 60))
HEADER = b"#APP_CFG v1\n"


def validate(values):
    if not isinstance(values, dict) or values.keys() != DEFAULTS.keys():
        raise ValueError("设置字段不完整或版本不兼容")
    for key, allowed in RANGES.items():
        if type(values[key]) is not int or values[key] not in allowed:
            raise ValueError(f"无效数值 {key}")
    path = values["last_music"]
    if not isinstance(path, str) or len(path.encode()) >= 320 or re.search(r"[\r\n\x00]", path):
        raise ValueError("无效的音乐路径")
    history = values["video_history"]
    if not isinstance(history, str) or not re.fullmatch(r"(?:[0-9a-f]{30}){0,24}", history):
        raise ValueError("无效的视频记录")
    return values


def parse(data):
    if data.startswith(b"#APP_CFG"):
        body, marker, tail = data.rpartition(b"#CRC32=")
        if not body.startswith(HEADER) or not marker or tail.strip().upper() != f"{zlib.crc32(body):08X}".encode():
            raise ValueError("版本不兼容或 CRC 校验失败")
        data = body[len(HEADER):]
    values = {}
    for line in data.decode("utf-8-sig").splitlines():
        if not line:
            continue
        key, sep, value = line.partition("=")
        if key == "music_volume":
            key = "volume"
        if not sep or key not in DEFAULTS or key in values:
            raise ValueError("设置格式错误")
        values[key] = int(value) if key in RANGES else value
    if not values:
        raise ValueError("空配置")
    return validate(DEFAULTS | values)


def encode(values):
    validate(values)
    body = HEADER + "".join(f"{key}={values[key]}\n" for key in DEFAULTS).encode()
    return body + f"#CRC32={zlib.crc32(body):08X}\n".encode()


def save(path, values):
    payload = encode(values)
    path.parent.mkdir(parents=True, exist_ok=True)
    for candidate in (path, path.with_suffix(".txt.tmp"), path.with_suffix(".txt.bak")):
        if candidate.exists():
            first = candidate.read_bytes().split(b"\n", 1)[0]
            if first.startswith(b"#APP_CFG") and first != HEADER.rstrip():
                raise ValueError("检测到其他版本的配置，已停止写入")
    backup = None
    if path.exists():
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix="settings-before-", suffix=".bak", delete=False) as f:
            backup = Path(f.name)
            f.write(path.read_bytes())
            f.flush()
            os.fsync(f.fileno())
    with tempfile.NamedTemporaryFile(dir=path.parent, prefix="s31-", delete=False) as f:
        temp = Path(f.name)
        f.write(payload)
        f.flush()
        os.fsync(f.fileno())
    try:
        if parse(temp.read_bytes()) != values:
            raise ValueError("写入校验失败")
        os.replace(temp, path)
    finally:
        temp.unlink(missing_ok=True)
    return backup


def main():
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("action", choices=["export", "import", "reset"])
    cli.add_argument("card", type=Path, help="TF 卡根目录")
    cli.add_argument("json", nargs="?", type=Path)
    args = cli.parse_args()
    if not args.card.is_dir() or (args.action == "reset") != (args.json is None):
        cli.error("请指定已有的卡根目录，导出和导入还需指定 JSON 文件")
    path = args.card / "config" / "settings.txt"
    if args.action == "export":
        values = parse(path.read_bytes())
        with args.json.open("x", encoding="utf8") as f:
            json.dump({"version": 1, "settings": values}, f, ensure_ascii=False, indent=2)
        print(args.json)
        return
    values = DEFAULTS
    if args.action == "import":
        doc = json.loads(args.json.read_text(encoding="utf-8-sig"))
        if not isinstance(doc, dict) or doc.get("version") != 1 or "settings" not in doc:
            cli.error("无法识别备份版本")
        values = doc["settings"]
        newer = {"auto_light", "clock_idle", "pet_rec_sec"}
        if isinstance(values, dict) and values.keys() == DEFAULTS.keys() - newer:
            current = parse(path.read_bytes()) if path.exists() else DEFAULTS
            values.update({k: current[k] for k in newer})
    backup = save(path, values)
    if backup:
        print("原文件备份", backup)
    print("已写入", path)


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError) as error:
        raise SystemExit(str(error))
