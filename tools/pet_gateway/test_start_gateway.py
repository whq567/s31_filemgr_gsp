import secrets
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

import start_gateway


class LanIpv4Test(unittest.TestCase):
    def test_only_rfc1918_addresses_are_accepted(self):
        for address in ("10.0.0.1", "172.16.0.1", "172.31.255.254", "192.168.1.20"):
            self.assertTrue(start_gateway.is_rfc1918_ipv4(address), address)
        for address in (
            "", "127.0.0.1", "169.254.10.20", "8.8.8.8", "100.64.0.1",
            "172.32.0.1", "192.169.0.1", "192.168.1.256", "not-an-ip", "::1",
        ):
            self.assertFalse(start_gateway.is_rfc1918_ipv4(address), address)

    def test_invalid_manual_input_is_rejected_until_valid(self):
        answers = iter(["127.0.0.1", "169.254.10.20", "8.8.8.8", "10.1.2.3"])
        messages = []
        result = start_gateway.select_lan_ipv4(
            [], input_func=lambda prompt: next(answers), output=messages.append)
        self.assertEqual(result, "10.1.2.3")
        self.assertEqual(sum("地址无效" in message for message in messages), 3)

    def test_detected_addresses_are_filtered_and_selectable(self):
        answers = iter(["1"])
        messages = []
        result = start_gateway.select_lan_ipv4(
            ["127.0.0.1", "192.168.1.20"], input_func=lambda prompt: next(answers),
            output=messages.append)
        self.assertEqual(result, "192.168.1.20")
        self.assertFalse(any("127.0.0.1" in message for message in messages))

    def test_manual_address_can_be_chosen_from_menu(self):
        answers = iter(["m", "172.32.0.1", "172.20.1.5"])
        messages = []
        result = start_gateway.select_lan_ipv4(
            ["192.168.1.20"], input_func=lambda prompt: next(answers),
            output=messages.append)
        self.assertEqual(result, "172.20.1.5")
        self.assertTrue(any("地址无效" in message for message in messages))


class ConfigTest(unittest.TestCase):
    def test_token_is_generated_with_secrets_token_hex_24(self):
        generated = "0123456789abcdef" * 3
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "S31Pet" / "config" / "pet_gateway.txt"
            with mock.patch.object(start_gateway.secrets, "token_hex",
                                   return_value=generated) as token_hex:
                token, url = start_gateway.ensure_gateway_config(path, "192.168.1.20", 8765)
            token_hex.assert_called_once_with(24)
            self.assertEqual(token, generated)
            self.assertEqual(url, "http://192.168.1.20:8765/v1/turn")
            self.assertEqual(
                path.read_text(encoding="utf-8"),
                "url=http://192.168.1.20:8765/v1/turn\ntoken=%s\n" % generated,
            )

    def test_existing_token_is_reused_when_address_changes(self):
        token = secrets.token_hex(24)
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "S31Pet" / "config" / "pet_gateway.txt"
            path.parent.mkdir(parents=True)
            path.write_text(
                "url=http://192.168.1.9:8765/v1/turn\ntoken=%s\n" % token,
                encoding="utf-8",
            )
            with mock.patch.object(start_gateway.secrets, "token_hex",
                                   side_effect=AssertionError("token must be reused")) as token_hex:
                reused, url = start_gateway.ensure_gateway_config(path, "10.1.2.3", 9000)
            self.assertFalse(token_hex.called)
            self.assertEqual(reused, token)
            self.assertEqual(url, "http://10.1.2.3:9000/v1/turn")
            self.assertEqual(
                path.read_text(encoding="utf-8").splitlines(),
                ["url=http://10.1.2.3:9000/v1/turn", "token=" + token],
            )

    def test_unusable_existing_token_is_replaced(self):
        generated = "abcdef0123456789" * 3
        with tempfile.TemporaryDirectory() as temp:
            path = Path(temp) / "S31Pet" / "config" / "pet_gateway.txt"
            path.parent.mkdir(parents=True)
            path.write_text("url=http://192.168.1.9:8765/v1/turn\ntoken=too-short\n",
                            encoding="utf-8")
            with mock.patch.object(start_gateway.secrets, "token_hex",
                                   return_value=generated) as token_hex:
                token, _ = start_gateway.ensure_gateway_config(path, "192.168.1.20", 8765)
            token_hex.assert_called_once_with(24)
            self.assertEqual(token, generated)
            self.assertNotIn("too-short", path.read_text(encoding="utf-8"))


class InteractiveFlowTest(unittest.TestCase):
    def run_flow(self, answers, candidates=("192.168.1.20",), environ=None,
                 getpass_value=None):
        launches = []

        def launcher(command, env=None, cwd=None):
            launches.append({"command": command, "env": env, "cwd": cwd})
            return 0

        output = []
        answers = iter(answers)
        getpass_mock = mock.Mock(return_value=getpass_value)
        with tempfile.TemporaryDirectory() as temp:
            config_path = Path(temp) / "S31Pet" / "config" / "pet_gateway.txt"
            with mock.patch.object(start_gateway, "discover_lan_ipv4_addresses",
                                   return_value=list(candidates)), \
                    mock.patch.object(start_gateway, "default_config_path",
                                      side_effect=AssertionError("must use temp config")), \
                    mock.patch.object(start_gateway.getpass, "getpass", getpass_mock):
                code = start_gateway.run_interactive(
                    input_func=lambda prompt: next(answers),
                    environ=dict(environ or {}),
                    output=output.append,
                    config_path=config_path,
                    launcher=launcher,
                )
            config_text = (config_path.read_text(encoding="utf-8")
                           if config_path.exists() else None)
            disk = b"".join(
                path.read_bytes() for path in sorted(Path(temp).rglob("*")) if path.is_file()
            )
        return code, output, launches, config_text, disk, getpass_mock

    def test_defaults_use_mock_selected_ip_and_port_8765(self):
        inherited = "sk-inherited-secret-value"
        code, output, launches, config, disk, getpass_mock = self.run_flow(
            ["", "", ""], candidates=["192.168.1.20", "10.1.2.3"],
            environ={"OPENAI_API_KEY": inherited})

        self.assertEqual(code, 0)
        self.assertEqual(getpass_mock.call_count, 0)
        self.assertEqual(len(launches), 1)
        command = launches[0]["command"]
        self.assertEqual(command[0], sys.executable)
        self.assertEqual(Path(command[1]).resolve(), start_gateway.default_gateway_path())
        self.assertEqual(command[2:], [
            "--bind", "192.168.1.20", "--port", "8765", "--provider", "mock",
        ])
        token = launches[0]["env"]["PET_GATEWAY_TOKEN"]
        self.assertRegex(token, r"^[0-9a-f]{48}$")
        self.assertNotIn("OPENAI_API_KEY", launches[0]["env"])
        self.assertEqual(Path(launches[0]["cwd"]).resolve(),
                         start_gateway.default_gateway_path().parent)
        self.assertEqual(config.splitlines(), [
            "url=http://192.168.1.20:8765/v1/turn", "token=" + token,
        ])

        text = "\n".join(output)
        self.assertIn("TF 卡", text)
        self.assertIn("config/", text)
        self.assertIn("防火墙", text)
        self.assertNotIn(token, text)
        self.assertNotIn(inherited, text)
        self.assertNotIn(inherited.encode(), disk)

    def test_invalid_ip_is_rejected_and_manual_ip_is_bound(self):
        code, output, launches, config, _, _ = self.run_flow(
            ["127.0.0.1", "8.8.8.8", "192.168.50.10", "", ""], candidates=())

        self.assertEqual(code, 0)
        self.assertEqual(sum("地址无效" in line for line in output), 2)
        self.assertEqual(launches[0]["command"][2:], [
            "--bind", "192.168.50.10", "--port", "8765", "--provider", "mock",
        ])
        self.assertIn("url=http://192.168.50.10:8765/v1/turn", config)

    def test_openai_getpass_key_is_not_persisted_or_put_in_arguments(self):
        key = "sk-test-GETPASS-DO-NOT-SAVE-123456"
        code, output, launches, config, disk, getpass_mock = self.run_flow(
            ["", "", "2"], environ={}, getpass_value=key)

        self.assertEqual(code, 0)
        self.assertEqual(getpass_mock.call_count, 1)
        command = launches[0]["command"]
        self.assertEqual(command[2:], [
            "--bind", "192.168.1.20", "--port", "8765", "--provider", "openai",
            "--profile", str(start_gateway.default_gateway_path().parent.parent /
                             "pet" / "xiaozhi-gif" / "config" / "pet.json"),
        ])
        self.assertNotIn(key, " ".join(command))
        self.assertEqual(launches[0]["env"]["OPENAI_API_KEY"], key)
        self.assertNotIn(key, config)
        self.assertNotIn(key.encode(), disk)
        self.assertNotIn(key, "\n".join(output))

    def test_openai_environment_key_skips_getpass_and_is_not_persisted(self):
        key = "sk-test-ENV-DO-NOT-SAVE-654321"
        code, output, launches, config, disk, getpass_mock = self.run_flow(
            ["", "", "2"], environ={"OPENAI_API_KEY": key},
            getpass_value="this-value-must-not-be-used")

        self.assertEqual(code, 0)
        self.assertEqual(getpass_mock.call_count, 0)
        self.assertEqual(launches[0]["env"]["OPENAI_API_KEY"], key)
        self.assertNotIn(key, " ".join(launches[0]["command"]))
        self.assertNotIn(key, config)
        self.assertNotIn(key.encode(), disk)
        self.assertNotIn(key, "\n".join(output))

    def test_missing_openai_key_cancels_before_writing_config(self):
        code, output, launches, config, disk, getpass_mock = self.run_flow(
            ["", "", "2"], environ={}, getpass_value="")

        self.assertEqual(code, 1)
        self.assertEqual(getpass_mock.call_count, 1)
        self.assertEqual(launches, [])
        self.assertIsNone(config)
        self.assertEqual(disk, b"")
        self.assertIn("未获得 OPENAI_API_KEY", "\n".join(output))


class SavedMockTest(unittest.TestCase):
    def test_quick_start_reuses_token_and_refuses_changed_address(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "pet_gateway.txt"
            token, _ = start_gateway.ensure_gateway_config(path, "192.168.1.24", 8999)
            original = path.read_bytes()
            with mock.patch.object(start_gateway, "default_config_path", return_value=path), \
                    mock.patch.object(start_gateway, "discover_lan_ipv4_addresses",
                                      side_effect=[["192.168.1.24"], ["192.168.1.25"]]), \
                    mock.patch("subprocess.call", return_value=0) as run, mock.patch("builtins.print") as log:
                self.assertEqual(start_gateway.start_saved_mock(), 0)
                self.assertEqual(run.call_args.args[0][-6:], [
                    "--bind", "192.168.1.24", "--port", "8999", "--provider", "mock"])
                self.assertEqual(run.call_args.kwargs["env"]["PET_GATEWAY_TOKEN"], token)
                self.assertNotIn("OPENAI_API_KEY", run.call_args.kwargs["env"])
                self.assertNotIn(token, str(log.call_args_list))
                with self.assertRaises(ValueError):
                    start_gateway.start_saved_mock()
                run.assert_called_once()
                self.assertEqual(path.read_bytes(), original)


if __name__ == "__main__":
    unittest.main()
