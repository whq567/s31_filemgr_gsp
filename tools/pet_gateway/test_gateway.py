import http.client
import io
import json
import threading
from types import SimpleNamespace
import unittest
from unittest import mock
import wave
from http.server import ThreadingHTTPServer

import gateway
from gateway import handler, waveform

class GatewayTest(unittest.TestCase):
    def test_turn(self):
        received = []
        settings = SimpleNamespace(token="local-test-token-123")
        with ThreadingHTTPServer(("127.0.0.1", 0), handler(settings, lambda pcm:
                                 received.append(pcm) or "电脑收到语音。")) as server:
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                for token, pcm, expected in (
                    ("wrong", bytes(3200), 401),
                    (settings.token, b"abc", 400),
                    (settings.token, bytes(3200), 200),
                ):
                    conn = http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=2)
                    try:
                        conn.request("POST", "/v1/turn", pcm, {
                            "Authorization": "Bearer " + token,
                            "Content-Type": "application/octet-stream",
                        })
                        reply = conn.getresponse()
                        self.assertEqual(reply.status, expected)
                        if expected == 200:
                            self.assertEqual(reply.read().decode(), "电脑收到语音。")
                    finally:
                        conn.close()
            finally:
                server.shutdown()
                worker.join()
        self.assertEqual(received, [bytes(3200)])

    def test_wav(self):
        with wave.open(io.BytesIO(waveform(bytes(3200)))) as file:
            self.assertEqual((file.getnchannels(), file.getsampwidth(), file.getframerate(), file.getnframes()),
                             (1, 2, 16000, 1600))

class ConversationTest(unittest.TestCase):
    AUTH = {"Authorization": "Bearer local-test-only"}

    @staticmethod
    def pcm(number):
        return bytes([number]) * 3200

    def responses_api(self, replies):
        requests = []
        replies = iter(replies)

        def fake_read_json(url, body=None, headers=None):
            self.assertEqual(url, "https://api.openai.com/v1/responses")
            if isinstance(body, (bytes, bytearray)):
                body = body.decode("utf-8")
            requests.append(json.loads(body))
            try:
                reply = next(replies)
            except StopIteration:
                self.fail("unexpected Responses API request")
            if isinstance(reply, BaseException):
                raise reply
            return {"output": [{"type": "message", "content": [{"type": "output_text", "text": reply}]}]}

        return requests, fake_read_json

    def assert_dialogue(self, payload):
        messages = payload["input"]
        self.assertIsInstance(messages, list)
        for message in messages:
            self.assertIsInstance(message, dict)
            self.assertIsInstance(message.get("role"), str)
            self.assertIsInstance(message.get("content"), str)
        return [(message["role"], message["content"]) for message in messages
                if message["role"] in ("user", "assistant")]

    def test_same_session_keeps_context(self):
        requests, fake_read_json = self.responses_api(["晴天", "适合出门"])
        spoken = {
            self.pcm(1): "今天天气怎么样",
            self.pcm(2): "适合出门吗",
        }

        def fake_transcript(pcm, auth):
            return spoken[pcm]

        with mock.patch("gateway.chinese_transcript", side_effect=fake_transcript), \
                mock.patch("gateway.read_json", side_effect=fake_read_json):
            conversation = gateway.Conversation(self.AUTH, "test-model", "测试人设")
            self.assertEqual(conversation(self.pcm(1), "session-a"), "晴天")
            self.assertEqual(conversation(self.pcm(2), "session-a"), "适合出门")

        self.assertEqual(len(requests), 2)
        self.assertEqual(self.assert_dialogue(requests[0]), [("user", "今天天气怎么样")])
        self.assertEqual(self.assert_dialogue(requests[1]), [
            ("user", "今天天气怎么样"),
            ("assistant", "晴天"),
            ("user", "适合出门吗"),
        ])

    def test_different_sessions_are_isolated(self):
        requests, fake_read_json = self.responses_api(["甲答一", "乙答一", "甲答二"])
        spoken = {
            self.pcm(1): "甲问一",
            self.pcm(2): "乙问一",
            self.pcm(3): "甲问二",
        }

        def fake_transcript(pcm, auth):
            return spoken[pcm]

        with mock.patch("gateway.chinese_transcript", side_effect=fake_transcript), \
                mock.patch("gateway.read_json", side_effect=fake_read_json):
            conversation = gateway.Conversation(self.AUTH, "test-model", "测试人设")
            self.assertEqual(conversation(self.pcm(1), "session-a"), "甲答一")
            self.assertEqual(conversation(self.pcm(2), "session-b"), "乙答一")
            self.assertEqual(conversation(self.pcm(3), "session-a"), "甲答二")

        self.assertEqual(len(requests), 3)
        self.assertEqual(self.assert_dialogue(requests[1]), [("user", "乙问一")])
        self.assertEqual(self.assert_dialogue(requests[2]), [
            ("user", "甲问一"),
            ("assistant", "甲答一"),
            ("user", "甲问二"),
        ])

    def test_history_keeps_latest_four_rounds(self):
        requests, fake_read_json = self.responses_api(["答%d" % number for number in range(1, 7)])
        spoken = {self.pcm(number): "问%d" % number for number in range(1, 7)}

        def fake_transcript(pcm, auth):
            return spoken[pcm]

        with mock.patch("gateway.chinese_transcript", side_effect=fake_transcript), \
                mock.patch("gateway.read_json", side_effect=fake_read_json):
            conversation = gateway.Conversation(self.AUTH, "test-model", "测试人设")
            for number in range(1, 7):
                self.assertEqual(conversation(self.pcm(number), "session-a"), "答%d" % number)

        self.assertEqual(len(requests), 6)
        expected = []
        for number in range(2, 6):
            expected.extend([
                ("user", "问%d" % number),
                ("assistant", "答%d" % number),
            ])
        expected.append(("user", "问6"))
        self.assertEqual(self.assert_dialogue(requests[-1]), expected)

    def test_failed_turn_is_not_added_to_history(self):
        requests, fake_read_json = self.responses_api(["答一", OSError("model failure"), "答三"])
        spoken = {
            self.pcm(1): "问一",
            self.pcm(2): "问二失败",
            self.pcm(3): "问三",
        }

        def fake_transcript(pcm, auth):
            return spoken[pcm]

        with mock.patch("gateway.chinese_transcript", side_effect=fake_transcript), \
                mock.patch("gateway.read_json", side_effect=fake_read_json):
            conversation = gateway.Conversation(self.AUTH, "test-model", "测试人设")
            self.assertEqual(conversation(self.pcm(1), "session-a"), "答一")
            try:
                conversation(self.pcm(2), "session-a")
            except OSError:
                pass
            self.assertEqual(conversation(self.pcm(3), "session-a"), "答三")

        self.assertEqual(len(requests), 3)
        messages = requests[-1]["input"]
        self.assertEqual(self.assert_dialogue(requests[-1]), [
            ("user", "问一"),
            ("assistant", "答一"),
            ("user", "问三"),
        ])
        self.assertNotIn("问二失败", [message["content"] for message in messages])

    def test_empty_transcript_skips_model(self):
        def fake_transcript(pcm, auth):
            return ""

        with mock.patch("gateway.chinese_transcript", side_effect=fake_transcript) as transcript, \
                mock.patch("gateway.read_json") as api:
            conversation = gateway.Conversation(self.AUTH, "test-model", "测试人设")
            conversation(self.pcm(1), "session-a")

        transcript.assert_called_once()
        api.assert_not_called()

    def test_transcription_multipart_uses_transcribe_model(self):
        request = {}

        def fake_read_json(url, body=None, headers=None):
            request.update(url=url, body=body, headers=headers)
            return {"text": " 你好 "}

        with mock.patch("gateway.read_json", side_effect=fake_read_json):
            self.assertEqual(gateway.chinese_transcript(bytes(3200), self.AUTH), "你好")

        self.assertEqual(request["url"], "https://api.openai.com/v1/audio/transcriptions")
        self.assertIn("multipart/form-data", request["headers"]["Content-Type"])
        body = request["body"]
        if isinstance(body, str):
            body = body.encode()
        self.assertRegex(
            body,
            rb'Content-Disposition: form-data; name="model"\r\n\r\ngpt-4o-mini-transcribe\r\n',
        )


class OnlineTurnTest(unittest.TestCase):
    def test_device_protocol(self):
        config = SimpleNamespace(token="temporary-local-token")
        pcm = bytes(16000 * 2 * 4)
        conv = gateway.Conversation({}, "model", "persona")
        def post(session):
            conn = http.client.HTTPConnection("127.0.0.1", server.server_port, timeout=3)
            try:
                conn.request("POST", "/v1/turn", pcm, {
                    "Authorization": "Bearer " + config.token,
                    "Content-Type": "application/octet-stream",
                    "X-Pet-Session": session,
                })
                reply = conn.getresponse()
                data = reply.read()
                self.assertLess(len(data), 448)
                return reply.status, data.decode()
            finally:
                conn.close()
        with ThreadingHTTPServer(("127.0.0.1", 0), handler(config, conv)) as server, \
                mock.patch("gateway.chinese_transcript", side_effect=["我叫阿明", "我叫什么", "你好", "测试"]), \
                mock.patch("gateway.cloud_reply", side_effect=["你好阿明", "阿明", "你好", OSError()]) as model:
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                self.assertEqual(post("bad session")[0], 400)
                pcm = bytes(16000 * 2 * 60)
                self.assertEqual(post("abcd1234"), (200, "你好阿明"))
                self.assertEqual(post("abcd1234"), (200, "阿明"))
                self.assertEqual(len(model.call_args.args[0]), 3)
                self.assertEqual(post("new-session"), (200, "你好"))
                self.assertEqual(len(model.call_args.args[0]), 1)
                self.assertEqual(post("abcd1234")[0], 502)
                with conv.lock:
                    self.assertEqual(post("abcd1234")[0], 503)
            finally:
                server.shutdown()
                worker.join()

    def test_idle_session_expires_and_weather_uses_city(self):
        conv = gateway.Conversation({}, "model", "persona", (31, 121, "上海"))
        with mock.patch("gateway.chinese_transcript", side_effect=["天气", "你好"]), \
                mock.patch("gateway.weather", return_value="晴") as weather, \
                mock.patch("gateway.cloud_reply", return_value="你好") as model, \
                mock.patch("gateway.time.monotonic", side_effect=[0, 1, 602, 603]):
            self.assertEqual(conv(b"", "same"), "晴")
            weather.assert_called_once_with(31, 121, "上海")
            conv(b"", "same")
            self.assertEqual(len(model.call_args.args[0]), 1)


if __name__ == "__main__":
    unittest.main()
