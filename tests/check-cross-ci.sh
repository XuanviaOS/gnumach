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
mach_args=(--enable-ncpus=4)
test_args=()
smp=yes

case $arch in
    i386|x86_64)
        target=x86_64-linux-gnu
        mach_args=(--enable-device-drivers=qemu)
        test_args+=("GRUB_MKRESCUE=grub-mkrescue -d ${GRUB_PC_MODULES:-/usr/lib/grub/i386-pc}")
        smp=no
        if [[ $arch == i386 ]]; then
            cc_flags=-m32
            linker='ld -m elf_i386'
        else
            cc_flags=-m64
            linker=ld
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
        "${mach_args[@]}" CC="$compiler${cc_flags:+ $cc_flags}" LD="$linker" \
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
if [[ $smp == yes ]]; then
    export MACH_TEST_CPUS=4 MACH_TEST_DEFAULT_PSET=0
fi
make -C "$build_dir/mach" -j"$jobs" check "${test_args[@]}" 2>&1 | tee "$build_dir/mach-check.log"
if [[ $smp == yes ]]; then
    cp "$build_dir/mach/tests/test-smp.raw" "$build_dir/smp-split.log"
    MACH_TEST_CPUS=4 MACH_TEST_DEFAULT_PSET=1 make -C "$build_dir/mach" run-smp \
        2>&1 | tee "$build_dir/smp-shared.log"
fi
