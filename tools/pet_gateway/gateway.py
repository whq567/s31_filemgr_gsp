"""Local HTTP adapter for the S31 desktop pet."""
import argparse
import threading
import time
import re
from collections import OrderedDict
import hmac
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
import os
from pathlib import Path
import urllib.parse
import urllib.request
import uuid
import wave

MAX_PCM = 16000 * 2 * 60
SYSTEM = "你是桌宠小栀。用自然简短的中文回答，最多两句。"

def read_json(url, body=None, headers=None):
    request = urllib.request.Request(url, data=body, headers=headers or {})
    with urllib.request.urlopen(request, timeout=9) as reply:
        return json.loads(reply.read(2 * 1024 * 1024))

def waveform(pcm):
    with io.BytesIO() as buffer:
        with wave.open(buffer, "wb") as audio:
            audio.setparams((1, 2, 16000, 0, "NONE", ""))
            audio.writeframes(pcm)
        return buffer.getvalue()

def chinese_transcript(pcm, auth):
    boundary = uuid.uuid4().hex
    data = (
        f'--{boundary}\r\nContent-Disposition: form-data; name="model"\r\n\r\ngpt-4o-mini-transcribe\r\n'
        f'--{boundary}\r\nContent-Disposition: form-data; name="language"\r\n\r\nzh\r\n'
        f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="pet.wav"\r\n'
        "Content-Type: audio/wav\r\n\r\n"
    ).encode() + waveform(pcm) + f"\r\n--{boundary}--\r\n".encode()
    headers = {**auth, "Content-Type": f"multipart/form-data; boundary={boundary}"}
    obj = read_json("https://api.openai.com/v1/audio/transcriptions", data, headers)
    return obj["text"].strip()

def weather(latitude, longitude, city):
    if latitude is None or longitude is None:
        return "请先在电脑网关配置默认城市。"
    query = urllib.parse.urlencode({
        "latitude": latitude, "longitude": longitude, "timezone": "auto",
        "current": "temperature_2m,precipitation",
        "daily": "precipitation_probability_max", "forecast_days": 1,
    })
    obj = read_json("https://api.open-meteo.com/v1/forecast?" + query)
    now = obj["current"]
    chance = obj["daily"]["precipitation_probability_max"][0]
    return f"{city}当前{now['temperature_2m']}摄氏度，今天最高降水概率{chance}%。"

def cloud_reply(messages, auth, model, persona):
    data = json.dumps({
        "model": model, "instructions": persona, "input": messages, "max_output_tokens": 768, "store": False,
    }).encode()
    obj = read_json("https://api.openai.com/v1/responses", data,
                    {**auth, "Content-Type": "application/json"})
    return "".join(content["text"] for item in obj["output"] if item.get("type") == "message"
                   for content in item["content"] if content.get("type") == "output_text")

class Conversation:
    """One board speaks at a time. Keep only short, expiring histories in RAM."""
    def __init__(self, auth, model, persona, location=None):
        self.auth, self.model, self.persona = auth, model, persona
        self.location = location
        self.history = OrderedDict()
        self.lock = threading.Lock()

    def __call__(self, pcm, session=None):
        if not self.lock.acquire(blocking=False):
            raise BlockingIOError("turn already running")
        try:
            now = time.monotonic()
            while self.history and now - next(iter(self.history.values()))[0] >= 600:
                self.history.popitem(last=False)
            text = chinese_transcript(pcm, self.auth).strip()[:512]
            if not text:
                return "没有听清，请再说一次。"
            past = self.history.get(session, (0, []))[1]
            messages = past + [{"role": "user", "content": text}]
            if self.location and any(word in text for word in ("天气", "下雨", "气温")):
                answer = weather(*self.location)
            else:
                answer = cloud_reply(messages, self.auth, self.model, self.persona)
            answer = " ".join(answer.split())[:64]
            if not answer:
                raise ValueError("empty model reply")
            if session:
                self.history[session] = (time.monotonic(), (messages + [
                    {"role": "assistant", "content": answer}])[-8:])
                self.history.move_to_end(session)
                if len(self.history) > 16:
                    self.history.popitem(last=False)
            return answer
        finally:
            self.lock.release()


def handler(config, backend):
    class PetHTTP(BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            pass  # Don't log audio, tokens, or conversation content.

        def setup(self):
            super().setup()
            self.connection.settimeout(12)

        def progress(self, event):
            if getattr(config, "show_progress", False):
                print(f"[{time.strftime('%H:%M:%S')}] {event}", flush=True)

        def answer(self, status, message):
            if self.command == "POST":
                hint = {200: "回复已生成", 401: "令牌不匹配，请重新复制配置",
                        404: "请检查 /v1/turn 地址", 502: "上游请求失败，请检查模型和网络",
                        503: "正在处理另一条录音"}.get(status, "请检查请求格式")
                self.progress(f"HTTP {status} {hint}")
            payload = message.encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "text/plain; charset=utf-8")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)

        def do_GET(self):
            if self.path == "/health":
                self.answer(200, "S31 pet gateway")
            else:
                self.answer(404, "unknown endpoint")

        def do_POST(self):
            self.progress("收到连接，正在检查录音请求")
            if self.path != "/v1/turn":
                self.answer(404, "unknown endpoint")
                return
            supplied = self.headers.get("Authorization", "")
            if not hmac.compare_digest(supplied.encode(), f"Bearer {config.token}".encode()):
                self.answer(401, "unauthorized")
                return
            count = self.headers.get("Content-Length", "")
            if not count.isascii() or not count.isdecimal() or len(count) > len(str(MAX_PCM)):
                self.answer(400, "content length required")
                return
            count = int(count)
            if count < 3200 or count > MAX_PCM or count % 2:
                self.answer(400, "invalid PCM length")
                return
            if self.headers.get_content_type() != "application/octet-stream":
                self.answer(415, "expected 16 kHz mono S16LE")
                return
            try:
                pcm = self.rfile.read(count)
                if len(pcm) != count:
                    self.answer(400, "truncated audio")
                    return
                self.progress(f"录音已接收 {count} 字节，时长 {count / 32000:.1f} 秒")
                session = self.headers.get("X-Pet-Session")
                if session is not None and not re.fullmatch(r"[A-Za-z0-9_-]{1,64}", session):
                    self.answer(400, "invalid session")
                    return
                text = backend(pcm, session) if session else backend(pcm)
                self.answer(200, " ".join(text.split())[:110] or "没有听清。")
            except BlockingIOError:
                self.answer(503, "busy")
            except (OSError, ValueError, KeyError, TypeError, IndexError, AttributeError):
                self.answer(502, "gateway backend unavailable")
    return PetHTTP

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=8765)
    parser.add_argument("--provider", choices=("mock", "openai"), default="mock")
    parser.add_argument("--latitude", type=float, default=os.getenv("PET_LATITUDE"))
    parser.add_argument("--longitude", type=float, default=os.getenv("PET_LONGITUDE"))
    parser.add_argument("--city", default=os.getenv("PET_CITY", "默认城市"))
    parser.add_argument("--profile", type=Path, help="Use the persona from an S31 pet.json")
    parser.add_argument("--model", default=os.getenv("PET_OPENAI_MODEL", "gpt-4o-mini"))
    args = parser.parse_args()
    args.token = os.getenv("PET_GATEWAY_TOKEN", "")
    if not re.fullmatch(r"[!-~]{16,79}", args.token):
        parser.error("Set PET_GATEWAY_TOKEN to a private ASCII token of 16 to 79 characters")
    key = os.getenv("OPENAI_API_KEY", "")
    if (args.latitude is None) != (args.longitude is None) or (args.latitude is not None and
            not (-90 <= args.latitude <= 90 and -180 <= args.longitude <= 180)):
        parser.error("Provide valid latitude and longitude together")
    if args.provider == "openai" and not key:
        parser.error("Set OPENAI_API_KEY on the computer")
    auth = {"Authorization": f"Bearer {key}"}
    persona = SYSTEM
    if args.profile:
        try:
            with args.profile.open("rb") as file:
                data = file.read(8193)
            if len(data) > 8192:
                raise ValueError("profile exceeds 8 KB")
            profile = json.loads(data)
            value = profile.get("persona") if isinstance(profile, dict) else None
            if not isinstance(value, str) or not value.strip() or len(value.encode()) >= 384:
                raise ValueError("invalid persona")
            persona = value
        except (OSError, ValueError) as error:
            parser.error(f"Cannot load profile: {error}")
    persona = os.getenv("PET_PERSONA", persona)

    if args.provider == "mock":
        def reply(pcm, session=None):
            return "电脑网关已收到语音，当前为模拟模式。"
    else:
        reply = Conversation(auth, args.model, persona + " 请用不超过六十字的口语中文回答，不使用表情和Markdown。",
                             (args.latitude, args.longitude, args.city))

    args.show_progress = True
    with ThreadingHTTPServer((args.bind, args.port), handler(args, reply)) as server:
        print(f"已监听 http://{args.bind}:{args.port}/v1/turn ，等待桌宠录音。请保持此窗口开启。", flush=True)
        print(f"Pet gateway on {args.bind}:{args.port} ({args.provider})", flush=True)
        server.serve_forever()

if __name__ == "__main__":
    main()
