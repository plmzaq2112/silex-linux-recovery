#!/usr/bin/env python3
# Route-B mainline boot.img packer (Android boot header v2, MTK).
# Keeps the base header (addresses/MTK bits), replaces kernel+ramdisk+dtb,
# optionally rewrites cmdline.
# Usage: pack_boot_mainline.py BASE OUT KERNEL RAMDISK DTB [CMDLINE]
import struct
import sys


def u32(d, o):
    return struct.unpack_from("<I", d, o)[0]


def au(x, p):
    return ((x + p - 1) // p) * p


def main():
    base, out, kern, rd, dtb = sys.argv[1:6]
    cmdline = sys.argv[6] if len(sys.argv) > 6 else ""

    data = open(base, "rb").read()
    k = open(kern, "rb").read()
    ramdisk = open(rd, "rb").read()
    dd = open(dtb, "rb").read()

    page = u32(data, 36)
    hv = u32(data, 40)
    kaddr = u32(data, 12)
    raddr = u32(data, 20)
    taddr = u32(data, 32)
    dsz = u32(data, 1648) if hv >= 2 else 0
    daddr = struct.unpack_from("<Q", data, 1652)[0] if hv >= 2 else 0
    cmd = data[64:64 + 512].split(b"\x00", 1)[0].decode(errors="replace")

    print("base: page=%d hv=%d kaddr=0x%x raddr=0x%x taddr=0x%x dtb_size=%d dtb_addr=%s"
          % (page, hv, kaddr, raddr, taddr, dsz, daddr))
    print("base cmdline: %r" % cmd)

    hdr = bytearray(data[:page])
    struct.pack_into("<I", hdr, 8, len(k))       # kernel_size
    struct.pack_into("<I", hdr, 16, len(ramdisk))  # ramdisk_size
    struct.pack_into("<I", hdr, 24, 0)           # second_size = 0
    if cmdline:
        cb = (cmdline.encode() + b"\x00")[:512]
        hdr[64:64 + 512] = b"\x00" * 512
        hdr[64:64 + len(cb)] = cb
    if hv >= 2:
        struct.pack_into("<I", hdr, 1648, len(dd))  # dtb_size

    buf = bytearray()
    buf += hdr
    buf += k
    buf += b"\x00" * ((page - len(buf) % page) % page)
    buf += ramdisk
    buf += b"\x00" * ((page - len(buf) % page) % page)
    if hv >= 2:
        buf += dd
        buf += b"\x00" * ((page - len(buf) % page) % page)
    # Do not pad to base image size; AVB footer (if any) should be added
    # explicitly after packing (e.g. avbtool add_hash_footer).

    open(out, "wb").write(buf)
    print("WROTE %s: %d bytes (kernel %d, ramdisk %d, dtb %d)"
          % (out, len(buf), len(k), len(ramdisk), len(dd)))

    v = open(out, "rb").read()
    voff = page + au(len(k), page) + au(len(ramdisk), page)
    print("verify: dtb_off=%d (0x%x) fdt_magic=%s totalsize=%d"
          % (voff, voff, v[voff:voff + 4].hex(),
             struct.unpack_from(">I", v, voff + 4)[0]))


main()
