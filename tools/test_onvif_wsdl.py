#!/usr/bin/env python3
"""Deserialize production SOAP replies with onvif-zeep's bundled WSDLs.

Optional dependencies: pip install onvif-zeep
Uses the host harness from test_onvif.py; does not contact a camera.
"""
from pathlib import Path
from datetime import datetime, timezone
import unittest

import onvif
import requests
from zeep import Client, Settings
from zeep.wsse.username import UsernameToken
from lxml import etree

import test_onvif as host
from test_onvif import DEV, MED, PTZ, IMG, TT, envelope


class WsdlInteropTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        host.OnvifTest.setUpClass()
        cls.harness = host.OnvifTest(methodName="test_device_actions")
        cls.wsdl = Path(onvif.__file__).parent.parent / "wsdl"
        cls.clients = {}
        for service, file in [("device", "devicemgmt.wsdl"), ("media", "media.wsdl"), ("ptz", "ptz.wsdl"), ("imaging", "imaging.wsdl")]:
            cls.clients[service] = Client(str(cls.wsdl / file), settings=Settings(strict=True))

    @classmethod
    def tearDownClass(cls):
        host.OnvifTest.tearDownClass()

    def test_key_responses(self):
        cases = [
            ("device", DEV, "GetDeviceInformation", ""),
            ("device", DEV, "GetCapabilities", ""),
            ("device", DEV, "GetServices", "<t:IncludeCapability>true</t:IncludeCapability>"),
            ("device", DEV, "GetSystemDateAndTime", ""),
            ("device", DEV, "GetScopes", ""),
            ("device", DEV, "GetServiceCapabilities", ""),
            ("device", DEV, "GetHostname", ""),
            ("device", DEV, "GetNTP", ""),
            ("media", MED, "GetProfiles", ""),
            ("media", MED, "GetProfile", "<t:ProfileToken>profile0</t:ProfileToken>"),
            ("media", MED, "GetVideoSources", ""),
            ("media", MED, "GetVideoSourceConfigurations", ""),
            ("media", MED, "GetVideoEncoderConfigurations", ""),
            ("media", MED, "GetVideoEncoderConfigurationOptions", ""),
            ("media", MED, "GetServiceCapabilities", ""),
            ("media", MED, "GetSnapshotUri", "<t:ProfileToken>profile0</t:ProfileToken>"),
            ("media", MED, "GetStreamUri", '<t:ProfileToken>profile0</t:ProfileToken><t:StreamSetup><tt:Stream>RTP-Unicast</tt:Stream><tt:Transport><tt:Protocol>RTSP</tt:Protocol></tt:Transport></t:StreamSetup>'),
            ("ptz", PTZ, "GetConfigurations", ""),
            ("ptz", PTZ, "GetConfiguration", "<t:PTZConfigurationToken>ptz0</t:PTZConfigurationToken>"),
            ("ptz", PTZ, "GetConfigurationOptions", "<t:ConfigurationToken>ptz0</t:ConfigurationToken>"),
            ("ptz", PTZ, "GetNodes", ""),
            ("ptz", PTZ, "GetNode", "<t:NodeToken>node0</t:NodeToken>"),
            ("ptz", PTZ, "GetStatus", "<t:ProfileToken>profile0</t:ProfileToken>"),
            ("ptz", PTZ, "GetServiceCapabilities", ""),
            ("imaging", IMG, "GetImagingSettings", "<t:VideoSourceToken>video0</t:VideoSourceToken>"),
            ("imaging", IMG, "GetOptions", "<t:VideoSourceToken>video0</t:VideoSourceToken>"),
            ("imaging", IMG, "GetServiceCapabilities", ""),
        ]
        for service, namespace, method, args in cases:
            with self.subTest(service=service, method=method):
                self.harness.setUp()
                xml = self.harness.request(envelope(method, namespace, args), service=service)
                self.assertEqual(self.harness.lib.test_status(), 200, xml)
                client = self.clients[service]
                binding = next(iter(client.wsdl.bindings.values()))
                operation = binding.get(method)
                response = requests.Response()
                response.status_code = 200
                response._content = xml.encode()
                response.headers["Content-Type"] = "application/soap+xml"
                result = binding.process_reply(client, operation, response)
                self.assertIsNotNone(result, xml)
                # Schema deserialization preserves semantic identifiers rather
                # than silently dropping incorrectly qualified children.
                if method == "GetProfiles":
                    self.assertEqual(result[0].token, "profile0")
                    self.assertEqual(result[0].VideoSourceConfiguration.SourceToken, "video0")
                    self.assertEqual(result[0].VideoEncoderConfiguration.Encoding, "JPEG")
                    self.assertEqual(result[0].PTZConfiguration.NodeToken, "node0")
                elif method == "GetConfigurations":
                    self.assertEqual(result[0].token, "ptz0")
                    self.assertEqual(result[0].NodeToken, "node0")
                elif method == "GetStatus":
                    self.assertIsNone(result.Position)
                    self.assertEqual(result.MoveStatus.PanTilt, "UNKNOWN")

    def test_real_zeep_username_token_request(self):
        self.harness.setUp()
        created = datetime(2026, 12, 4, 14, 22, 22, tzinfo=timezone.utc)
        self.harness.lib.test_clock(int(created.timestamp()), 0)
        client = self.clients["device"]
        message = client.create_message(client.service, "GetDeviceInformation")
        # Keep Zeep's default zulu_timestamp behavior: it emits +00:00 rather
        # than Z. The actual library generates the nonce and PasswordDigest.
        UsernameToken("admin", host.SECRET, use_digest=True, created=created).apply(message, {})
        sent_created = message.find('.//{' + host.WSU + '}Created')
        self.assertEqual(sent_created.text, "2026-12-04T14:22:22+00:00")
        xml = etree.tostring(message, encoding="unicode")
        # The digest is tied to the original representation, even though the
        # equivalent Z timestamp has the same normalized freshness epoch.
        self.harness.request(xml.replace("14:22:22+00:00", "14:22:22Z"), basic=0)
        self.assertEqual(self.harness.lib.test_status(), 401)
        self.harness.assert_success(xml, basic=0)
        self.harness.request(xml, basic=0)
        self.assertEqual(self.harness.lib.test_status(), 401)

    def test_capability_backed_zoom_schema(self):
        self.harness.setUp()
        self.harness.set_options(host.default_options(zoom=True))
        for method, args in [("GetConfigurations", ""), ("GetNodes", ""), ("GetConfigurationOptions", "<t:ConfigurationToken>ptz0</t:ConfigurationToken>"), ("GetStatus", "<t:ProfileToken>profile0</t:ProfileToken>")]:
            with self.subTest(method=method):
                xml = self.harness.request(envelope(method, PTZ, args), service="ptz")
                self.assertEqual(self.harness.lib.test_status(), 200, xml)
                client = self.clients["ptz"]
                binding = next(iter(client.wsdl.bindings.values()))
                response = requests.Response()
                response.status_code = 200
                response._content = xml.encode()
                result = binding.process_reply(client, binding.get(method), response)
                if method == "GetNodes":
                    self.assertEqual(result[0].SupportedPTZSpaces.AbsoluteZoomPositionSpace[0].XRange.Max, 1)
                elif method == "GetStatus":
                    self.assertIsNone(result.Position.PanTilt)
                    self.assertAlmostEqual(result.Position.Zoom.x, 1 / 6)

    def test_real_zeep_write_requests_and_empty_responses(self):
        self.harness.setUp()
        media = self.clients["media"]
        config_reply = self.harness.request(envelope("GetVideoEncoderConfiguration", MED, '<t:ConfigurationToken>encoder0</t:ConfigurationToken>'), service="media")
        response = requests.Response()
        response.status_code = 200
        response._content = config_reply.encode()
        binding = next(iter(media.wsdl.bindings.values()))
        config = binding.process_reply(media, binding.get("GetVideoEncoderConfiguration"), response)
        config.Resolution.Width = 640
        config.Resolution.Height = 480
        config.RateControl = {"FrameRateLimit": 30, "EncodingInterval": 1, "BitrateLimit": 0}
        calls = [
            ("media", "SetVideoEncoderConfiguration", {"Configuration": config, "ForcePersistence": True}),
            ("imaging", "SetImagingSettings", {"VideoSourceToken": "video0", "ImagingSettings": {"Brightness": 20, "Exposure": {"Mode": "MANUAL", "ExposureTime": 10000}}, "ForcePersistence": False}),
            ("device", "SetHostname", {"Name": "Camera-Zeep"}),
            ("device", "SetNTP", {"FromDHCP": False, "NTPManual": [{"Type": "DNS", "DNSname": "time.example.org"}]}),
            ("device", "SetSystemDateAndTime", {"DateTimeType": "Manual", "DaylightSavings": False, "TimeZone": {"TZ": "UTC0"}, "UTCDateTime": {"Time": {"Hour": 14, "Minute": 0, "Second": 0}, "Date": {"Year": 2026, "Month": 12, "Day": 5}}}),
        ]
        self.harness.set_options(host.default_options(zoom=True))
        calls.append(("ptz", "AbsoluteMove", {"ProfileToken": "profile0", "Position": {"Zoom": {"x": 0.5}}}))
        for service, method, args in calls:
            with self.subTest(service=service, method=method):
                client = self.clients[service]
                xml = client.create_message(client.service, method, **args)
                request = etree.tostring(xml, encoding="unicode")
                reply = self.harness.request(request, service=service)
                self.assertEqual(self.harness.lib.test_status(), 200, reply)
                binding = next(iter(client.wsdl.bindings.values()))
                response._content = reply.encode()
                self.assertIsNone(binding.process_reply(client, binding.get(method), response))


if __name__ == "__main__":
    unittest.main(verbosity=2)
