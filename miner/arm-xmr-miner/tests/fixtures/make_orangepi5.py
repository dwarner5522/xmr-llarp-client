#!/usr/bin/env python3
"""Writes a fake /proc + /sys tree describing an Orange Pi 5 (RK3588S, 4x A55 + 4x A76, 8 GB).

    python3 tests/fixtures/make_orangepi5.py /tmp/opi5
    AXM_SYSROOT=/tmp/opi5 taskset -c 0-7 ./build/arm-xmr-miner --list-devices
"""
import os
import sys

root = sys.argv[1] if len(sys.argv) > 1 else "opi5-root"


def put(path, text, binary=False):
    full = os.path.join(root, path.lstrip("/"))
    os.makedirs(os.path.dirname(full), exist_ok=True)
    with open(full, "wb" if binary else "w") as f:
        f.write(text)


features = "fp asimd evtstrm aes pmull sha1 sha2 crc32 atomics fphp asimdhp cpuid asimdrdm lrcpc dcpop asimddp"
cpuinfo = []
for cpu in range(8):
    big = cpu >= 4
    cpuinfo.append(f"processor\t: {cpu}\nBogoMIPS\t: 48.00\nFeatures\t: {features}\nCPU implementer\t: 0x41\n"
                   f"CPU architecture: 8\nCPU variant\t: {'0x4' if big else '0x2'}\n"
                   f"CPU part\t: {'0xd0b' if big else '0xd05'}\nCPU revision\t: 0\n")
    base = f"/sys/devices/system/cpu/cpu{cpu}"
    put(f"{base}/cpu_capacity", "1024\n" if big else "414\n")
    put(f"{base}/cpufreq/cpuinfo_max_freq", "2400000\n" if big else "1800000\n")
    put(f"{base}/cpufreq/scaling_cur_freq", "2256000\n" if big else "1800000\n")
    put(f"{base}/topology/thread_siblings_list", f"{cpu}\n")
    put(f"{base}/cache/index0/level", "1\n")
    put(f"{base}/cache/index0/size", "64K\n" if big else "32K\n")
    put(f"{base}/cache/index1/level", "1\n")
    put(f"{base}/cache/index1/size", "64K\n" if big else "32K\n")
    put(f"{base}/cache/index2/level", "2\n")
    put(f"{base}/cache/index2/size", "512K\n" if big else "128K\n")
    put(f"{base}/cache/index3/level", "3\n")
    put(f"{base}/cache/index3/size", "3072K\n")
    put(f"{base}/cache/index3/shared_cpu_list", "0-7\n")
put("/proc/cpuinfo", "\n".join(cpuinfo))
put("/proc/device-tree/model", b"Orange Pi 5\0", binary=True)
put("/proc/device-tree/compatible", b"xunlong,orangepi-5\0rockchip,rk3588s\0", binary=True)
put("/proc/meminfo", "MemTotal:        8000000 kB\nMemFree:         7000000 kB\nMemAvailable:    7300000 kB\n"
                     "HugePages_Total:       0\nHugePages_Free:        0\nHugepagesize:       2048 kB\n")
put("/sys/kernel/mm/transparent_hugepage/enabled", "always [madvise] never\n")
for i, (name, mc) in enumerate([("soc-thermal", 52307), ("bigcore0-thermal", 54230), ("bigcore1-thermal", 53307),
                                ("littlecore-thermal", 51384), ("center-thermal", 50461), ("gpu-thermal", 48615),
                                ("npu-thermal", 49538)]):
    put(f"/sys/class/thermal/thermal_zone{i}/type", name + "\n")
    put(f"/sys/class/thermal/thermal_zone{i}/temp", f"{mc}\n")
print(f"wrote Orange Pi 5 fixture to {root}")
