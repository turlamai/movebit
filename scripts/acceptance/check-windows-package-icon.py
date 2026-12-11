"""Verify the shipped Windows icon, not merely the source ICO.

Read PE resources without executing the binary, and the MSI ARP icon via
Windows Installer's read-only database API. No shell icon cache is involved.
"""
import argparse
import ctypes as C
from ctypes import wintypes as W
import hashlib
import json
from pathlib import Path
import struct
import tempfile
import zipfile


def require(ok, message):
    if not ok:
        raise ValueError(message)


def ico_frames(data):
    reserved, kind, count = struct.unpack_from("<HHH", data)
    require(reserved == 0 and kind == 1 and count > 0, "invalid ICO header")
    require(len(data) >= 6 + 16 * count, "truncated ICO directory")
    frames = []
    for i in range(count):
        fields = struct.unpack_from("<BBBBHHII", data, 6 + 16 * i)
        size, offset = fields[-2:]
        require(size > 0 and 6 + 16 * count <= offset <= len(data) - size,
                "invalid ICO payload bounds")
        frames.append((fields[:-1], data[offset:offset + size]))
    return frames


def group_frames(data, read_icon):
    reserved, kind, count = struct.unpack_from("<HHH", data)
    require(reserved == 0 and kind == 1 and count > 0, "invalid PE icon group")
    require(len(data) == 6 + 14 * count, "invalid PE icon group size")
    frames = []
    for i in range(count):
        fields = struct.unpack_from("<BBBBHHIH", data, 6 + 14 * i)
        payload = read_icon(fields[-1])
        require(len(payload) == fields[-2], "PE icon frame size mismatch")
        frames.append((fields[:-1], payload))
    return frames


def compare_frames(expected, actual, label):
    # Compare metadata and bytes independent of resource IDs or frame order.
    require(sorted(expected) == sorted(actual),
            f"{label}: icon frames differ from assets/icon.ico")


def api(dll, name, result, *args):
    fn = getattr(dll, name)
    fn.restype = result
    fn.argtypes = args
    return fn


def pe_frames(path):
    k = C.WinDLL("kernel32", use_last_error=True)
    load = api(k, "LoadLibraryExW", W.HMODULE, W.LPCWSTR, W.HANDLE, W.DWORD)
    free = api(k, "FreeLibrary", W.BOOL, W.HMODULE)
    find = api(k, "FindResourceW", W.HANDLE, W.HMODULE, C.c_void_p, C.c_void_p)
    size = api(k, "SizeofResource", W.DWORD, W.HMODULE, W.HANDLE)
    load_resource = api(k, "LoadResource", W.HANDLE, W.HMODULE, W.HANDLE)
    lock = api(k, "LockResource", C.c_void_p, W.HANDLE)
    # DATAFILE | IMAGE_RESOURCE: no entry point or dependency loading.
    module = load(str(path.resolve()), None, 0x22)
    if not module:
        raise C.WinError(C.get_last_error())
    try:
        def resource(kind, ident):
            handle = find(module, ident, kind)
            require(handle, f"missing PE resource {kind}/{ident}: {path}")
            n = size(module, handle)
            loaded = load_resource(module, handle)
            require(loaded and n, "empty PE resource")
            ptr = lock(loaded)
            require(ptr, "cannot lock PE resource")
            return C.string_at(ptr, n)

        # Rivet authors '1 ICON ...' in its generated resource script.
        return group_frames(resource(14, 1), lambda ident: resource(3, ident))
    finally:
        free(module)


def msi_icon(path):
    m = C.WinDLL("msi")
    h = W.UINT
    open_db = api(m, "MsiOpenDatabaseW", W.UINT, W.LPCWSTR, C.c_void_p, C.POINTER(h))
    open_view = api(m, "MsiDatabaseOpenViewW", W.UINT, h, W.LPCWSTR, C.POINTER(h))
    execute = api(m, "MsiViewExecute", W.UINT, h, h)
    fetch = api(m, "MsiViewFetch", W.UINT, h, C.POINTER(h))
    close = api(m, "MsiCloseHandle", W.UINT, h)
    get_string = api(m, "MsiRecordGetStringW", W.UINT, h, W.UINT,
                     W.LPWSTR, C.POINTER(W.DWORD))
    read_stream = api(m, "MsiRecordReadStream", W.UINT, h, W.UINT,
                      C.c_void_p, C.POINTER(W.DWORD))

    def check(code, action):
        require(code == 0, f"{action} failed: MSI error {code}")

    db = h()
    check(open_db(str(path.resolve()), None, C.byref(db)), "open read-only MSI")
    try:
        def query(sql, read):
            view, record = h(), h()
            check(open_view(db, sql, C.byref(view)), sql)
            try:
                check(execute(view, 0), "execute MSI query")
                check(fetch(view, C.byref(record)), "fetch MSI row")
                try:
                    return read(record)
                finally:
                    close(record)
            finally:
                close(view)

        def string(record):
            buffer = C.create_unicode_buffer(256)
            length = W.DWORD(len(buffer))
            check(get_string(record, 1, buffer, C.byref(length)), "read ARP property")
            return buffer.value

        name = query("SELECT `Value` FROM `Property` WHERE `Property` = 'ARPPRODUCTICON'", string)
        require(name == "RivetAppIcon.ico", "MSI ARP icon points to an unexpected resource")

        def stream(record):
            chunks = []
            while True:
                buffer = C.create_string_buffer(65536)
                length = W.DWORD(len(buffer))
                check(read_stream(record, 1, buffer, C.byref(length)), "read MSI icon stream")
                if not length.value:
                    return b"".join(chunks)
                chunks.append(buffer.raw[:length.value])

        return query("SELECT `Data` FROM `Icon` WHERE `Name` = 'RivetAppIcon.ico'", stream)
    finally:
        close(db)


def only(paths, label):
    paths = list(paths)
    require(len(paths) == 1, f"expected exactly one {label}, found {len(paths)}")
    return paths[0]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dist", type=Path, default=Path("dist"))
    parser.add_argument("--ico", type=Path, default=Path("assets/icon.ico"))
    parser.add_argument("--evidence", type=Path, required=True)
    parser.add_argument("--package-only", action="store_true",
                        help="check the unpacked rivet package; release checks ZIP and MSI")
    args = parser.parse_args()
    args.evidence.unlink(missing_ok=True)
    source = args.ico.read_bytes()
    expected = ico_frames(source)
    evidence = {
        "sourceSha256": hashlib.sha256(source).hexdigest(),
        "frameCount": len(expected),
        "installedShortcutAndExplorerCache": "not tested",
    }
    if args.package_only:
        exe = args.dist / "movebit-windows-x64" / "RivetHost.exe"
        compare_frames(expected, pe_frames(exe), "packaged EXE")
        evidence.update({"packagedPeIcon": "matched", "msiArpIcon": "not tested",
                         "portablePeIcon": "not tested"})
    else:
        version = Path("VERSION").read_text(encoding="utf-8").strip()
        archive = args.dist / f"movebit-{version}-windows-x64.zip"
        msi = args.dist / f"movebit-{version}-windows-x64.msi"
        with zipfile.ZipFile(archive) as z:
            member = only((n for n in z.namelist()
                           if n.replace("\\", "/").split("/")[-1].lower() == "rivethost.exe"),
                          "portable RivetHost.exe")
            with tempfile.TemporaryDirectory() as tmp:
                exe = Path(tmp) / "RivetHost.exe"
                exe.write_bytes(z.read(member))
                compare_frames(expected, pe_frames(exe), "portable EXE")
        compare_frames(expected, ico_frames(msi_icon(msi)), "MSI ARP icon")
        evidence.update({"portable": archive.name, "msi": msi.name,
                         "portablePeIcon": "matched", "msiArpIcon": "matched"})
    args.evidence.parent.mkdir(parents=True, exist_ok=True)
    args.evidence.write_text(json.dumps(evidence, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(evidence, indent=2))


if __name__ == "__main__":
    main()
