#!/usr/bin/env python3
import argparse
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import shutil
import socket
import subprocess
import tempfile
import time


def wait_for(predicate, description, seconds=10):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        value = predicate()
        if value:
            return value
        time.sleep(0.02)
    raise RuntimeError(f"timed out waiting for {description}")


def connect_socket(path):
    wait_for(path.exists, path.name)
    connection = socket.socket(socket.AF_UNIX)
    connection.settimeout(5)
    connection.connect(str(path))
    return connection


def secondary_ioapic(path):
    with connect_socket(path) as connection, connection.makefile("rwb") as qmp:
        json.loads(qmp.readline())

        def execute(command, **arguments):
            request = {"execute": command, "arguments": arguments}
            qmp.write(json.dumps(request).encode() + b"\n")
            qmp.flush()
            while True:
                reply = json.loads(qmp.readline())
                if "error" in reply:
                    raise RuntimeError(reply["error"])
                if "return" in reply:
                    return reply["return"]

        execute("qmp_capabilities")
        devices = execute("qom-list", path="/machine/unattached")
        ioapics = [device["name"] for device in devices
                   if device["type"] == "child<ioapic>"]
        if len(ioapics) != 1:
            raise RuntimeError(f"cannot identify the second I/O APIC: {ioapics}")
        return "/machine/unattached/" + ioapics[0]


def run(args, workdir):
    serial = workdir / "serial.log"
    debugger = workdir / "gdb"
    qtest_path = workdir / "qtest"
    qmp_path = workdir / "qmp"
    high_destination = args.kvm_high_destination or args.vtd_high_destination
    machine = ("q35,accel=kvm,kernel-irqchip=split" if high_destination else
               "microvm,accel=tcg,acpi=on,ioapic2=on,pit=on,rtc=on")
    kernel_args = "console=com0 noreboot"
    if args.vtd_high_destination and not args.vtd_auto:
        kernel_args += " mach-irq-remap=on"
    command = [args.qemu, "-machine", machine, "-m", "256M", "-display", "none", "-serial", f"file:{serial}",
               "-trace", "enable=ioapic_mem_write",
               "-monitor", "none", "-S", "-gdb", f"unix:{debugger},server=on,wait=off",
               "-qtest", f"unix:{qtest_path},server=on,wait=off",
               "-qmp", f"unix:{qmp_path},server=on,wait=off"]
    if args.grub_directory:
        tree = workdir / "iso-tree"
        grub = tree / "boot" / "grub"
        grub.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(args.kernel, grub.parent / "gnumach")
        shutil.copyfile(args.module, grub.parent / "module-hello")
        (grub / "grub.cfg").write_text(f"multiboot /boot/gnumach {kernel_args}\n"
                                    "module /boot/module-hello module-hello "
                                    "'${host-port}' '${device-port}' '$(task-create)'\nboot\n")
        iso = workdir / "boot.iso"
        with (workdir / "grub.log").open("wb") as output:
            subprocess.run(["grub-mkrescue", "-d", str(args.grub_directory), "-o", str(iso), str(tree)],
                           check=True, stdout=output, stderr=subprocess.STDOUT)
        command += ["-cdrom", str(iso), "-boot", "d"]
    else:
        command += ["-kernel", str(args.boot_kernel or args.kernel), "-append", kernel_args,
                    "-initrd", f"{args.module} ${{host-port}} ${{device-port}} $(task-create)"]
    if high_destination:
        extended_id = "-" if args.vtd_high_destination else "+"
        target = "i386" if Path(args.qemu).name == "qemu-system-i386" else "x86_64"
        command += ["-nic", "none", "-cpu", f"host,+x2apic,{extended_id}kvm-msi-ext-dest-id",
                    "-smp", f"{args.online_cpus - 1},maxcpus=260,sockets=130,cores=1,threads=2",
                    "-device", f"host-{target}-cpu,socket-id=128,core-id=0,thread-id=0"]
    if args.vtd_high_destination:
        command += ["-device", "intel-iommu,intremap=on,eim=on"]
    if args.eoi == "legacy-directed":
        command += ["-global", "ioapic.version=0x11"]
    if args.ap_destination or args.high_bsp_destination:
        command += ["-smp", "2"]
    override_madt = ""
    if args.lapic_override:
        command += ["-cpu", "max,-x2apic"]
        override_madt = """
thbreak acpi_validate_table
continue
python
def fix_checksum(table):
    table[9] = 0
    table[9] = -sum(table) & 255

root_address = int(gdb.parse_and_eval('address'))
root_size = int(gdb.parse_and_eval('header->length'))
guest = gdb.selected_inferior()
gdb.execute('maintenance packet Qqemu.PhyMemMode:1')
try:
    root = bytearray(guest.read_memory(root_address, root_size))
    width = {b'RSDT': 4, b'XSDT': 8}[bytes(root[:4])]
    for offset in range(36, len(root), width):
        table_address = int.from_bytes(root[offset:offset + width], 'little')
        header = bytes(guest.read_memory(table_address, 36))
        if header[:4] != b'APIC':
            continue
        madt = bytearray(guest.read_memory(table_address, int.from_bytes(header[4:8], 'little')))
        madt += bytes((5, 12, 0, 0)) + int.from_bytes(madt[36:40], 'little').to_bytes(8, 'little')
        madt[36:40] = bytes(4)
        madt[4:8] = len(madt).to_bytes(4, 'little')
        fix_checksum(madt)
        scratch = table_address & ~0xfff
        if scratch + len(madt) > table_address or any(guest.read_memory(scratch, len(madt)).tobytes()):
            raise gdb.GdbError('No empty space at the start of the firmware page')
        guest.write_memory(scratch, madt)
        root[offset:offset + width] = scratch.to_bytes(width, 'little')
        fix_checksum(root)
        guest.write_memory(root_address, root)
        break
    else:
        raise gdb.GdbError('MADT fixture could not find the original MADT')
finally:
    gdb.execute('maintenance packet Qqemu.PhyMemMode:0')
end
"""
    with (workdir / "qemu.log").open("wb") as output:
        qemu = subprocess.Popen(command, stdout=output, stderr=subprocess.STDOUT)
        try:
            ioapic = ("/machine/q35/ioapic" if high_destination else
                      secondary_ioapic(qmp_path))
            wait_for(debugger.exists, "GDB socket")

            def gdb(name, commands):
                script = workdir / f"{name}.gdb"
                script.write_text(f"set confirm off\ntarget remote {debugger}\n"
                                  + commands + "\ndetach\n")
                with (workdir / f"{name}.log").open("wb") as output:
                    subprocess.run([args.gdb, "-nx", "-batch", str(args.kernel),
                                    "-x", str(script)], check=True, timeout=20,
                                   stdout=output, stderr=subprocess.STDOUT)

            version = 0x11 if args.eoi == "legacy-directed" else 0x20
            check_version = f"""
set $secondary = apic_data.ioapic_list[1].ioapic
set variable $secondary->select.r = 1
if ($secondary->window.r & 0xff) != {version}
    quit 1
end"""

            high_bsp_destination = "set variable bsp_apic_id = 0x100\n" if args.high_bsp_destination else ""
            if high_destination:
                pins = ((17, 17),)
                automatic = """thbreak ioapic_configure
continue
set variable ioapic_destination_limit = 0
""" if args.vtd_auto else ""
                direct_limit = 0 if args.vtd_auto else 0xff
                mode_check = f"""if !ioapic_vtd_remap || ioapic_destination_limit != {direct_limit}
    quit 1
end
set $primary = apic_data.ioapic_list[0].ioapic
set variable $primary->select.r = 0x33
if ($primary->window.r & 0xffff0000) != ((17 << 17) | (1 << 16))
    quit 1
end
if unit_count != 1 || irq_units[17] != controller_units[0]
    quit 1
end
if controller_units[0]->ir_table[17].source != (0x40000 | controllers[0].source_id)
    quit 1
end""" if args.vtd_high_destination else """if ioapic_destination_limit != 0x8000
    quit 1
end"""
                gdb("routes", automatic + f"""hbreak startrtclock
continue
{mode_check}
if cpu_apic_ids[{args.online_cpus - 1}] != 0x100
    quit 1
end
if !irq_routes[17].valid || irq_routes[17].controller != 0 || irq_routes[17].pin != 17
    quit 1
end
if irqinfo[17].trigger != 1
    quit 1
end""")
            else:
                pins = ((5, 1), (98, 2))
                gdb("routes", override_madt + """hbreak ioapic_configure
continue
""" + high_bsp_destination + """if apic_data.nioapics != 2 || apic_data.ioapic_list[1].gsi_base != 24
    quit 1
end
set variable apic_data.ioapic_list[1].gsi_base = 96
set variable apic_data.irq_override_list[0].irq = 0
set variable apic_data.irq_override_list[0].gsi = 2
set variable apic_data.irq_override_list[0].flags = 0
set variable apic_data.irq_override_list[1].irq = 5
set variable apic_data.irq_override_list[1].gsi = 97
set variable apic_data.irq_override_list[1].flags = 13
set variable apic_data.nirqoverride = 2
delete breakpoints
hbreak startrtclock
continue
if !irq_routes[0].valid || irq_routes[0].controller != 0 || irq_routes[0].pin != 2
    quit 1
end
if !irq_routes[5].valid || irq_routes[5].controller != 1 || irq_routes[5].pin != 1
    quit 1
end
if irq_routes[97].valid || irqinfo[5].trigger != 1 || irqinfo[5].vector != 0x35
    quit 1
end
if !irq_routes[98].valid || irq_routes[98].controller != 1 || irq_routes[98].pin != 2
    quit 1
end
if irqtab.irq[98] != 98 || irqinfo[98].trigger != 1 || irqinfo[98].vector != 0x92
    quit 1
end
call (void)ioapic_toggle(5, 1)""" + check_version)

            wait_for(lambda: serial.exists() and b"task loaded:" in serial.read_bytes(),
                     "the Mach bootstrap task")
            if high_destination:
                gdb("online-cpus", f"""if machine_info.avail_cpus != {args.online_cpus}
    quit 1
end
if !machine_slot[{args.online_cpus - 1}].running
    quit 1
end""")
            if args.high_bsp_destination and b"LAPIC timer configured on cpu0" not in serial.read_bytes():
                raise RuntimeError("BSP with an out-of-range destination did not use its local timer")

            def count_interrupts(irq):
                pattern = rb"(?m)^\r?intnull\(" + str(irq).encode() + rb"\)\r?$"
                return len(re.findall(pattern, serial.read_bytes()))

            with connect_socket(qtest_path) as connection, connection.makefile("rwb") as qtest:
                def set_pin(pin, level):
                    qtest.write(f"set_irq_in {ioapic} unnamed-gpio-in {pin} {level}\n".encode())
                    qtest.flush()
                    reply = qtest.readline()
                    if reply != b"OK\n":
                        raise RuntimeError(f"cannot set I/O APIC pin: {reply!r}")

                def probe_destination(name, irq, pin, thread, route_irq):
                    with ThreadPoolExecutor(max_workers=1) as executor:
                        probe = executor.submit(gdb, name, f"""thread 1
{route_irq}
call (void)ioapic_toggle({irq}, 0)
hbreak ioapic_irq_eoi if irq == {irq}
printf "CPU delivery probe armed\\n"
continue
if $_thread != {thread}
    quit 1
end
delete breakpoints
finish
call (void)ioapic_toggle({irq}, 1)""")
                        probe_log = workdir / f"{name}.log"
                        wait_for(lambda: probe.done() or (probe_log.exists() and
                                 b"CPU delivery probe armed" in probe_log.read_bytes()), name)
                        set_pin(pin, 1)
                        try:
                            probe.result(timeout=22)
                        finally:
                            set_pin(pin, 0)

                for irq, pin in pins:
                    set_pin(pin, 1)
                    time.sleep(0.15)
                    if count_interrupts(irq):
                        raise RuntimeError(f"masked IRQ {irq} was delivered")
                    set_pin(pin, 0)

                    if high_destination or ((args.ap_destination or args.high_bsp_destination) and irq == 5):
                        route_irq = (f"call (void)ioapic_route_user_irq({irq})"
                                     if args.ap_destination or high_destination else "")
                        if high_destination:
                            route_high = (f"set variable next_irq_cpu = {args.online_cpus - 1}\n"
                                          + route_irq)
                            probe_destination("ap-destination", irq, pin, args.online_cpus,
                                              route_high)
                        else:
                            probe_destination("ap-destination", irq, pin, 2, route_irq)
                        if args.vtd_high_destination:
                            route_bsp = "set variable next_irq_cpu = 0\n" + route_irq
                            probe_destination("vtd-move-back", irq, pin, 1, route_bsp)

                    gdb(f"unmask-{irq}", f"call (void)ioapic_toggle({irq}, 0)")
                    for pulse in range(2):
                        baseline = count_interrupts(irq)
                        set_pin(pin, 1)
                        wait_for(lambda: count_interrupts(irq) >= baseline + 2,
                                 f"repeated delivery after EOI on IRQ {irq}, pulse {pulse + 1}")
                        set_pin(pin, 0)
                        time.sleep(0.10)
                        baseline = count_interrupts(irq)
                        time.sleep(0.15)
                        if count_interrupts(irq) != baseline:
                            raise RuntimeError(f"IRQ {irq} continued after deassertion")

                    gdb(f"mask-{irq}", f"call (void)ioapic_toggle({irq}, 1)")
                    baseline = count_interrupts(irq)
                    set_pin(pin, 1)
                    time.sleep(0.15)
                    if count_interrupts(irq) != baseline:
                        raise RuntimeError(f"IRQ {irq} was delivered after masking again")
                    set_pin(pin, 0)

                    if args.eoi == "broadcast":
                        continue

                    name = f"directed-eoi-{irq}"
                    with ThreadPoolExecutor(max_workers=1) as executor:
                        probe = executor.submit(gdb, name, f"""call (void)ioapic_toggle({irq}, 0)
hbreak ioapic_irq_eoi if irq == {irq}
printf "EOI probe armed\\n"
continue
delete breakpoints
hbreak lapic_read_register if offset == 0xf0
continue
return (unsigned int)0x11ff
delete breakpoints
finish
call (void)ioapic_toggle({irq}, 1)""")
                        probe_log = workdir / f"{name}.log"
                        wait_for(lambda: probe.done() or (probe_log.exists() and
                                 b"EOI probe armed" in probe_log.read_bytes()), name)
                        set_pin(pin, 1)
                        try:
                            probe.result(timeout=22)
                        finally:
                            set_pin(pin, 0)

                    vector = 0x30 + irq
                    trace = (workdir / "qemu.log").read_text()
                    if args.eoi == "directed":
                        if not re.search(rf"addr 0x40 .* val {vector:#x}$", trace, re.M):
                            raise RuntimeError(f"missing I/O APIC EOI write for IRQ {irq}")
                    else:
                        register = 0x10 + 2 * pin
                        writes = re.findall(rf"addr 0x10 regsel: {register:#x} .* val (0x[\da-f]+)$",
                                            trace, re.M)
                        modes = [int(value, 16) & 0x180ff for value in writes]
                        if (0x10000 | vector, 0x8000 | vector) not in zip(modes, modes[1:]):
                            raise RuntimeError(f"missing masked edge transition and restore for IRQ {irq}")
        finally:
            qemu.terminate()
            qemu.wait(timeout=5)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Check delivery on QEMU's secondary I/O APIC")
    parser.add_argument("kernel", type=lambda path: Path(path).resolve(strict=True))
    parser.add_argument("module", type=lambda path: Path(path).resolve(strict=True))
    loader = parser.add_mutually_exclusive_group()
    loader.add_argument("--boot-kernel", type=lambda path: Path(path).resolve(strict=True),
                        help="alternate kernel image for QEMU; use kernel for GDB symbols")
    loader.add_argument("--grub-directory", type=lambda path: Path(path).resolve(strict=True),
                        help="boot a GRUB ISO using PC modules from this directory")
    parser.add_argument("--qemu", default="qemu-system-i386")
    parser.add_argument("--gdb", default="gdb-multiarch")
    parser.add_argument("--eoi", choices=("broadcast", "directed", "legacy-directed"),
                        default="broadcast", help="also check directed EOI MMIO with GDB")
    parser.add_argument("--lapic-override", action="store_true",
                        help="take the xAPIC MMIO address only from a MADT override entry")
    destination = parser.add_mutually_exclusive_group()
    destination.add_argument("--ap-destination", action="store_true",
                             help="verify secondary I/O APIC delivery on an application processor")
    destination.add_argument("--high-bsp-destination", action="store_true",
                             help="simulate a BSP destination outside the I/O APIC address range")
    destination.add_argument("--kvm-high-destination", action="store_true",
                             help="exercise a physical destination ID of 0x100 under KVM split IRQ chip")
    destination.add_argument("--vtd-high-destination", action="store_true",
                             help="route a Q35 I/O APIC interrupt to APIC ID 0x100 through VT-d")
    parser.add_argument("--vtd-auto", action="store_true",
                        help="with VT-d, inject an empty direct destination range instead of forcing remapping")
    parser.add_argument("--online-cpus", type=int, default=2,
                        help="online CPU count for a high-destination test (2–16)")
    parser.add_argument("--log-dir", type=Path)
    arguments = parser.parse_args()
    if arguments.vtd_auto and not arguments.vtd_high_destination:
        parser.error("--vtd-auto requires --vtd-high-destination")
    if (arguments.kvm_high_destination or arguments.vtd_high_destination) and (
            arguments.eoi != "broadcast" or arguments.lapic_override):
        parser.error("high-destination tests require normal EOI and MADT settings")
    if not 2 <= arguments.online_cpus <= 16:
        parser.error("--online-cpus must be between 2 and 16")
    if arguments.online_cpus != 2 and not (arguments.kvm_high_destination or
                                            arguments.vtd_high_destination):
        parser.error("--online-cpus requires a high-destination test")
    if arguments.log_dir is None:
        output_dir = Path(tempfile.mkdtemp(prefix="mach-dual-ioapic-"))
    else:
        output_dir = arguments.log_dir.resolve()
        output_dir.mkdir(parents=True)
    print(f"Test logs: {output_dir}", flush=True)
    run(arguments, output_dir)
    if arguments.vtd_high_destination:
        board = "VT-d interrupt remapping"
    else:
        board = "KVM extended destination" if arguments.kvm_high_destination else "Secondary I/O APIC"
    print(f"{board} level delivery, {arguments.eoi} EOI and mask checks passed")
