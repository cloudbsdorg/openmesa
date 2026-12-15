# cloudbsd/: build and test support of the CloudBSD Mesa fork

See `../FORK-NOTES.md` for what this fork is and why it exists. It is private
and never submitted upstream.

## What is here

| File | Purpose |
|---|---|
| `make.sh` | the logic behind the top-level `Makefile`: reads the files of `make/` and runs one command |
| `make/common.sh`, `make/settings.sh` | the failure helper; the settings from `MK_*` (sources, build directory, jobs, yes), the package and tool lists and the usage text |
| `make/llvm.sh`, `make/llvm_native.sh` | the version check, the choice and the check of the `llvm-config`; the meson native file and the pkg-config directory |
| `make/host.sh` | the host: refusing root, the job count, the architecture and the paths of the build |
| `make/build.sh` | the commands `preflight`, `install-deps`, `configure` and `build` |
| `make/checks.sh` | the checks of `make test` (`no-nouveau`, `no-host-visible-vram`, `compute-faults-at-engine`, `draw-faults-at-engine`, `no-gallium-nouveau`) |
| `make/test.sh`, `make/clean.sh` | the commands `test` and `clean` |
| `preflight.sh` | the tool check (`make preflight`, `JSON=1` for `--json`) |
| `tests/nvk-nvrm-probe.c` | lists Vulkan devices as JSON Lines and tries `vkCreateDevice` |
| `tests/nvk-nvrm-compute.c` | the compute dispatch proof, one JSON Lines object per step |
| `tests/draw/` | the draw test `nvk-nvrm-draw`: a triangle, a full-screen quad and a depth test through a render pass and through dynamic rendering, the pixels checked exactly (`main.c` is main; `pixels.c` holds the expected image and the check, `pixels-test.c` tests that check on CPU-made images; `draw.vert`, `draw.frag` and their SPIR-V made into a header at build by `spv2h.sh`) |
| `tests/nvkmd/` | unit tests of the backend against libnvrm's fake backend, one file per concern (`nvkmd-nvrm-test.c` is main) |
| `tests/test-make-checks.sh` | checks `make.sh` check-command exit codes with fixture files |

## Build and test (FreeBSD, normal user)

```
make install-deps            # pkg install of the build dependencies (asks first)
sh cloudbsd/make.sh configure-tree   # set the Mesa build tree up with the chosen llvm-config
make build NVRM_SRC=/path/to/nvidia-gb10-freebsd
make test
```

`make.sh` takes one command: `preflight`, `install-deps`, `configure`,
`configure-tree`, `build`, `test`, `no-nouveau`, `no-gallium-nouveau`,
`no-host-visible-vram FILE`, `compute-faults-at-engine STATUS JSONL ERRLOG`,
`draw-faults-at-engine STATUS JSONL ERRLOG` or
`clean`. `configure-tree` configures only the Mesa build tree: it writes the
native file and runs `meson setup` (with `--reconfigure` when the tree was
set up with another `llvm-config`). `configure` prints the build options and
**configures nothing**: it writes no file and runs no `meson setup`.  Use
`configure-tree` (or `build`, which calls it) to set a tree up.

`make build` builds libnvrm from `NVRM_SRC/lib/libnvrm`, then NVK with
`-Dvulkan-drivers=nvk -Dnvk-kmd=nvrm`, then the probes. NVK and its ICD are
installed under `WORK/prefix`. `make test` runs on libnvrm's **fake backend**
(`NVRM_BACKEND=fake`, profiles `discrete` and `unified`), so it needs no GPU
and no nvidia driver. The fake profiles are test data that libnvrm links
only when built with `NVRM_FAKE_FIXTURES`; `make build` passes
`NVRM_SRC/tests/libnvrm/fixtures/nvrm_fake_profiles.c` (`make.sh fake-fixtures`
prints it and refuses when it is missing), and `make test` stops up front,
naming the libnvrm, when that library carries no fake profile (a libnvrm
installed under `/usr/local` carries none and is never used). It also fails if an installed file name, the installed
ICD or the program output says "nouveau".

The build needs **LLVM 19**: meson takes `llvm-config23` when both LLVMs are
installed and then cannot find LLVMSPIRVLib. `make.sh` writes a meson native
file under `WORK` that names the `llvm-config` to use, and puts the
pkg-config directory of that installation first in `PKG_CONFIG_PATH` (the
directory comes from `llvm-config --prefix`, so the two always belong to the
same LLVM). The native file is written at every build, and a build tree that
was set up with another `llvm-config` is reconfigured with it, so the setting
is never ignored. The default is `/usr/local/bin/llvm-config19`.

## Choosing the llvm-config

Give the path in the **environment**:

```
LLVM_CONFIG=/absolute/path/to/llvm-config19 make build NVRM_SRC=/path/to/nvidia-gb10-freebsd
```

The environment is the form to use: the value reaches `make.sh` exactly as it
was written. A value given to make as a variable on the command line
(`make build LLVM_CONFIG=...`) is **expanded by make** before it reaches
`make.sh`, and GNU make and bmake expand it differently, so a path that holds
a `$` or a `$$` does not arrive as it was written. `make.sh` names the
`llvm-config` it chose, so the build says which one it used.

`MK_LLVM_CONFIG` is the same setting for a direct call of `make.sh`
(`MK_LLVM_CONFIG=/path/to/llvm-config19 sh cloudbsd/make.sh build`).
`LLVM_CONFIG` wins over `MK_LLVM_CONFIG`, and every message names the
variable that supplied the value. A variable that is **set but empty** is a
mistake and is refused as one ("LLVM_CONFIG is set but empty; unset it or
give a path"); it is never taken for a variable that was never set.

The value must be an absolute path to an executable file: it travels in the
environment, never in the recipe, and a value that is not a path is refused
before anything is built. The `llvm-config` must report the version `19.x`
or `19.x.y`; one that fails, that says nothing, or that says something that
is not a version is refused.

The selected installation must have a pkg-config directory
(`--prefix/libdata/pkgconfig` or `--libdir/pkgconfig`), and that directory
must hold the `.pc` files the build needs (`LLVMSPIRVLib.pc` and
`libclc.pc`, from the `spirv-llvm-translator-llvm19` and `libclc-llvm19`
packages). They are looked for in that directory alone, with
`PKG_CONFIG_LIBDIR` naming it and `PKG_CONFIG_PATH` cleared, so that the
package of another installation is never used: when the directory exists but
holds none of them, the build fails instead of taking the package of the
caller, which may belong to another LLVM. Every error names what was asked
of the `llvm-config`, what came back and what to do next.

Only the commands that build Mesa check the `llvm-config`: `configure`,
`configure-tree`, `build` and `test`. `install-deps`, `preflight`, `clean`
and the usage work on a host that has no LLVM at all, so that LLVM 19 can be
installed in the first place.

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

## nvk-nvrm-draw

`nvk-nvrm-draw` is the first graphics work NVK on libnvrm runs. For each case
and each path it clears an offscreen 64 x 64 `R8G8B8A8_UNORM` image, draws
into it with a graphics pipeline, copies the image to a host-visible buffer,
waits on a fence and checks the pixels:

| Case | What is drawn | What the pixels must be |
|---|---|---|
| `triangle` | one red triangle on a black clear | red inside, black outside, exact at the left and top edges (they lie on pixel boundaries) |
| `quad` | one green full-screen quad (two triangles) | every pixel green: a gap on the shared diagonal shows black |
| `depth` | a green quad at depth 0.5, a blue triangle at 0.25, a red triangle at 0.75, depth test `LESS` | green around the triangle, blue inside it, red nowhere |

The paths are a render pass with a framebuffer and dynamic rendering
(`vkCmdBeginRendering`), so six runs. Every colour component is 0 or 255, so
the comparison is exact. The one rule that is left to the implementation is a
pixel whose centre lies exactly on the triangle's slanted edge: it may hold
either colour, and nothing else (`tests/draw/pixels.h` has the whole rule).
Each step prints one JSON Lines object (schema `nvk-nvrm-draw/1`) with the
run, the step, the `VkResult` and, for a failure, the reason; the chosen
pixels print as `point` objects and a wrong pixel as a `mismatch` object. The
exit status is 0 (all right), 1 (a step failed), 2 (no Vulkan device), 3 (the
draws completed and an image is wrong) or 4 (a bad command line):

```
nvk-nvrm-draw [--submit-only] [--path renderpass|dynamic] [--case triangle|quad|depth]
```

On the fake backend the test builds all six pipelines and records all six
command buffers, then the first submit faults at the engine (the fake runs no
NVK shader), as the compute dispatch does; `make test` checks that and the
refusals (a bad command line, no GPU, a refused channel). `--submit-only`
skips the pixel check. The draws and the pixel checks run on the card, in the
test-boot row `nvk-nvrm-vulkan`. The pixel check itself is tested on images
the CPU makes (`nvk-nvrm-pixels-test`: green on right images, red on wrong
ones). The shaders are `tests/draw/draw.vert` and `draw.frag`; their SPIR-V is
made into words in a header by `make build`, so the test needs no shader compiler to run.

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
| `chips/chips.c`, `chips/<chip>.c` | the chips NVK knows by chipset number: one row per file (`gb10.c`), listed in `chips.c` and found with `nvkmd_nvrm_chip_find` |
| `platform/soc.c` | decides whether the GPU is part of an SoC, from the chip row or the RM SoC flag |
| `platform/host_bar.c` | can the CPU use the BAR: the OS layer's write-combining capability (see below) |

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
  amd64 needs the OS layer to report capability 6 (`os_device_wc_active`) as 0
  first.

The rule lives in `platform/host_bar.c` of the backend; the SoC decision beside
it is `platform/soc.c`.  Both are tested in `tests/nvkmd/decisions.c`.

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
