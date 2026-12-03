#!/usr/bin/env bash
set -euo pipefail

accel=kvm
irqchips=(on split)
cpu=host
if [[ ${1:-} == --tcg ]]; then
    shift
    accel=tcg
    irqchips=(tcg)
    cpu=max
fi
if (( $# != 2 )); then
    echo "Usage: $0 [--tcg] SMP-DEFAULT-ISO LOG-DIRECTORY" >&2
    exit 2
fi

iso=$1
logdir=$2
test -f "$iso"
mkdir -p -- "$logdir"
qemu=${QEMU_X2APIC:-qemu-system-x86_64}
low_cpus=8
high_cpus=8
online=$((low_cpus + high_cpus))
mask=$(printf '0x%x' "$(((1 << online) - 1))")
high_devices=()
for ((offset = 0; offset < high_cpus; ++offset)); do
    high_devices+=(-device "$cpu-x86_64-cpu,socket-id=$((128 + offset / 2)),core-id=0,thread-id=$((offset % 2))")
done

for slots in 264 512; do
    for irqchip in "${irqchips[@]}"; do
        machine=q35,accel=$accel
        cpu_options=$cpu,+x2apic
        if [[ $accel == kvm ]]; then
            machine+=,kernel-irqchip=$irqchip
        else
            cpu_options+=,enforce
        fi
        log=$logdir/x2apic-$slots-$irqchip
        rm -f -- "$log.serial"
        if ! timeout 90s "$qemu" -machine "$machine" \
                -cpu "$cpu_options" -m 256M \
                -smp "$low_cpus,maxcpus=$slots,sockets=$((slots / 2)),cores=1,threads=2" \
                "${high_devices[@]}" \
                -cdrom "$iso" -boot d -display none -serial "file:$log.serial" \
                -monitor none -nic none -no-reboot >"$log.qemu" 2>&1; then
            cat "$log.qemu" >&2
            exit 1
        fi
        for ((offset = 0; offset < high_cpus; ++offset)); do
            apic_id=$(printf '%x' "$((256 + offset))")
            if ! grep -Fq "CPU $((low_cpus + offset)) - APIC ID $apic_id " "$log.serial"; then
                echo "FAIL: missing APIC ID $apic_id ($log.serial)" >&2
                exit 1
            fi
        done
        if ! grep -Fq 'APIC: x2APIC mode' "$log.serial" ||
           ! grep -Fwq "unbound workers sampled CPU slots mask $mask" "$log.serial" ||
           ! grep -qw 'gnumach-test-success-and-reboot: test module-smp-default exit code 0' "$log.serial"; then
            echo "FAIL: $slots CPU slots, $accel/$irqchip ($log.serial)" >&2
            exit 1
        fi
        echo "PASS: $online online CPUs in $slots slots, $accel/$irqchip ($log.serial)"
    done
done
