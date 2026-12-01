import os
import struct
import sys
import zlib


SECTOR_SIZE = 512
ENTRY_SIZE = 128
ENTRY_COUNT = 128
LINUX_DATA = bytes.fromhex("af3dc60f838472478e793d69d8477de4")
PARTITION_ID = bytes.fromhex("67452301ab89efcd123456789abcdef0")
DISK_ID = bytes.fromhex("1032547698badcfe0123456789abcdef")


def write_sector(disk, sector, data):
    disk.seek(sector * SECTOR_SIZE)
    disk.write(data)


def mbr(disk, *partitions):
    data = bytearray(SECTOR_SIZE)
    for index, (part_type, start, count) in enumerate(partitions):
        struct.pack_into("<B3xB3xII", data, 446 + index * 16, 0, part_type,
                         start, count)
    data[510:] = b"\x55\xaa"
    write_sector(disk, 0, data)


def gpt(disk, start, count, corrupt=False):
    sectors = os.fstat(disk.fileno()).st_size // SECTOR_SIZE
    entries = bytearray(ENTRY_COUNT * ENTRY_SIZE)
    struct.pack_into("<16s16sQQ", entries, 0, LINUX_DATA, PARTITION_ID,
                     start, start + count - 1)
    if not corrupt:
        struct.pack_into("<16s16sQQ", entries, (ENTRY_COUNT - 1) * ENTRY_SIZE,
                         LINUX_DATA, PARTITION_ID[::-1], start + 32,
                         start + 32 + count - 1)
    table_sectors = len(entries) // SECTOR_SIZE
    mbr(disk, (0xEE, 1, min(sectors - 1, (1 << 32) - 1)))

    def write_header(current, alternate, table):
        header = bytearray(SECTOR_SIZE)
        struct.pack_into("<8sIIIIQQQQ16sQIII", header, 0, b"EFI PART", 0x10000,
                         92, 0, 0, current, alternate, 2 + table_sectors,
                         sectors - 2 - table_sectors, DISK_ID, table,
                         ENTRY_COUNT, ENTRY_SIZE, zlib.crc32(entries))
        struct.pack_into("<I", header, 16, zlib.crc32(header[:92]))
        write_sector(disk, current, header)

    backup = sectors - 1 - table_sectors
    write_header(1, sectors - 1, 2)
    write_header(sectors - 1, 1, backup)
    write_sector(disk, backup, entries)
    if corrupt:
        entries[56] ^= 1
    write_sector(disk, 2, entries)


def main():
    writable, readonly, large = sys.argv[1:]
    with open(writable, "r+b") as disk:
        mbr(disk, (0x83, 8, 16), (0x83, 48, 16), (0x83, 56, 16))
        write_sector(disk, 8, b"M" * SECTOR_SIZE)
    with open(readonly, "r+b") as disk:
        gpt(disk, 40, 16, corrupt=True)
    with open(large, "r+b") as disk:
        start = (1 << 32) + 32
        gpt(disk, start, 16)
        write_sector(disk, start, b"G" * SECTOR_SIZE)
        write_sector(disk, start + 32, b"H" * SECTOR_SIZE)


if __name__ == "__main__":
    main()
