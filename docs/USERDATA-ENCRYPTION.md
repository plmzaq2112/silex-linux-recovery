# Userdata encryption on Redmi 9A

The tested crDroid vendor image declares F2FS with `fileencryption=aes-256-xts` and
`inlinecrypt` in its MT6762 and MT6765 fstab entries. It includes the MediaTek
Beanpod Keymaster 4.0 and Gatekeeper 1.0 services. This describes the ROM's setup.
It does not identify a user's enrolled credential or prove a key is available.

Recovery can report the fscrypt policy of the mounted media directory and query
the filesystem keyring for v1 and v2 policies. A v1 key may reside in a legacy
process keyring, so absence from the filesystem keyring leaves its status
unknown. Files withholds directory listings when it detects an encrypted
directory and cannot confirm that its key is present. An unmounted filesystem,
an inaccessible directory or an unavailable ioctl can leave the state unknown.
The F2FS/ext4 driver, a loaded media key, and Android credential verification are
separate checks.

Recovery attempts a read-only userdata mount on boot. Boot diagnostics stay in
RAM by default. The `silex.persist_log=1` boot parameter restores the persistent
diagnostic log and can mount userdata read/write.

The development kernel enables Linux fscrypt and Adiantum. The disposable
`tests/device_fscrypt_fixture.sh` uses a loop-mounted RAM image and a random
fixture key to test policy application, file reads and key removal on ext4 or
F2FS. Run this only with the separately compiled
`tests/device_fscrypt_fixture.c` installed at `/tmp/silex-test-fscrypt-fixture`.
The test has no dependency on the installed user's files or credentials.

On Redmi 9A, the development image with SHA256
`deb8e91e81d1de23355ebce17344fdba084b93422dbd5bb3a1907e5877f321dc`
passed the fixture on both ext4 and F2FS. Each test verified plaintext reads
with a loaded fscrypt v2 key and loss of access by the original filename after
key removal. The device output is in
`dist/ui-fscrypt-development/device-fscrypt.log`.

Android PIN unlock still requires integration with the ROM's credential and
storage key services. Recovery currently offers privileged ADB, serial, terminal
and network maintenance paths. Any future synchronized lock must enforce its
policy across those paths before it can claim to protect mounted userdata.

On Redmi 9A, Recovery created and opened the three Binder devices and verified
protocol version 8 on each. That build exposed no TEE client devices. See
`dist/ui-sync-development/device-binder.log`.

The experimental TEEI build links Microtrust TEEI 300 into Linux 7.1.
Run `sh kernel/teei/build-objects.sh VENDOR_TEEI_DIR KERNEL_BUILD` from the
repository root to apply the port in a fresh staging directory and verify its
link dependencies. Use the vendor `drivers/tee/teei/300` directory and the
configured ARM64 Recovery kernel build containing `System.map`.
Add `--image` to link the full kernel in an isolated build directory and
produce `dist/ui-sync-development/Image-teei.gz`.
Host checks verified the Soter and TEEI initialization entries, the shared-memory
callback, and the 6 MiB reservation in the packed device tree. The AVB-verified
image is under `dist/ui-teei-checked-development`. Boot, secure-world
communication and Android credential services still require device validation.

The tested crDroid 12.10 vendor manifest declares
`android.hardware.gatekeeper@1.0::IGatekeeper/default` and
`android.hardware.keymaster@4.0::IKeymasterDevice/default` on hwbinder.
Device validation must confirm both instances register and answer through
hardware Binder after the vendor `teei_daemon` starts. Service registration is
one prerequisite for validating a real Android credential and installing its
storage key.

The vendor `microtrust.rc` also configures the TEE character devices and
RPMB paths before it starts `teei_daemon`. It references both
`/dev/rpmb0` and the legacy `/dev/emmcrpmb0`. Verify which path the
daemon actually opens and whether its ioctl ABI matches the Recovery
kernel before starting credential services. The ROM declarations alone
do not establish device or ABI compatibility.

The crDroid daemon binary references `/dev/teei_config`, `/dev/tz_vfs`,
`/dev/block/by-name/proinfo` and virtual RPMB files under the persist paths.
Its static strings do not show either raw RPMB device path. Capture actual
opens during a device trial before deciding which interfaces are required.

For a Linux system stored as a raw LUKS1 or LUKS2 volume in `super`, builds
containing `cryptsetup` accept `silex-unlock-system` in the Recovery terminal.
Enter the volume passphrase at the interactive prompt. A successful unlock
mounts a supported filesystem read-only, and Files opens it from the System
shortcut. Use Storage → System → Unmount to close the mapping. This workflow
applies to raw LUKS System volumes.

[Android file-based encryption](https://source.android.com/docs/security/features/encryption/file-based)
· [Android Gatekeeper](https://source.android.com/docs/security/features/authentication/gatekeeper)
