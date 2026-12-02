# cloudbsd/: build and test support of the CloudBSD Mesa fork

See `../FORK-NOTES.md` for what this fork is and why it exists. It is private
and never submitted upstream.

## What is here

| File | Purpose |
|---|---|
| `make.sh` | the logic behind the top-level `Makefile` |
| `preflight.sh` | the tool check (`make preflight`, `JSON=1` for `--json`) |
| `tests/nvk-nvrm-probe.c` | lists Vulkan devices as JSON Lines and tries `vkCreateDevice` |
| `tests/nvk-nvrm-compute.c` | the compute dispatch proof, one JSON Lines object per step |
| `tests/nvkmd-nvrm-test.c` | unit tests of the backend against libnvrm's fake backend |
| `tests/test-make-checks.sh` | checks `make.sh` check-command exit codes with fixture files |

## Build and test (FreeBSD, normal user)

```
make install-deps            # pkg install of the build dependencies (asks first)
make build NVRM_SRC=/path/to/nvidia-gb10-freebsd
make test
```

`make build` builds libnvrm from `NVRM_SRC/lib/libnvrm`, then NVK with
`-Dvulkan-drivers=nvk -Dnvk-kmd=nvrm`, then the probes. NVK and its ICD are
installed under `WORK/prefix`. `make test` runs on libnvrm's **fake backend**
(`NVRM_BACKEND=fake`, profiles `discrete` and `unified`), so it needs no GPU
and no nvidia driver. It also fails if an installed file name, the installed
ICD or the program output says "nouveau".

## nvk-nvrm-probe and nvk-nvrm-compute

```
VK_ICD_FILENAMES=WORK/prefix/share/vulkan/icd.d/nvk_nvrm_icd.aarch64.json \
NVK_I_WANT_A_BROKEN_VULKAN_DRIVER=1 nvk-nvrm-probe
```

`WORK` is the build directory. The machine architecture is part of the ICD
file name: `aarch64` on arm64 and `x86_64` on amd64.

`nvk-nvrm-probe` prints one JSON object per physical device (schema
`nvk-nvrm-probe/2`; /2 dropped the field `stubMessage` of /1) with the fields `vulkaninfo --summary` shows (API and
driver version, type, driver id, name and info, vendor and device id, queue
families, memory heaps and types) and the `vkCreateDevice` result. Exit
status: 0 when the devices were probed, 1 when no instance could be made, and
2 when there is no device.

`nvk-nvrm-compute` is the smallest compute proof: a Vulkan compute shader
writes `3 * i + 7` into a host-visible buffer, the fence completes, and the
buffer is read back. It prints one JSON Lines object per step (schema
`nvk-nvrm-compute/1`): the step, its `VkResult` and, for a failure, the
reason; the last object is the verdict. Exit status: 0 the buffer is right,
1 a step failed, 2 no device, 3 the dispatch completed but the buffer is
wrong, 4 a bad command line. `--submit-only` skips the buffer check: libnvrm's fake backend runs no
NVK shader (its engine faults any program but its own, error notifier 13), so
`make test` asserts the path up to the engine there: the pipeline is built, the
command buffer recorded, and the submit reaches the channel and gets that one
fault. The completed dispatch and the data check run on the card (the test-boot row `nvk-nvrm-vulkan` in
nvidia-gb10-freebsd). The shader source is `tests/nvk-nvrm-compute.comp`; its
SPIR-V is kept as words in the program.

## The backend

The nvkmd `nvrm` backend (`src/nouveau/vulkan/nvkmd/nvrm/`) runs NVK on
libnvrm, with no nouveau kernel driver and no DRM render node:

| File | What it does |
|---|---|
| `nvkmd_nvrm_pdev.c` | enumeration; `nv_device_info` from libnvrm |
| `nvkmd_nvrm_dev.c` | one libnvrm client per device; error reporting |
| `nvkmd_nvrm_mem.c` | memory objects, each with a VA bound over all of it; CPU maps |
| `nvkmd_nvrm_va.c` | VA ranges; binds, with splitting of a partly unbound range |
| `nvkmd_nvrm_ctx.c` | one GPFIFO channel per context; exec; CPU-side waits and signals |
| `nvkmd_nvrm_sync.c` | the binary sync the timeline sync of the runtime is made from |

Waits and signals run on the CPU: a signal waits for the GPU to finish the
work submitted so far and then signals the sync. The GPU timestamp is the host
clock, and zcull, tiled allocation, dma-buf, placed maps and overmap are off:
libnvrm lacks, in turn, four zcull values, the hardware's PTE kind numbers,
dma-buf, and a map that replaces a mapping the caller owns.

### Host-visible video memory (the BAR)

The backend reports a BAR size (`bar_size_B`, which makes a device-local,
host-visible memory type) only when libnvrm's capability 6,
`os_device_wc_active`, is reported **and is 0**. The capability is the OS
layer's read-only sysctl `hw.nvidia.altra_device_wc_active` (libnvrm
`nvrm_rm.c`, `read_sysctls()`, name `NVRM_SYSCTL_WC` in `nvrm_rm_sys.h`; the
man page `nvrm.3`, the `altra` fake profile). 1 means write-combining falls
back to Device-nGnRE on arm64 (the Ampere Altra: only aligned accesses of 1,
2, 4 and 8 bytes survive, and NVK copies with `memcpy`); 0 means the BAR is
mapped write-combined. The kernel module registers that sysctl in
`os_arm64_bar_wc_init()` (nvidia-gb10-freebsd `patches/patch-nvidia_nvidia_os.c`),
inside `#if defined(__aarch64__)`.

- arm64: the capability is reported. 0 gives host-visible VRAM; 1 hides the
  BAR.
- amd64: the module does not register the sysctl, so libnvrm answers
  "not reported" and the BAR is **hidden** (fail closed). This is not a
  defect, but it is a lost resizable-BAR path: no host-visible VRAM there, and
  every mappable `LOCAL` object goes to system memory. A host-visible BAR on
  amd64 needs the OS layer to report capability 6 as 0 first.

`make test` checks this on the probe's output with `make.sh no-host-visible-vram FILE`
(exit 0 holds, 1 a host-visible device-local type, named on stderr, 2 nothing to
judge: not JSON, no `memoryTypes`, non-integer flags or no VRAM type).

With the BAR hidden, memory that asks for `LOCAL | CAN_MAP` is placed in
system memory (`nvkmd_nvrm_mem.c`), and memory that names `VRAM` keeps VRAM
and its CPU map is refused (`VK_ERROR_MEMORY_MAP_FAILED`), never trapped on.

`make test` builds and runs `nvkmd_nvrm_test` (every operation and every
error path of the backend against libnvrm's fake backend, which needs
`libnvrm.a` in the libnvrm build directory), then `vulkaninfo --summary`, the
probes and the failure rows on the fake backend. Design: nvidia-gb10-freebsd
`mesa/nvk-nvrm/DESIGN.md` (#2379).
