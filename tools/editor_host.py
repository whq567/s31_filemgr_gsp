"""Loopback-only launcher for the S31 editor. No filesystem or shell API."""
import json
import os
from pathlib import Path
import re
import secrets
import subprocess
import sys
import webbrowser
from http.server import BaseHTTPRequestHandler, HTTPServer

TOOLS = Path(__file__).resolve().parent
GATEWAY = TOOLS / "pet_gateway"
PS = Path(os.environ.get("SystemRoot", "C:/Windows")) / "System32/WindowsPowerShell/v1.0/powershell.exe"
GATE = {"gateway": ["start_gateway.py"], "mock": ["start_gateway.py", "--saved-mock"],
        "cloud": ["setup_cloud.py"]}
child = None
job = ""
token = secrets.token_hex(32)


def command(data):
    action = data["action"]
    ps = [str(PS), "-NoProfile", "-ExecutionPolicy", "Bypass", "-File"]
    if action == "video":
        mode, fps, size = data["mode"], data["fps"], data["size"]
        if (mode not in ("avi", "mp4", "both") or type(fps) is not int or fps not in (20, 24, 25, 30)
                or type(size) is not int or not 1 <= size <= 4095):
            raise ValueError("请检查视频格式、帧率和分段大小")
        return ps + ["convert_video.ps1", "-Mode", mode, "-AvFps", str(fps), "-AvMaxMiB", str(size)]
    if action == "flash":
        port = data["port"]
        if not re.fullmatch(r"COM[1-9]\d{0,2}", port):
            raise ValueError("请填写 COM 端口，例如 COM3")
        return ps + ["flash_app.ps1", "-Port", port, "-Baud", "921600"]
    if action in GATE:
        return [sys.executable, "-X", "utf8", *GATE[action]]
    raise ValueError("未知工具")


def desktop(data):
    global child, job
    action = data["action"]
    if action == "status":
        if child is None:
            return "本机工具已连接"
        rc = child.poll()
        if rc is None:
            return job + "运行中，请查看 Windows 窗口"
        return job + ("已结束，请核对输出" if rc == 0 else f"未完成，退出码 {rc}")
    if action in GATE:
        subprocess.Popen(command(data), cwd=GATE, creationflags=subprocess.CREATE_NEW_CONSOLE)
        return "已打开桌宠工具，请在新窗口中继续"
    if child and child.poll() is None:
        raise ValueError("请等待上一项电脑任务完成")
    if action not in ("export", "import", "reset", "video", "flash"):
        raise ValueError("未知工具")
    import tkinter as tk
    from tkinter import filedialog, messagebox
    root = tk.Tk()
    root.withdraw()
    root.attributes("-topmost", True)
    try:
        if action in ("video", "flash"):
            args = command(data)
            job = "视频转换" if action == "video" else "应用烧录"
            note = ("请在下一步选择视频。转换结果与源文件同目录，可能覆盖已有同名转换结果。"
                    if action == "video" else f"将项目中已编译的应用写入 {data['port']} 并重启设备。请核对目标板。")
            if not messagebox.askokcancel(job, note, parent=root):
                return "已取消"
            child = subprocess.Popen(args, cwd=TOOLS, creationflags=subprocess.CREATE_NEW_CONSOLE)
            return job + "已启动，请查看 Windows 窗口"
        card = filedialog.askdirectory(parent=root, title="选择 TF 卡根目录（包含 config 的目录）", mustexist=True)
        if not card:
            return "已取消"
        args = [sys.executable, str(TOOLS / "s31_settings.py"), action, card]
        if action != "reset":
            choose = filedialog.asksaveasfilename if action == "export" else filedialog.askopenfilename
            path = choose(parent=root, title="选择设置备份 JSON", defaultextension=".json",
                          filetypes=[("JSON", "*.json")])
            if not path:
                return "已取消"
            args.append(path)
        if action != "export":
            note = ("恢复默认设置" if action == "reset" else "导入备份") + "\n" + str(Path(card)/"config/settings.txt")
            if not messagebox.askokcancel("确认写入 TF 卡", note, parent=root):
                return "已取消"
        result = subprocess.run(args, cwd=TOOLS, capture_output=True, encoding="utf-8",
                                errors="replace", env=dict(os.environ, PYTHONUTF8="1"))
        if result.returncode:
            raise ValueError(result.stderr.strip()[-300:])
        return result.stdout.strip()
    finally:
        root.destroy()


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, status, payload, kind="application/json"):
        body = (json.dumps(payload) if kind == "application/json" else payload).encode()
        self.send_response(status)
        self.send_header("Content-Type", kind + "; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Referrer-Policy", "no-referrer")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        if self.path != "/" or self.headers.get("Host") != self.server.host:
            return self.reply(404, {})
        doc = (TOOLS / "layout_editor.html").read_text(encoding="utf-8-sig")
        self.reply(200, doc.replace('content="S31_LOCAL_ONLY"', f'content="{token}"', 1), "text/html")

    def do_POST(self):
        if (self.path != "/tool" or self.headers.get("Host") != self.server.host
                or self.headers.get("Origin") != "http://" + self.server.host
                or self.headers.get("X-S31-Editor") != token):
            return self.reply(403, {})
        try:
            n = int(self.headers.get("Content-Length", "0"))
            if not 0 < n <= 1024:
                raise ValueError("请求无效")
            data = json.loads(self.rfile.read(n))
            if not isinstance(data, dict):
                raise ValueError("请求格式错误")
            result = desktop(data)
        except Exception as exc:
            return self.reply(400, {"message": str(exc)})
        self.reply(200, {"message": result})


def create_server():
    class LocalServer(HTTPServer):
        def get_request(self):
            sock, addr = super().get_request()
            sock.settimeout(10)
            return sock, addr
    server = LocalServer(("127.0.0.1", 0), Handler)
    server.host = f"127.0.0.1:{server.server_port}"
    return server


if __name__ == "__main__":
    with create_server() as server:
        url = "http://" + server.host + "/"
        if "--check" in sys.argv:
            print("S31 editor host OK", sys.version.split()[0])
            sys.exit(0)
        print("S31 编辑器", url, "\n使用本机工具时请保留此窗口，关闭窗口即可停止服务。", flush=True)
        webbrowser.open(url)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass
