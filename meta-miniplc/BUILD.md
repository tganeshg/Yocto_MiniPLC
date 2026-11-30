# Build Guide — meta-miniplc

Commands to build the FlexiDon iX components and image from the Yocto tree.

- **Yocto tree root:** `/home/ganesh/Projects/Raspi/Yocto/yocto`
- **Machine:** `raspberrypi` (Pi B+ Rev 1, ARM1176 / ARMv6)
- **Image:** `rpi-test-image` (extended by `meta-miniplc` bbappend)
- **Device:** `root@10.42.0.252` (passwordless SSH)

## 1. Set up the build environment

Run once per shell. Sourcing the init script drops you into `build/`.

```bash
cd /home/ganesh/Projects/Raspi/Yocto/yocto
source ../tools/env-fix.sh       # pin pseudo-safe GNU tar 1.34 (see §4)
source poky/oe-init-build-env build
```

> **Why `env-fix.sh`?** This host ships GNU tar 1.35, which breaks pseudo's
> `do_package` on kirkstone (see §4). `../tools/env-fix.sh` prepends a
> locally built tar 1.34 to `PATH` so bitbake's HOSTTOOLS resolves the safe
> one. Source it from the Yocto tree root (before `oe-init-build-env`, while
> the cwd still holds `build/`). Skipping it makes every `do_package` fail.
> (`tools/` is a sibling of `yocto/`:
> `/home/ganesh/Projects/Raspi/Yocto/tools`.)

## 2. Layer components (recipes)

| Component        | Recipe            | Notes                                  |
|------------------|-------------------|----------------------------------------|
| Register pool    | `libmdcu-pool`    | 50k-word shared pool (`/dev/shm`)      |
| PLC firmware     | `plc-firmware`    | REST API, tags, PLC projects           |
| PLC runtime      | `plc-runtime`     | Real-time scan, GPIO, LD/ST compiler   |
| Kernel           | `virtual/kernel`  | PREEMPT_RT, see recipes-kernel/linux   |
| On-device HMI    | `miniplc-hmi`     | LVGL dashboard (DRM + touch)           |
| Web UI           | `mini-plc-web`    | React/Vite dashboard                   |

### Build a single recipe

```bash
bitbake plc-firmware
bitbake miniplc-hmi
bitbake libmdcu-pool
bitbake mini-plc-web
```

### Build the full image

```bash
bitbake rpi-test-image
```

## 3. Useful per-task builds

```bash
# Compile + link only (stops before packaging)
bitbake -c compile plc-firmware

# Force a clean rebuild of one recipe (drops shared-state cache)
bitbake -c cleansstate plc-firmware
bitbake plc-firmware

# Inspect the resolved config / dependencies
bitbake -e plc-firmware | grep ^DEPENDS
```

Built binaries land in the recipe work tree, e.g.:

```
build/tmp/work/arm1176jzfshf-vfp-poky-linux-gnueabi/plc-firmware/0.1-r2/build/plc_firmware
build/tmp/work/arm1176jzfshf-vfp-poky-linux-gnueabi/miniplc-hmi/1.0-r11/build/miniplc-hmi
```

### Verify shared-library linkage

```bash
source /opt/poky/4.0.28/environment-setup-arm1176jzfshf-vfp-poky-linux-gnueabi
$OBJDUMP -p <path-to-binary> | grep NEEDED
```

## 4. Known issue — host GNU tar 1.35 breaks pseudo `do_package`

On this host (Ubuntu 26.04 / glibc 2.43) the system GNU tar is **1.35**.
Every `do_package` task then fails inside `perform_packagecopy` →
`oe.path.copytree` (which runs `tar --xattrs -cf - | tar -xf -`) with:

```
got *at() syscall for unknown directory, fd 4
unknown base path for fd 4, path lib
tar: ./usr/lib: Cannot mkdir: Bad address
```

**Cause:** GNU tar 1.35 opens directories with `O_PATH` and issues `*at()`
syscalls against those descriptors. The pseudo 1.9.0 fakeroot shim shipped
with poky kirkstone (4.0.28) cannot map `O_PATH` directory fds, so the copy
aborts. This is a host-toolchain incompatibility, **not** a recipe error.
`uninative` doesn't help (host glibc > its 2.41 cap) and buildtools-extended
4.0.28 also ships tar 1.35.

**Fix:** GNU **tar 1.34** is the last release before the `O_PATH` change and
packages cleanly under this pseudo. A copy is built and kept at
`/home/ganesh/Projects/Raspi/Yocto/tools/tar-1.34/bin/tar`.
`setup_hosttools_dir()` in `poky/meta/classes/base.bbclass` resolves `tar`
from the launching `PATH` (and only creates `build/tmp/hosttools/tar` if it's
absent), so pinning it is just a `PATH` prepend:

```bash
# from the Yocto tree root, before oe-init-build-env
source ../tools/env-fix.sh       # prepends tar-1.34/bin, clears stale symlink
```

`env-fix.sh` also removes a stale `build/tmp/hosttools/tar -> /usr/bin/tar`
symlink so it regenerates against tar 1.34. Verify:

```bash
readlink -f build/tmp/hosttools/tar
# → /home/ganesh/Projects/Raspi/Yocto/tools/tar-1.34/bin/tar
```

To rebuild the helper tar from source (if `tools/tar-1.34/` is lost):

```bash
cd /home/ganesh/Projects/Raspi/Yocto/tools
curl -LO https://ftp.gnu.org/gnu/tar/tar-1.34.tar.gz
tar xf tar-1.34.tar.gz && cd tar-1.34
FORCE_UNSAFE_CONFIGURE=1 ./configure --prefix=/home/ganesh/Projects/Raspi/Yocto/tools/tar-1.34
make && make install
```

See `/home/ganesh/Projects/Raspi/Yocto/tools/README.md` for the full write-up.

## 5. Known issue — `do_install` pseudo abort (stale state)

`do_install` may abort under pseudo/fakeroot with:

```
abort()ing pseudo client by server request
```

and a pseudo log line like:

```
path mismatch [N links]: ino <N> db '.../package/usr/src/debug/<recipe>/.../main.c'
                                  req '.../<recipe>/.../main.c'.
```

**Cause:** stale pseudo state, not a code error or host limitation. A previous
`do_package` left a source file (e.g. `main.c`) hardlinked between `WORKDIR`
and the leftover `package/usr/src/debug/...` debug-source copy. On a re-run of
`do_install`, pseudo sees the same inode at a different path and cannot
reconcile the hardlinks, so it aborts.

**Fix:** clean the recipe's WORKDIR + pseudo DB, then rebuild:

```bash
bitbake -c clean <recipe>
bitbake <recipe>
```

After the clean rebuild, `do_install` → `do_package` → `do_package_write_deb`
complete normally, and a full `bitbake rpi-test-image` works.

To verify code changes without packaging, `bitbake -c compile <recipe>` also
works (compilation and linking happen there). For quick on-device iteration
without a full image flash, deploy the linked ELF directly (below).

## 6. Deploy a single binary to the device (bypasses packaging)

For iterating on one component without a full image flash:

```bash
BIN=build/tmp/work/arm1176jzfshf-vfp-poky-linux-gnueabi/miniplc-hmi/1.0-r11/build/miniplc-hmi

# Stop the service, back up the current binary, push the new one, restart
ssh root@10.42.0.252 '/etc/init.d/miniplc-hmi stop'
ssh root@10.42.0.252 'cp /usr/bin/miniplc-hmi /usr/bin/miniplc-hmi.bak'
scp "$BIN" root@10.42.0.252:/usr/bin/miniplc-hmi
ssh root@10.42.0.252 '/etc/init.d/miniplc-hmi start'
```

Roll back with the `.bak` copy if needed.
