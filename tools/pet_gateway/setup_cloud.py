"""Local only. Never print keys or send network requests."""
from getpass import getpass
from pathlib import Path


def configure():
    print("1  硅基流动转写 + DeepSeek 对话")
    print("2  OpenAI 转写 + OpenAI 对话")
    print("3  自定义兼容接口")
    mode = input("请选择 [1] ").strip() or "1"
    if mode == "1":
        values = ["https://api.siliconflow.cn/v1/audio/transcriptions", "FunAudioLLM/SenseVoiceSmall",
                  "https://api.deepseek.com/chat/completions", "deepseek-flash"]
    elif mode == "2":
        values = ["https://api.openai.com/v1/audio/transcriptions", "whisper-1",
                  "https://api.openai.com/v1/chat/completions", "gpt-4o-mini"]
    elif mode == "3":
        values = [input(name).strip() for name in
                  ("转写完整 HTTPS 地址 ", "转写模型 ", "对话完整 HTTPS 地址 ", "对话模型 ")]
    else:
        raise ValueError("选项无效")
    for url in values[::2]:
        if not url.startswith("https://") or "@" in url or "?" in url:
            raise ValueError("请使用不带密钥的 HTTPS 地址")
    print("录音发往", values[0], "，转写和角色设定发往", values[2])
    if values[0] == "https://api.siliconflow.cn/v1/audio/transcriptions":
        print("连接蓝牙时，回复默认发往硅基流动合成语音，可能计费。可在配置中添加 tts_voice=off 关闭。")
    print("密钥会明文保存在配置文件中。请使用专用低额度密钥。")
    first = getpass("转写 API Key（输入隐藏） ").strip()
    second = first if mode == "2" else getpass("对话 API Key（输入隐藏） ").strip()
    values.extend([first, second])
    keys = ["asr_url", "asr_model", "chat_url", "chat_model", "asr_key", "chat_key"]
    for key, value in zip(keys, values):
        if not value or len(value) >= (96 if key.endswith("model") else 256) or not all(33 <= ord(x) <= 126 for x in value):
            raise ValueError(key + " 为空、过长或包含无效字符")
    dest = Path(__file__).resolve().parents[2] / "config" / "pet_cloud.txt"
    dest.parent.mkdir(parents=True, exist_ok=True)
    if dest.exists() and input("覆盖原有电脑端配置？输入 y 确认 ") != "y":
        return
    dest.write_bytes("".join(f"{key}={value}\n" for key, value in zip(keys, values)).encode("ascii"))
    print("请将以下文件复制到 TF 卡根目录的 config 文件夹")
    print(dest)


if __name__ == "__main__":
    try:
        configure()
    except (ValueError, OSError) as err:
        print("配置失败", err)
