#!/usr/bin/env bash
set -euo pipefail

if (( $# != 3 )); then
    echo "Usage: $0 ARCH MIG-SOURCE BUILD-DIRECTORY" >&2
    exit 2
fi

arch=$1
mach_src=$(cd "$(dirname -- "$0")/.." && pwd -P)
mig_src=$(cd "$2" && pwd -P)
mkdir -p -- "$3"
build_dir=$(cd "$3" && pwd -P)
mkdir -- "$build_dir/mach" "$build_dir/mig"
jobs=${JOBS:-2}
target=$arch-linux-gnu
cc_flags=
mach_args=()
ncpus=4
test_args=()

case $arch in
    i386|x86_64)
        target=x86_64-linux-gnu
        mach_args+=(--enable-device-drivers=qemu)
        test_args+=("QEMU_SMP_CPUS=4" "GRUB_MKRESCUE=grub-mkrescue -d ${GRUB_PC_MODULES:-/usr/lib/grub/i386-pc}")
        if [[ $arch == i386 ]]; then
            cc_flags=-m32
            linker='ld -m elf_i386'
            if [[ ${QEMU_KVM_APIC_TESTS:-0} == 1 ]]; then
                ncpus=16
            fi
        else
            cc_flags=-m64
            linker=ld
            ncpus=16
            test_args+=("QEMU_X86_MEMORY=256")
        fi
        ;;
    aarch64|loongarch64) linker=$target-ld ;;
    riscv64)
        linker=$target-ld
        cc_flags='-march=rv64gc -mabi=lp64d'
        ;;
    mips64el)
        target=mips64el-linux-gnuabi64
        linker=$target-ld
        cc_flags=-mabi=64
        ;;
    *) echo "Unsupported architecture: $arch" >&2; exit 2 ;;
esac

compiler=$target-gcc
native=$(gcc -dumpmachine)
headers=$build_dir/mach/tests/include-mach/usr/include
mig="$build_dir/mig/mig -migcom $build_dir/mig/migcom"

(
    cd "$build_dir/mach"
    "$mach_src/configure" --build="$native" --host="$arch-unknown-gnu" \
        --enable-ncpus="$ncpus" "${mach_args[@]}" CC="$compiler${cc_flags:+ $cc_flags}" LD="$linker" \
        OBJCOPY="$target-objcopy" MIG="$mig" USER_MIG="$mig" --prefix=/usr
    make -j"$jobs" prepare-test
) 2>&1 | tee "$build_dir/mach-configure.log"

(
    cd "$build_dir/mig"
    "$mig_src/configure" --build="$native" --target="$target" \
        TARGET_CPPFLAGS="-I$headers" TARGET_CFLAGS="$cc_flags"
    make -j"$jobs"
) 2>&1 | tee "$build_dir/mig-build.log"

make -C "$build_dir/mig" -j"$jobs" check 2>&1 | tee "$build_dir/mig-check.log"
make -C "$build_dir/mach" -j"$jobs" gnumach 2>&1 | tee "$build_dir/mach-build.log"
export MACH_TEST_CPUS=4
make -C "$build_dir/mach" -j"$jobs" check "${test_args[@]}" 2>&1 | tee "$build_dir/mach-check.log"
cp "$build_dir/mach/tests/test-smp.raw" "$build_dir/smp-split.log"
cp "$build_dir/mach/tests/test-smp-default.raw" "$build_dir/smp-shared.log"
if [[ $arch == i386 || $arch == x86_64 ]]; then
    kernel=$build_dir/mach/gnumach
    module=$build_dir/mach/tests/module-hello
    dual_ioapic_args=()
    if [[ $arch == x86_64 ]]; then
        boot_kernel=$build_dir/mach/gnumach-elf32
        "$target-objcopy" -O elf32-i386 --strip-all "$kernel" "$boot_kernel"
        dual_ioapic_args+=(--qemu qemu-system-x86_64 --boot-kernel "$boot_kernel")
    fi
    for eoi in broadcast directed legacy-directed; do
        python3 "$mach_src/tests/check-dual-ioapic.py" \
            "$kernel" "$module" "${dual_ioapic_args[@]}" \
            --eoi "$eoi" --log-dir "$build_dir/dual-ioapic/$eoi" 2>&1 |
            tee "$build_dir/dual-ioapic-$eoi.log"
    done
    if [[ $arch == x86_64 ]]; then
        for destination in ap-destination high-bsp-destination; do
            python3 "$mach_src/tests/check-dual-ioapic.py" \
                "$kernel" "$module" "${dual_ioapic_args[@]}" \
                "--$destination" --log-dir "$build_dir/dual-ioapic/$destination" 2>&1 |
                tee "$build_dir/dual-ioapic-$destination.log"
        done
    fi
    if [[ ${QEMU_KVM_APIC_TESTS:-0} == 1 ]]; then
        for destination in kvm-high-destination vtd-high-destination vtd-auto; do
            destination_args=("--$destination")
            if [[ $destination == vtd-auto ]]; then
                destination_args+=(--vtd-high-destination)
            fi
            python3 "$mach_src/tests/check-dual-ioapic.py" \
                "$kernel" "$module" --qemu "qemu-system-$arch" \
                --grub-directory "${GRUB_PC_MODULES:-/usr/lib/grub/i386-pc}" \
                "${destination_args[@]}" --online-cpus 16 \
                --log-dir "$build_dir/dual-ioapic/$destination" 2>&1 |
                tee "$build_dir/dual-ioapic-$destination.log"
        done
    fi
    python3 "$mach_src/tests/check-dual-ioapic.py" \
        "$kernel" "$module" "${dual_ioapic_args[@]}" \
        --lapic-override --log-dir "$build_dir/dual-ioapic/lapic-override" 2>&1 |
        tee "$build_dir/lapic-override.log"
fi
if [[ $arch == x86_64 ]]; then
    make -C "$build_dir/mach" -j"$jobs" tests/test-smp-default.iso \
        "${test_args[@]}" QEMU_SMP_CPUS=16 2>&1 | tee "$build_dir/x2apic-iso.log"
    bash "$mach_src/tests/check-x2apic.sh" --tcg \
        "$build_dir/mach/tests/test-smp-default.iso" "$build_dir/x2apic" 2>&1 |
        tee "$build_dir/x2apic.log"
    if [[ ${QEMU_KVM_APIC_TESTS:-0} == 1 ]]; then
        bash "$mach_src/tests/check-x2apic.sh" \
            "$build_dir/mach/tests/test-smp-default.iso" "$build_dir/x2apic" 2>&1 |
            tee "$build_dir/x2apic-kvm.log"
    fi
fi
