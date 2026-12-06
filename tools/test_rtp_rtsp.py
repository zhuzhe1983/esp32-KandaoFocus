#!/usr/bin/env python3
"""Compile production RTSP with minimal host shims, then test loopback RTSP/RTP.
No IDF installation, camera or network beyond localhost is needed. Temporary
build artifacts and task-owned server processes are removed in finally blocks.
"""
import base64
import os
from pathlib import Path
import select
import shutil
import socket
import struct
import subprocess
import tempfile
import time

ROOT = Path(__file__).resolve().parents[1]
# Reserve an otherwise unused loopback port for this isolated test build.
with socket.socket() as probe:
    probe.bind(("127.0.0.1", 0))
    PORT = probe.getsockname()[1]
AUTH = "Basic " + base64.b64encode(b"admin:12345678").decode()
SHIMS = {
    "esp_err.h": "typedef int esp_err_t;\n#define ESP_OK 0\n#define ESP_ERR_TIMEOUT -1\n#define ESP_ERR_NOT_FOUND -2\n",
    "cJSON.h": "typedef struct cJSON cJSON;\n",
    "esp_http_server.h": "typedef void *httpd_handle_t;\ntypedef struct httpd_req httpd_req_t;\n",
    "esp_log.h": '#include <stdio.h>\n#define ESP_LOGE(tag,fmt,...) fprintf(stderr,"%s: " fmt "\\n",tag,##__VA_ARGS__)\n#define ESP_LOGI ESP_LOGE\n',
    "esp_random.h": "#include <stdint.h>\nuint32_t esp_random(void);\n",
    "esp_timer.h": "#include <stdint.h>\nint64_t esp_timer_get_time(void);\n",
    "lwip/sockets.h": "#include <sys/types.h>\n#include <sys/socket.h>\n#include <sys/select.h>\n#include <netinet/in.h>\n#include <arpa/inet.h>\n#include <unistd.h>\n",
    "lwip/tcp.h": "#include <netinet/tcp.h>\n",
    "freertos/FreeRTOS.h": "#define pdMS_TO_TICKS(ms) (ms)\n#define pdPASS 1\n",
    "freertos/task.h": "void vTaskDelay(unsigned ms);\nint xTaskCreate(void (*entry)(void*),const char*,unsigned,void*,unsigned,void*);\n",
}

class Client:
    def __init__(self):
        self.socket = socket.create_connection(("127.0.0.1", PORT), 2)
        self.socket.settimeout(3)
        self.buffer = bytearray()
        self.cseq = 0
        self.rtp = []
        self.rtcp = []
    def close(self):
        self.socket.close()
    def read(self, size):
        while len(self.buffer) < size:
            part = self.socket.recv(8192)
            if not part:
                raise EOFError("RTSP socket closed")
            self.buffer.extend(part)
        result = bytes(self.buffer[:size]); del self.buffer[:size]
        return result
    def message(self):
        self.read_into(1)
        if self.buffer[0] == 36:
            header = self.read(4)
            packet = self.read(int.from_bytes(header[2:], "big"))
            (self.rtcp if header[1] % 2 else self.rtp).append(packet)
            return None
        while b"\r\n\r\n" not in self.buffer:
            self.read_into(len(self.buffer) + 1)
        end = self.buffer.index(b"\r\n\r\n") + 4
        text = self.read(end).decode()
        lines = text.split("\r\n")
        headers = dict(line.split(": ", 1) for line in lines[1:] if ": " in line)
        body = self.read(int(headers.get("Content-Length", 0)))
        return int(lines[0].split()[1]), headers, body
    def read_into(self, size):
        while len(self.buffer) < size:
            part = self.socket.recv(8192)
            if not part:
                raise EOFError("RTSP socket closed")
            self.buffer.extend(part)
    def request(self, method, path="/live", headers=None, auth=True, fragmented=False, body=b""):
        self.cseq += 1
        fields = {"CSeq": str(self.cseq)}
        if auth: fields["Authorization"] = AUTH
        if headers: fields.update(headers)
        if body: fields["Content-Length"] = str(len(body))
        data = f"{method} rtsp://127.0.0.1:{PORT}{path} RTSP/1.0\r\n".encode()
        data += "".join(f"{k}: {v}\r\n" for k, v in fields.items()).encode() + b"\r\n" + body
        if fragmented:
            for i in range(0, len(data), 7): self.socket.sendall(data[i:i+7])
        else: self.socket.sendall(data)
        while True:
            message = self.message()
            if message is not None:
                assert message[1].get("CSeq") == str(self.cseq), message
                return message

def start(binary, mode):
    process = subprocess.Popen([str(binary), mode], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if not select.select([process.stdout], [], [], 5)[0]:
        process.kill(); raise AssertionError("host server did not start")
    assert process.stdout.readline().strip() == "READY"
    for _ in range(100):
        try:
            c = Client(); c.close(); return process
        except OSError: time.sleep(.02)
    process.kill(); raise AssertionError("host RTSP listener failed")

def stop(process):
    process.terminate()
    try: _, stderr = process.communicate(timeout=3)
    except subprocess.TimeoutExpired:
        process.kill(); _, stderr = process.communicate()
    assert "ERROR: AddressSanitizer" not in stderr and "runtime error:" not in stderr, stderr

def stream_test(binary, mode):
    process = start(binary, mode)
    c = None
    try:
        c = Client()
        assert c.request("OPTIONS", auth=False, fragmented=True)[0] == 200
        assert c.request("DESCRIBE", auth=False)[0] == 401
        assert c.request("DESCRIBE", headers={"Authorization": "Basic Zm9vOmJhcg=="})[0] == 401
        status, headers, sdp = c.request("DESCRIBE")
        assert status == 200 and headers["Content-Type"] == "application/sdp"
        assert (b"H264/90000" if mode == "h264" else b"JPEG/90000") in sdp
        if mode == "h264": assert b"sprop-parameter-sets=" in sdp
        assert c.request("SETUP", "/live/trackID=0", {"Transport": "RTP/AVP;unicast;client_port=12000-12001"})[0] == 461
        status, headers, _ = c.request("SETUP", "/live/trackID=0", {"Transport": "RTP/AVP/TCP;unicast;interleaved=0-1"})
        assert status == 200 and "interleaved=0-1" in headers["Transport"]
        session = headers["Session"].split(";")[0]
        assert c.request("PLAY", headers={"Session": "bogus"})[0] == 454
        assert c.request("PLAY", headers={"Session": session, "Range": "npt=10-"}, body=b"bad")[0] == 457
        status, headers, _ = c.request("PLAY", headers={"Session": session})
        assert status == 200 and "RTP-Info" in headers
        info = dict(item.split("=", 1) for item in headers["RTP-Info"].split(";"))
        while len(c.rtp) < (9 if mode == "h264" else 6): c.message()
        assert struct.unpack("!H", c.rtp[0][2:4])[0] == int(info["seq"])
        assert struct.unpack("!I", c.rtp[0][4:8])[0] == int(info["rtptime"])
        groups = []
        for packet in c.rtp:
            assert packet[0] == 0x80 and len(packet) <= 1200
            if not groups or groups[-1][0][4:8] != packet[4:8]: groups.append([])
            groups[-1].append(packet)
        for group in groups[:-1]:
            assert sum(bool(p[1]&128) for p in group) == 1 and group[-1][1]&128
        for a, b in zip(c.rtp, c.rtp[1:]):
            assert (int.from_bytes(a[2:4], "big") + 1) % 65536 == int.from_bytes(b[2:4], "big")
        # Receiver reports are interleaved back to the negotiated RTCP channel.
        c.socket.sendall(b"$\x01\x00\x08\x80\xc9\x00\x01\x00\x00\x00\x01")
        assert c.request("GET_PARAMETER", headers={"Session": session})[0] == 200
        assert c.rtcp and c.rtcp[0][1] == 200
        assert c.request("TEARDOWN", headers={"Session": session})[0] == 200
        print(f"RTSP {mode}: auth, CSeq, SDP, SETUP rejection, session/range, PLAY RTP markers/timestamps, RTCP, keepalive, teardown passed")
    finally:
        if c: c.close()
        stop(process)

def disconnected_test(binary):
    process = start(binary, "none"); c = None
    try:
        c = Client()
        assert c.request("DESCRIBE")[0] == 503
        assert c.request("SETUP", "/live/trackID=0", {"Transport": "RTP/AVP/TCP;unicast;interleaved=0-1"})[0] == 503
        assert c.request("PLAY", headers={"Session": "fake"})[0] == 454
        print("RTSP absent camera: DESCRIBE/SETUP return503; PLAY rejects nonexistent session")
    finally:
        if c: c.close()
        stop(process)

def ffmpeg_test(binary, mode):
    ffmpeg = shutil.which("ffmpeg")
    if not ffmpeg:
        print("FFmpeg unavailable; external decoder test skipped")
        return
    process = start(binary, mode)
    try:
        result = subprocess.run([ffmpeg, "-hide_banner", "-loglevel", "error", "-rtsp_transport", "tcp", "-i", f"rtsp://admin:12345678@127.0.0.1:{PORT}/live", "-frames:v", "3", "-f", "null", "-"], capture_output=True, text=True, timeout=12)
        assert result.returncode == 0, result.stderr
        print(f"FFmpeg interoperability: authenticated RTSP client decoded 3 real {mode} frames over TCP")
    finally:
        stop(process)

def main():
    with tempfile.TemporaryDirectory(prefix="kandao-rtsp-test-") as directory:
        temp = Path(directory)
        for name, contents in SHIMS.items():
            path = temp / name; path.parent.mkdir(parents=True, exist_ok=True); path.write_text(contents)
        binary = temp / "test_rtsp"
        subprocess.run([os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-g", "-pthread", "-include", "assert.h", "-I", str(temp), f"-DRTSP_PORT={PORT}", str(ROOT/"tools/test_rtp_rtsp.c"), str(ROOT/"main/rtp.c"), "-o", str(binary)], check=True)
        for mode in ("jpeg", "h264"): stream_test(binary, mode)
        disconnected_test(binary)
        for mode in ("jpeg", "h264"): ffmpeg_test(binary, mode)

if __name__ == "__main__": main()
