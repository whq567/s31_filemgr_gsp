import http.client
import json
from pathlib import Path
import re
import sys
import threading
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import editor_host as host


class HostTest(unittest.TestCase):
    def test_local_page_and_status(self):
        with host.create_server() as server:
            worker = threading.Thread(target=server.serve_forever, daemon=True)
            worker.start()
            try:
                def request(path, headers=None):
                    conn = http.client.HTTPConnection(server.host, timeout=4)
                    if headers is None:
                        conn.request("GET", path)
                    else:
                        conn.request("POST", path, json.dumps({"action":"status"}), headers)
                    resp = conn.getresponse()
                    body = resp.read().decode()
                    conn.close()
                    return resp.status, body
                code, doc = request("/")
                self.assertEqual(code, 200)
                token = re.search(r'name="s31-host" content="([0-9a-f]+)"', doc).group(1)
                self.assertEqual(request("/config/pet_cloud.txt")[0], 404)
                hdr = {"Origin":"http://"+server.host, "X-S31-Editor":token}
                self.assertEqual(request("/tool",hdr)[0], 200)
                for bad in ({},hdr|{"Origin":"https://example.invalid"},hdr|{"X-S31-Editor":"wrong"}):
                    self.assertEqual(request("/tool",bad)[0], 403)
            finally:
                server.shutdown()
                worker.join()

    def test_actions(self):
        self.assertEqual(host.command({"action":"mock"})[-1], "--saved-mock")
        self.assertRaises(ValueError, host.command, {"action":"flash","port":"COM3 extra"})
        self.assertRaises(ValueError, host.command, {"action":"other"})
        data = dict(action="video", mode="avi", fps=30, size=3800)
        self.assertEqual(host.command(data)[-4:], ["-AvFps","30","-AvMaxMiB","3800"])
        for bad in ({"mode":"xyz"},{"fps":-1},{"size":0}):
            self.assertRaises(ValueError, host.command, data|bad)


if __name__ == "__main__":
    unittest.main()
