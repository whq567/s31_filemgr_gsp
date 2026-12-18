"""Interactive Windows launcher for the S31 desktop-pet gateway.

This helper uses only the Python standard library.  It asks for a local
RFC1918 IPv4 address, prepares the computer-side token file, and launches
gateway.py with the same Python interpreter.  It never changes firewall
rules and never displays the gateway token.
"""
import getpass
import ipaddress
import os
import secrets
import socket
import subprocess
import sys
from pathlib import Path

DEFAULT_PORT = 8765
DEFAULT_PROVIDER = "mock"
CONFIG_RELATIVE_PATH = Path("S31Pet") / "config" / "pet_gateway.txt"
RFC1918_NETWORKS = (
    ipaddress.IPv4Network("10.0.0.0/8"),
    ipaddress.IPv4Network("172.16.0.0/12"),
    ipaddress.IPv4Network("192.168.0.0/16"),
)


def parse_lan_ipv4(value):
    """Return a normalized RFC1918 IPv4 string, or None if it is unusable."""
    if not isinstance(value, str):
        return None
    text = value.strip()
    if not text:
        return None
    try:
        address = ipaddress.IPv4Address(text)
    except ipaddress.AddressValueError:
        return None
    if any(address in network for network in RFC1918_NETWORKS):
        return str(address)
    return None


def is_rfc1918_ipv4(value):
    return parse_lan_ipv4(value) is not None


def discover_lan_ipv4_addresses():
    """Return local RFC1918 IPv4 addresses found without sending any data."""
    found = []

    def remember(value):
        address = parse_lan_ipv4(value)
        if address and address not in found:
            found.append(address)

    # A UDP connect only performs a route lookup; it sends no packets.
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
            probe.connect(("192.0.2.1", 9))
            remember(probe.getsockname()[0])
    except OSError:
        pass

    try:
        for entry in socket.getaddrinfo(socket.gethostname(), None,
                                        socket.AF_INET, socket.SOCK_DGRAM):
            remember(entry[4][0])
    except OSError:
        pass

    try:
        for value in socket.gethostbyname_ex(socket.gethostname())[2]:
            remember(value)
    except OSError:
        pass

    return found


def select_lan_ipv4(candidates, input_func=None, output=None):
    """Let the user pick a detected address or enter one manually."""
    if input_func is None:
        input_func = input
    if output is None:
        output = print

    addresses = []
    for candidate in candidates:
        address = parse_lan_ipv4(candidate)
        if address and address not in addresses:
            addresses.append(address)

    while True:
        if addresses:
            output("检测到以下本机局域网 IPv4 地址（仅 RFC1918）：")
            for index, address in enumerate(addresses, 1):
                output("  %d. %s" % (index, address))
            prompt = "请选择编号（回车使用 1，输入 m 手动填写，也可直接输入 IPv4）："
        else:
            output("未检测到本机 RFC1918 局域网 IPv4 地址，请手动输入。")
            prompt = "局域网 IPv4 地址（例如 192.168.1.20）："

        raw = input_func(prompt).strip()
        if addresses:
            if not raw:
                return addresses[0]
            if raw.lower() == "m":
                manual = input_func("局域网 IPv4 地址：").strip()
                address = parse_lan_ipv4(manual)
                if address:
                    return address
                output("地址无效：仅接受 10/8、172.16/12、192.168/16 的 IPv4，请重试。")
                continue
            if raw.isascii() and raw.isdecimal():
                index = int(raw)
                if 1 <= index <= len(addresses):
                    return addresses[index - 1]
                output("编号超出范围，请重试。")
                continue
            address = parse_lan_ipv4(raw)
            if address:
                return address
            output("无效选择：请输入编号、m，或有效的 RFC1918 局域网 IPv4 地址。")
        else:
            address = parse_lan_ipv4(raw)
            if address:
                return address
            output("地址无效：仅接受 10/8、172.16/12、192.168/16 的 IPv4，请重试。")


def ask_port(input_func=None, output=None):
    if input_func is None:
        input_func = input
    if output is None:
        output = print

    while True:
        raw = input_func("监听端口（默认 %d）：" % DEFAULT_PORT).strip()
        if not raw:
            return DEFAULT_PORT
        if raw.isascii() and raw.isdecimal():
            port = int(raw)
            if 1 <= port <= 65535:
                return port
        output("端口无效：请输入 1-65535 的整数。")


def ask_provider(input_func=None, output=None):
    if input_func is None:
        input_func = input
    if output is None:
        output = print

    while True:
        raw = input_func("模式：1=模拟（默认，不调用 OpenAI），2=OpenAI 真实模式：").strip()
        choice = raw.lower()
        if choice in ("", "1", "mock", "模拟"):
            return DEFAULT_PROVIDER
        if choice in ("2", "openai", "真实", "真实模式"):
            return "openai"
        output("请输入 1（模拟）或 2（OpenAI 真实模式）。")


def read_openai_key(environ=None, getpass_func=None, output=None):
    """Read OPENAI_API_KEY only from the environment or a hidden prompt."""
    if environ is None:
        environ = os.environ
    if getpass_func is None:
        getpass_func = getpass.getpass
    if output is None:
        output = print

    raw = environ.get("OPENAI_API_KEY", "")
    key = raw.strip() if isinstance(raw, str) else ""
    if key:
        return key

    output("未检测到环境变量 OPENAI_API_KEY，请输入（输入不回显，仅传给本次子进程）。")
    key = getpass_func("OPENAI_API_KEY：").strip()
    if not key:
        output("未输入 OPENAI_API_KEY，已取消，不会启动网关。")
        return ""
    return key


def default_config_path():
    return Path.home() / CONFIG_RELATIVE_PATH


def default_gateway_path():
    return Path(__file__).resolve().with_name("gateway.py")


def is_usable_token(value):
    """Match the gateway's minimum token requirement without whitespace."""
    return (isinstance(value, str) and 16 <= len(value) <= 79
            and all(33 <= ord(character) <= 126 for character in value))


def _read_config_text(path):
    try:
        with path.open("r", encoding="utf-8", errors="replace") as file:
            return file.read(8192)
    except FileNotFoundError:
        return ""


def ensure_gateway_config(config_path, bind_ip, port):
    """Write the two-line config, reusing an existing usable token."""
    address = parse_lan_ipv4(bind_ip)
    if address is None:
        raise ValueError("绑定地址必须是 RFC1918 局域网 IPv4 地址")
    if not isinstance(port, int) or isinstance(port, bool) or not 1 <= port <= 65535:
        raise ValueError("端口必须是 1-65535 的整数")

    path = Path(config_path)
    existing = _read_config_text(path)
    token = None
    for line in existing.splitlines():
        name, separator, value = line.partition("=")
        if separator and name.strip() == "token":
            value = value.strip()
            if is_usable_token(value):
                token = value
                break
    if token is None:
        token = secrets.token_hex(24)

    url = "http://%s:%d/v1/turn" % (address, port)
    content = "url=%s\ntoken=%s\n" % (url, token)
    if content != existing:
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("w", encoding="utf-8", newline="\n") as file:
            file.write(content)
    return token, url


def build_gateway_command(gateway_path, bind_ip, port, provider):
    if provider not in ("mock", "openai"):
        raise ValueError("未知网关模式：%s" % provider)
    return [
        sys.executable,
        str(gateway_path),
        "--bind", bind_ip,
        "--port", str(port),
        "--provider", provider,
    ]


def build_child_environment(token, api_key, base_env):
    env = dict(base_env)
    env["PET_GATEWAY_TOKEN"] = token
    if api_key:
        env["OPENAI_API_KEY"] = api_key
    else:
        env.pop("OPENAI_API_KEY", None)
    return env


def run_interactive(input_func=None, getpass_func=None, environ=None, output=None,
                    config_path=None, launcher=None, gateway_path=None):
    if input_func is None:
        input_func = input
    if getpass_func is None:
        getpass_func = getpass.getpass
    if environ is None:
        environ = os.environ
    if output is None:
        output = print
    if launcher is None:
        launcher = subprocess.call
    if gateway_path is None:
        gateway_path = default_gateway_path()
    if config_path is None:
        config_path = default_config_path()

    gateway = Path(gateway_path).resolve()
    if not gateway.is_file():
        output("找不到 gateway.py：%s" % gateway)
        return 1

    output("S31 桌宠电脑网关启动助手")
    output("只绑定你选择的局域网 IPv4 地址，不修改 Windows 防火墙。")

    candidates = discover_lan_ipv4_addresses()
    bind_ip = select_lan_ipv4(candidates, input_func, output)
    port = ask_port(input_func, output)
    provider = ask_provider(input_func, output)

    api_key = None
    if provider == "openai":
        api_key = read_openai_key(environ, getpass_func, output)
        if not api_key:
            output("未获得 OPENAI_API_KEY，未启动网关。")
            return 1

    token, url = ensure_gateway_config(config_path, bind_ip, port)
    output("电脑端配置已保存到：%s" % config_path)
    output("网关地址：%s" % url)
    output("请手工把该 pet_gateway.txt 复制到 TF 卡的 config/ 目录。")
    output("为避免泄露，窗口不会显示令牌。")
    output("本工具不会修改防火墙；如设备无法连接，请自行在 Windows 防火墙中允许专用网络访问端口 %d。" % port)

    command = build_gateway_command(gateway, bind_ip, port, provider)
    if provider == "openai":
        custom = Path(config_path).with_name("pet.json")
        bundled = Path(gateway).parent.parent / "pet" / "xiaozhi-gif" / "config" / "pet.json"
        profile = custom if custom.is_file() else bundled
        if profile.is_file():
            command.extend(["--profile", str(profile)])
            output("对话角色卡：" + str(profile))
    child_env = build_child_environment(
        token,
        api_key if provider == "openai" else None,
        environ,
    )
    output("正在启动网关 %s:%d（%s），使用同一 Python：%s" % (
        bind_ip, port, "OpenAI 真实模式" if provider == "openai" else "模拟模式",
        sys.executable))
    result = launcher(command, env=child_env, cwd=str(gateway.parent))
    if result:
        output("网关进程已退出，返回码 %s。" % result)
    return result if isinstance(result, int) else 0


def start_saved_mock():
    """Reuse the device config without changing addresses or rotating the token."""
    import re
    path = default_config_path()
    values = dict(line.split("=", 1) for line in _read_config_text(path).splitlines() if "=" in line)
    match = re.fullmatch(r"http://([0-9.]+):([0-9]{1,5})/v1/turn", values.get("url", ""))
    token = values.get("token", "")
    if not match or not is_usable_token(token) or not 1 <= int(match[2]) <= 65535:
        raise ValueError("请先运行 start_gateway.cmd 生成配置")
    if match[1] not in discover_lan_ipv4_addresses():
        raise ValueError("电脑 IP 已改变，请运行 start_gateway.cmd 重新配置并更新 TF 卡")
    print("模拟模式，不访问云端。配置文件：" + str(path), flush=True)
    return subprocess.call(build_gateway_command(default_gateway_path(), match[1], int(match[2]), "mock"),
                           env=build_child_environment(token, None, os.environ))


def main():
    try:
        result = start_saved_mock() if sys.argv[1:] == ["--saved-mock"] else run_interactive()
    except KeyboardInterrupt:
        print("\n已取消。")
        result = 130
    except EOFError:
        print("\n输入已结束，已取消。")
        result = 1
    except (OSError, ValueError) as error:
        print("启动助手失败：%s" % error)
        result = 1

    if os.getenv("S31_CMD_PAUSE") != "1" and sys.stdin is not None and sys.stdin.isatty():
        try:
            input("\n按回车键关闭窗口...")
        except (EOFError, KeyboardInterrupt):
            pass
    return result


if __name__ == "__main__":
    sys.exit(main())
