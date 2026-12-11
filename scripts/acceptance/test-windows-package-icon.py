"""Host-independent tests for the exact icon comparison used in Windows acceptance."""
import importlib.util
from pathlib import Path
import struct
import unittest

spec = importlib.util.spec_from_file_location(
    "icon_check", Path(__file__).with_name("check-windows-package-icon.py"))
check = importlib.util.module_from_spec(spec)
spec.loader.exec_module(check)


class IconIdentityTests(unittest.TestCase):
    def fixture(self, payload=b"example"):
        fields = (32, 32, 0, 0, 1, 32, len(payload))
        ico = struct.pack("<HHHBBBBHHII", 0, 1, 1, *fields, 22) + payload
        group = struct.pack("<HHHBBBBHHIH", 0, 1, 1, *fields, 17)
        return ico, group

    def test_same_frame_different_resource_id(self):
        ico, group = self.fixture()
        check.compare_frames(check.ico_frames(ico),
                             check.group_frames(group, lambda ident: b"example"),
                             "test")

    def test_stale_same_size_payload_fails(self):
        ico, group = self.fixture()
        with self.assertRaisesRegex(ValueError, "frames differ"):
            check.compare_frames(check.ico_frames(ico),
                                 check.group_frames(group, lambda ident: b"outdate"),
                                 "test")

    def test_truncated_ico_fails(self):
        ico, _ = self.fixture()
        with self.assertRaisesRegex(ValueError, "payload bounds"):
            check.ico_frames(ico[:-1])

    def test_missing_pe_frame_fails(self):
        _, group = self.fixture()
        with self.assertRaisesRegex(ValueError, "frame size"):
            check.group_frames(group, lambda ident: b"")


if __name__ == "__main__":
    unittest.main()
